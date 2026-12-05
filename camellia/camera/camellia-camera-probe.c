// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>

#define WL2866_ADDR		0x28
#define WL2866_CHIP_REV		0x00
#define WL2866_DVDD1		0x03
#define WL2866_AVDD1		0x05
#define WL2866_ENABLE		0x0e
#define WL2866_MAIN_RAILS	(BIT(0) | BIT(2))
#define WL2866_DVDD_1150	0x5c
#define WL2866_AVDD_2800	0x80

struct ov48b_reg {
	u16 address;
	u8 value;
};

#include "ov48b-qtech-tables.h"

#include "camellia-camera-probe.h"
#include "camellia-receiver-probe.h"

static bool test_receiver;
module_param(test_receiver, bool, 0400);
MODULE_PARM_DESC(test_receiver, "Count CSI-2 packets during the QTech test pattern");

static bool test_pattern;
module_param(test_pattern, bool, 0400);
MODULE_PARM_DESC(test_pattern, "Exercise OV48B QTech preview with its color bars");

static int camera_read_reg(struct i2c_adapter *adapter, u16 addr, u16 reg,
			   void *data, u16 length)
{
	u8 bytes[] = { reg >> 8, reg & 0xff };
	struct i2c_msg msgs[] = {
		{ .addr = addr, .len = sizeof(bytes), .buf = bytes },
		{ .addr = addr, .flags = I2C_M_RD, .len = length, .buf = data },
	};
	int ret = i2c_transfer(adapter, msgs, ARRAY_SIZE(msgs));

	return ret == ARRAY_SIZE(msgs) ? 0 : (ret < 0 ? ret : -EIO);
}

static int camera_read_id(struct i2c_adapter *adapter, u16 addr, u16 *id)
{
	u8 data[2];
	int ret = camera_read_reg(adapter, addr, 0x300b, data, sizeof(data));

	if (!ret)
		*id = (data[0] << 8) | data[1];
	return ret;
}

static int camera_write_reg(struct i2c_adapter *adapter, u16 addr, u16 reg, u8 value)
{
	u8 bytes[] = { reg >> 8, reg & 0xff, value };
	struct i2c_msg message = { .addr = addr, .len = sizeof(bytes), .buf = bytes };
	int ret = i2c_transfer(adapter, &message, 1);

	return ret == 1 ? 0 : (ret < 0 ? ret : -EIO);
}

static int camera_write_table(struct device *dev, struct i2c_adapter *adapter, u16 addr,
			      const struct ov48b_reg *table, size_t count)
{
	int ret;

	for (; count; count--, table++) {
		ret = camera_write_reg(adapter, addr, table->address, table->value);
		if (ret)
			return dev_err_probe(dev, ret, "OV48B write to %#06x failed\n",
					     table->address);
		if (table->address == 0x0103 && table->value == 1)
			fsleep(10000);
	}
	return 0;
}

static int camera_test_pattern(struct device *dev, struct i2c_adapter *adapter, u16 addr)
{
	u8 dimensions[4], streaming, pattern;
	int ret, stop;
	bool receiver_active = false;

	ret = camera_write_table(dev, adapter, addr, ov48b_init, ARRAY_SIZE(ov48b_init));
	if (ret)
		return ret;
	ret = camera_write_table(dev, adapter, addr, ov48b_preview, ARRAY_SIZE(ov48b_preview));
	if (ret)
		return ret;
	ret = camera_write_reg(adapter, addr, 0x5081, 1);
	if (ret)
		return ret;
	if (test_receiver) {
		ret = camellia_receiver_start(true);
		if (ret)
			return ret;
		receiver_active = true;
	}
	ret = camera_write_reg(adapter, addr, 0x0100, 1);
	if (ret)
		goto standby;

	/* Leave time for the sensor to settle and transmit several frames. */
	msleep(500);
	ret = camera_read_reg(adapter, addr, 0x3808, dimensions, sizeof(dimensions));
	if (ret)
		goto standby;
	ret = camera_read_reg(adapter, addr, 0x0100, &streaming, sizeof(streaming));
	if (ret)
		goto standby;
	ret = camera_read_reg(adapter, addr, 0x5081, &pattern, sizeof(pattern));
	if (!ret) {
		dev_info(dev, "OV48B preview %ux%u, stream register %#x, test pattern register %#x\n",
			 dimensions[0] << 8 | dimensions[1], dimensions[2] << 8 | dimensions[3],
			 streaming, pattern);
		if (!(streaming & BIT(0)) || !(pattern & BIT(0)))
			ret = -EIO;
	}

standby:
	stop = camera_write_reg(adapter, addr, 0x0100, 0);
	if (receiver_active)
		camellia_receiver_stop();
	return ret ? ret : stop;
}

static void camera_put_adapter(void *data)
{
	i2c_put_adapter(data);
}

static struct i2c_adapter *camera_get_adapter(struct device *dev, const char *prop)
{
	struct device_node *node = of_parse_phandle(dev->of_node, prop, 0);
	struct i2c_adapter *adapter;
	int ret;

	if (!node)
		return ERR_PTR(-EINVAL);
	adapter = of_get_i2c_adapter_by_node(node);
	of_node_put(node);
	if (!adapter)
		return ERR_PTR(-EPROBE_DEFER);

	ret = devm_add_action_or_reset(dev, camera_put_adapter, adapter);
	return ret ? ERR_PTR(ret) : adapter;
}

struct camellia_camera {
	struct device *dev;
	struct i2c_adapter *adapter;
	struct i2c_client *ldo;
	struct regulator *dovdd;
	struct gpio_desc *reset;
	struct clk *mclk;
	struct clk *ref;
	struct clk *old_parent;
	int old_enable;
	int old_avdd;
	int old_dvdd;
	bool streaming;
};

static DEFINE_MUTEX(camera_lock);
static struct camellia_camera *rear_camera;

static void camera_restore_ldo(struct camellia_camera *camera)
{
	int ret;

	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_ENABLE, camera->old_enable);
	if (ret) {
		dev_err(camera->dev, "cannot restore camera LDO enables: %d\n", ret);
		return;
	}
	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_AVDD1, camera->old_avdd);
	if (ret)
		dev_err(camera->dev, "cannot restore camera AVDD: %d\n", ret);
	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_DVDD1, camera->old_dvdd);
	if (ret)
		dev_err(camera->dev, "cannot restore camera DVDD: %d\n", ret);
}

static void camera_power_off(struct camellia_camera *camera)
{
	gpiod_set_value_cansleep(camera->reset, 1);
	camera_restore_ldo(camera);
	regulator_disable(camera->dovdd);
	clk_disable_unprepare(camera->mclk);
	clk_set_parent(camera->mclk, camera->old_parent);
}

static int camera_power_on(struct camellia_camera *camera)
{
	int ret;

	camera->old_enable = i2c_smbus_read_byte_data(camera->ldo, WL2866_ENABLE);
	camera->old_avdd = i2c_smbus_read_byte_data(camera->ldo, WL2866_AVDD1);
	camera->old_dvdd = i2c_smbus_read_byte_data(camera->ldo, WL2866_DVDD1);
	if (camera->old_enable < 0 || camera->old_avdd < 0 || camera->old_dvdd < 0)
		return -EIO;
	if (camera->old_enable & WL2866_MAIN_RAILS)
		return -EBUSY;

	ret = regulator_set_voltage(camera->dovdd, 1800000, 1800000);
	if (ret)
		return ret;
	camera->old_parent = clk_get_parent(camera->mclk);
	if (IS_ERR_OR_NULL(camera->old_parent))
		return camera->old_parent ? PTR_ERR(camera->old_parent) : -ENODEV;
	ret = clk_set_parent(camera->mclk, camera->ref);
	if (ret)
		return ret;
	ret = clk_prepare_enable(camera->mclk);
	if (ret)
		goto restore_clock;
	ret = regulator_enable(camera->dovdd);
	if (ret)
		goto disable_clock;
	usleep_range(1000, 2000);

	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_AVDD1, WL2866_AVDD_2800);
	if (ret)
		goto power_off;
	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_DVDD1, WL2866_DVDD_1150);
	if (ret)
		goto power_off;
	ret = i2c_smbus_write_byte_data(camera->ldo, WL2866_ENABLE,
					camera->old_enable | WL2866_MAIN_RAILS);
	if (ret)
		goto power_off;

	usleep_range(3000, 5000);
	gpiod_set_value_cansleep(camera->reset, 0);
	usleep_range(5000, 8000);
	return 0;

power_off:
	camera_power_off(camera);
	return ret;
disable_clock:
	clk_disable_unprepare(camera->mclk);
restore_clock:
	clk_set_parent(camera->mclk, camera->old_parent);
	return ret;
}

int camellia_camera_start(void)
{
	struct camellia_camera *camera;
	int ret;

	mutex_lock(&camera_lock);
	camera = rear_camera;
	if (!camera || camera->streaming) {
		ret = camera ? -EBUSY : -ENODEV;
		goto unlock;
	}
	ret = camera_power_on(camera);
	if (ret)
		goto unlock;
	ret = camera_write_table(camera->dev, camera->adapter, 0x10,
				 ov48b_init, ARRAY_SIZE(ov48b_init));
	if (!ret)
		ret = camera_write_table(camera->dev, camera->adapter, 0x10,
					 ov48b_preview, ARRAY_SIZE(ov48b_preview));
	if (!ret)
		ret = camera_write_reg(camera->adapter, 0x10, 0x5081, test_pattern);
	if (ret)
		camera_power_off(camera);
	else
		camera->streaming = true;
unlock:
	mutex_unlock(&camera_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(camellia_camera_start);

int camellia_camera_frame(void *frame)
{
	struct camellia_camera *camera;
	int ret, standby, finish;

	mutex_lock(&camera_lock);
	camera = rear_camera;
	if (!camera || !camera->streaming) {
		ret = -ENODEV;
		goto unlock;
	}
	ret = camellia_receiver_start(false);
	if (ret)
		goto unlock;
	ret = camera_write_reg(camera->adapter, 0x10, 0x0100, 1);
	if (!ret)
		ret = camellia_receiver_wait();
	standby = camera_write_reg(camera->adapter, 0x10, 0x0100, 0);
	finish = camellia_receiver_finish(ret || standby ? NULL : frame);
	if (!ret)
		ret = standby ?: finish;
unlock:
	mutex_unlock(&camera_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(camellia_camera_frame);

void camellia_camera_stop(void)
{
	mutex_lock(&camera_lock);
	if (rear_camera && rear_camera->streaming) {
		camera_power_off(rear_camera);
		rear_camera->streaming = false;
	}
	mutex_unlock(&camera_lock);
}
EXPORT_SYMBOL_GPL(camellia_camera_stop);

static int camera_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct camellia_camera *camera;
	struct i2c_adapter *ldo_bus;
	u16 id;
	int ret;

	camera = devm_kzalloc(dev, sizeof(*camera), GFP_KERNEL);
	if (!camera)
		return -ENOMEM;
	camera->dev = dev;
	camera->adapter = camera_get_adapter(dev, "camera-i2c");
	if (IS_ERR(camera->adapter))
		return dev_err_probe(dev, PTR_ERR(camera->adapter), "camera I2C unavailable\n");
	ldo_bus = camera_get_adapter(dev, "ldo-i2c");
	if (IS_ERR(ldo_bus))
		return dev_err_probe(dev, PTR_ERR(ldo_bus), "LDO I2C unavailable\n");
	camera->dovdd = devm_regulator_get_optional(dev, "dovdd");
	if (IS_ERR(camera->dovdd))
		return dev_err_probe(dev, PTR_ERR(camera->dovdd), "VCAMIO unavailable\n");
	camera->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(camera->reset))
		return dev_err_probe(dev, PTR_ERR(camera->reset), "reset GPIO unavailable\n");
	camera->mclk = devm_clk_get(dev, "mclk");
	if (IS_ERR(camera->mclk))
		return dev_err_probe(dev, PTR_ERR(camera->mclk), "master clock unavailable\n");
	camera->ref = devm_clk_get(dev, "ref");
	if (IS_ERR(camera->ref))
		return dev_err_probe(dev, PTR_ERR(camera->ref), "26 MHz reference unavailable\n");
	camera->ldo = devm_i2c_new_dummy_device(dev, ldo_bus, WL2866_ADDR);
	if (IS_ERR(camera->ldo))
		return dev_err_probe(dev, PTR_ERR(camera->ldo), "camera LDO unavailable\n");
	ret = i2c_smbus_read_byte_data(camera->ldo, WL2866_CHIP_REV);
	if (ret < 0)
		return dev_err_probe(dev, ret, "camera LDO ID read failed\n");

	ret = camera_power_on(camera);
	if (ret)
		return dev_err_probe(dev, ret, "camera power-on failed\n");
	ret = camera_read_id(camera->adapter, 0x10, &id);
	if (!ret) {
		dev_info(dev, "sensor at 0x10 ID %#06x\n", id);
		if (id != 0x4842)
			ret = -ENODEV;
	}
	if (!ret && test_receiver)
		ret = camera_test_pattern(dev, camera->adapter, 0x10);
	camera_power_off(camera);
	if (ret)
		return dev_err_probe(dev, ret, "OV48B probe failed\n");

	mutex_lock(&camera_lock);
	if (rear_camera)
		ret = -EBUSY;
	else
		rear_camera = camera;
	mutex_unlock(&camera_lock);
	return ret;
}

static void camera_remove(struct platform_device *pdev)
{
	mutex_lock(&camera_lock);
	if (rear_camera && rear_camera->dev == &pdev->dev) {
		if (rear_camera->streaming)
			camera_power_off(rear_camera);
		rear_camera = NULL;
	}
	mutex_unlock(&camera_lock);
}

static const struct of_device_id camera_match[] = {
	{ .compatible = "xiaomi,camellia-camera-probe" },
	{ }
};

static struct platform_driver camera_driver = {
	.probe = camera_probe,
	.remove = camera_remove,
	.driver = {
		.name = "camellia-camera-probe",
		.of_match_table = camera_match,
	},
};
module_platform_driver(camera_driver);

MODULE_DESCRIPTION("Camellia QTech OV48B rear camera sensor");
MODULE_LICENSE("GPL");
