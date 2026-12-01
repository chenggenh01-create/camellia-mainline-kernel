// SPDX-License-Identifier: GPL-2.0-only
/* TI LM3697 backlight using the firmware configuration on Xiaomi Camellia. */

#include <linux/backlight.h>
#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>

#define LM3697_REVISION			0x00
#define LM3697_B_BRIGHTNESS_LSB		0x22
#define LM3697_B_BRIGHTNESS_MSB		0x23
#define LM3697_BANK_ENABLE		0x24
#define LM3697_BANK_B			BIT(1)
#define LM3697_BRIGHTNESS_LOW_MASK	GENMASK(2, 0)
#define LM3697_MAX_BRIGHTNESS		2047

static int lm3697_camellia_read_brightness(struct regmap *map)
{
	unsigned int enabled, msb, lsb;
	int ret;

	ret = regmap_read(map, LM3697_BANK_ENABLE, &enabled);
	if (ret)
		return ret;
	if (!(enabled & LM3697_BANK_B))
		return 0;

	ret = regmap_read(map, LM3697_B_BRIGHTNESS_LSB, &lsb);
	if (ret)
		return ret;
	ret = regmap_read(map, LM3697_B_BRIGHTNESS_MSB, &msb);
	if (ret)
		return ret;

	return (msb << 3) | (lsb & LM3697_BRIGHTNESS_LOW_MASK);
}

static int lm3697_camellia_update(struct backlight_device *backlight)
{
	struct regmap *map = bl_get_data(backlight);
	int brightness = backlight_get_brightness(backlight);
	int ret;

	if (!brightness)
		return regmap_clear_bits(map, LM3697_BANK_ENABLE, LM3697_BANK_B);

	ret = regmap_update_bits(map, LM3697_B_BRIGHTNESS_LSB,
				 LM3697_BRIGHTNESS_LOW_MASK,
				 brightness & LM3697_BRIGHTNESS_LOW_MASK);
	if (ret)
		return ret;
	ret = regmap_write(map, LM3697_B_BRIGHTNESS_MSB, brightness >> 3);
	if (ret)
		return ret;

	return regmap_set_bits(map, LM3697_BANK_ENABLE, LM3697_BANK_B);
}

static int lm3697_camellia_get(struct backlight_device *backlight)
{
	return lm3697_camellia_read_brightness(bl_get_data(backlight));
}

static const struct backlight_ops lm3697_camellia_ops = {
	.options = BL_CORE_SUSPENDRESUME,
	.update_status = lm3697_camellia_update,
	.get_brightness = lm3697_camellia_get,
};

static const struct regmap_config lm3697_camellia_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = LM3697_BANK_ENABLE,
};

static int lm3697_camellia_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = LM3697_MAX_BRIGHTNESS,
		.scale = BACKLIGHT_SCALE_LINEAR,
	};
	struct backlight_device *backlight;
	struct regmap *map;
	unsigned int revision;
	int ret;

	map = devm_regmap_init_i2c(client, &lm3697_camellia_regmap);
	if (IS_ERR(map))
		return PTR_ERR(map);

	ret = regmap_read(map, LM3697_REVISION, &revision);
	if (ret)
		return dev_err_probe(dev, ret, "could not read LM3697 revision\n");
	if (revision != 1)
		return dev_err_probe(dev, -ENODEV, "unsupported LM3697 revision %#x\n", revision);

	/* Keep the current panel output configuration and brightness at probe. */
	ret = lm3697_camellia_read_brightness(map);
	if (ret < 0)
		return dev_err_probe(dev, ret, "could not read boot backlight level\n");
	props.brightness = ret;

	backlight = devm_backlight_device_register(dev, "camellia-backlight", dev,
						  map, &lm3697_camellia_ops, &props);
	return PTR_ERR_OR_ZERO(backlight);
}

static const struct of_device_id lm3697_camellia_of_match[] = {
	{ .compatible = "xiaomi,camellia-lm3697" },
	{ }
};
MODULE_DEVICE_TABLE(of, lm3697_camellia_of_match);

static struct i2c_driver lm3697_camellia_driver = {
	.driver = {
		.name = "lm3697-camellia",
		.of_match_table = lm3697_camellia_of_match,
	},
	.probe = lm3697_camellia_probe,
};
module_i2c_driver(lm3697_camellia_driver);

MODULE_DESCRIPTION("TI LM3697 LCD backlight on Xiaomi Camellia");
MODULE_LICENSE("GPL");
