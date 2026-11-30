// SPDX-License-Identifier: GPL-2.0-only
/*
 * FocalTech FT8722 SPI touchscreen and volatile firmware loader.
 * Protocol based on the Xiaomi camellian-t-oss FocalTech driver.
 * Copyright (c) 2012-2020, FocalTech Systems, Ltd.
 */
#include <linux/crc-ccitt.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/property.h>
#include <linux/sizes.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>

#define FT8722_CONTACTS		10
#define FT8722_FRAME_LEN	(2 + 6 * FT8722_CONTACTS)
#define FT8722_SPI_HEADER	4
#define FT8722_DATA_OFFSET	7
#define FT8722_PACKET_SIZE	(SZ_32K - 16)
#define FT8722_APP_INFO		0x100
#define FT8722_DRAM_BASE	0xd00000

struct ft8722 {
	struct spi_device *spi;
	struct gpio_desc *reset;
	struct input_dev *input;
	struct touchscreen_properties props;
	u8 *tx;
	u8 *rx;
};

static int ft8722_transfer(struct ft8722 *ts, u8 command, const u8 *out,
			   u8 *in, size_t count)
{
	struct spi_transfer transfer = {
		.tx_buf = ts->tx,
		.rx_buf = ts->rx,
		.len = count ? FT8722_DATA_OFFSET + count : FT8722_SPI_HEADER,
	};
	int attempt, ret;
	u8 *payload = ts->rx + FT8722_DATA_OFFSET;

	if (count > FT8722_PACKET_SIZE)
		return -EMSGSIZE;
	if (in)
		transfer.len += sizeof(u16);
	memset(ts->tx, 0, transfer.len);
	ts->tx[0] = command;
	ts->tx[1] = in ? 0xa0 : 0;
	put_unaligned_be16(count, ts->tx + 2);
	if (out)
		memcpy(ts->tx + FT8722_DATA_OFFSET, out, count);

	for (attempt = 0; attempt < 3; attempt++) {
		ret = spi_sync_transfer(ts->spi, &transfer, 1);
		usleep_range(150, 220);
		if (ret)
			continue;
		if (ts->rx[3] & 0xa0) {
			ret = -EIO;
			continue;
		}
		if (in && crc_ccitt(0xffff, payload, count) !=
		    get_unaligned_le16(payload + count)) {
			ret = -EBADMSG;
			continue;
		}
		if (in)
			memcpy(in, payload, count);
		return 0;
	}

	return ret;
}

static int ft8722_enter_rom(struct ft8722 *ts)
{
	u8 id[2] = {};
	int attempt, retry, ret = 0;

	for (attempt = 0; attempt < 3; attempt++) {
		gpiod_set_value_cansleep(ts->reset, 1);
		usleep_range(2000, 2500);
		gpiod_set_value_cansleep(ts->reset, 0);
		usleep_range(8000, 9000);
		for (retry = 0; retry < 3; retry++) {
			u8 key = 0xaa;

			/* The vendor probe sends 55 aa before reading the ROM ID. */
			ret = ft8722_transfer(ts, 0x55,
					      retry == 0 ? &key : NULL, NULL,
					      retry == 0 ? sizeof(key) : 0);
			if (ret)
				continue;
			usleep_range(8000, 9000);
			ret = ft8722_transfer(ts, 0x90, NULL, id, sizeof(id));
			if (!ret && id[0] == 0x87 && id[1] == 0x22)
				return 0;
		}
	}

	dev_err(&ts->spi->dev, "ROM ID read failed: %d (response %*ph)\n",
		ret, 11, ts->rx);
	return -ENODEV;
}

static int ft8722_check_ecc(struct ft8722 *ts, const u8 *data, size_t size)
{
	u8 range[6], result[2];
	u16 ecc = 0;
	int ret, attempt;
	size_t i;

	put_unaligned_be24(0, range);
	put_unaligned_be24(size, range + 3);
	ret = ft8722_transfer(ts, 0xcc, range, NULL, sizeof(range));
	if (ret)
		return ret;

	usleep_range(2000, 2500);
	for (attempt = 0; attempt < 100; attempt++) {
		ret = ft8722_transfer(ts, 0xce, NULL, result, 1);
		if (ret)
			return ret;
		if (result[0] == 0xa5)
			break;
		usleep_range(1000, 1500);
	}
	if (attempt == 100)
		return -ETIMEDOUT;

	ret = ft8722_transfer(ts, 0xcd, NULL, result, sizeof(result));
	if (ret)
		return ret;

	/* The ROM feeds the low byte of each big-endian word first. */
	for (i = 0; i < size; i += 2) {
		ecc = crc_ccitt_byte(ecc, data[i + 1]);
		ecc = crc_ccitt_byte(ecc, data[i]);
	}

	return ecc == get_unaligned_be16(result) ? 0 : -EBADMSG;
}

static int ft8722_load_ram(struct ft8722 *ts, u32 address, const u8 *data,
			   size_t size)
{
	u8 offset[3];
	size_t pos, count;
	int ret;

	for (pos = 0; pos < size; pos += count) {
		count = min_t(size_t, size - pos, FT8722_PACKET_SIZE);
		put_unaligned_be24(address + pos, offset);
		ret = ft8722_transfer(ts, 0xad, offset, NULL, sizeof(offset));
		if (ret)
			return ret;
		ret = ft8722_transfer(ts, 0xae, data + pos, NULL, count);
		if (ret)
			return ret;
		msleep(3);
	}

	return ft8722_check_ecc(ts, data, size);
}

static int ft8722_start(struct ft8722 *ts, const struct firmware *fw)
{
	const u8 *info;
	size_t pram, dram;
	int ret, attempt;
	u8 model, version;

	if (fw->size < FT8722_APP_INFO + 12)
		return -EINVAL;
	info = fw->data + FT8722_APP_INFO;
	pram = get_unaligned_be16(info) * 2;
	dram = get_unaligned_be16(info + 8) * 2;
	if (!pram || !dram || pram + dram > fw->size ||
	    pram / 2 + get_unaligned_be16(info + 2) != U16_MAX ||
	    dram / 2 + get_unaligned_be16(info + 10) != U16_MAX)
		return -EINVAL;

	ret = ft8722_enter_rom(ts);
	if (ret)
		return ret;
	ret = ft8722_load_ram(ts, 0, fw->data, pram);
	if (ret)
		return dev_err_probe(&ts->spi->dev, ret, "PRAM upload failed\n");
	ret = ft8722_load_ram(ts, FT8722_DRAM_BASE, fw->data + pram, dram);
	if (ret)
		return dev_err_probe(&ts->spi->dev, ret, "DRAM upload failed\n");
	ret = ft8722_transfer(ts, 0x08, NULL, NULL, 0);
	if (ret)
		return ret;

	for (attempt = 0; attempt < 10; attempt++) {
		msleep(20);
		ret = ft8722_transfer(ts, 0xa3, NULL, &model, 1);
		if (!ret && model == 0x87) {
			ret = ft8722_transfer(ts, 0xa6, NULL, &version, 1);
			if (!ret)
				dev_info(&ts->spi->dev, "FT8722 firmware v%02x running\n",
					 version);
			return 0;
		}
	}

	return -ETIMEDOUT;
}

static irqreturn_t ft8722_irq(int irq, void *data)
{
	struct ft8722 *ts = data;
	u8 frame[FT8722_FRAME_LEN];
	unsigned int i, x, y, id, event;
	const u8 *point;
	int ret;

	ret = ft8722_transfer(ts, 0x01, NULL, frame, sizeof(frame));
	if (ret) {
		dev_warn_ratelimited(&ts->spi->dev, "touch frame failed: %d\n", ret);
		return IRQ_HANDLED;
	}

	if ((frame[1] & 0x0f) > FT8722_CONTACTS)
		return IRQ_HANDLED;

	for (i = 0; i < FT8722_CONTACTS; i++) {
		point = &frame[2 + i * 6];
		id = point[2] >> 4;
		if (id >= FT8722_CONTACTS)
			break;
		event = point[0] >> 6;
		if (event != 0 && event != 2)
			continue;
		x = get_unaligned_be16(point) & 0x0fff;
		y = get_unaligned_be16(point + 2) & 0x0fff;
		if (x > ts->props.max_x || y > ts->props.max_y)
			continue;
		input_mt_slot(ts->input, id);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, true);
		touchscreen_report_pos(ts->input, &ts->props, x, y, true);
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
	return IRQ_HANDLED;
}

static int ft8722_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	const struct firmware *fw;
	const char *filename;
	struct ft8722 *ts;
	struct gpio_desc *irq_gpio;
	int irq, ret;

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;
	ts->spi = spi;
	ts->tx = devm_kmalloc(dev, FT8722_DATA_OFFSET + FT8722_PACKET_SIZE + 2,
			      GFP_KERNEL);
	ts->rx = devm_kmalloc(dev, FT8722_DATA_OFFSET + FT8722_PACKET_SIZE + 2,
			      GFP_KERNEL);
	if (!ts->tx || !ts->rx)
		return -ENOMEM;

	ts->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ts->reset))
		return dev_err_probe(dev, PTR_ERR(ts->reset), "reset GPIO missing\n");
	irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(irq_gpio))
		return dev_err_probe(dev, PTR_ERR(irq_gpio), "IRQ GPIO missing\n");
	irq = gpiod_to_irq(irq_gpio);
	if (irq < 0)
		return dev_err_probe(dev, irq, "cannot map IRQ GPIO\n");

	ret = device_property_read_string(dev, "firmware-name", &filename);
	if (ret)
		return dev_err_probe(dev, ret, "firmware-name missing\n");
	ret = request_firmware_direct(&fw, filename, dev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot load %s\n", filename);
	ret = ft8722_start(ts, fw);
	release_firmware(fw);
	if (ret)
		return dev_err_probe(dev, ret, "controller startup failed\n");

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;
	ts->input->name = "FocalTech FT8722 Touchscreen";
	ts->input->id.bustype = BUS_SPI;
	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, 1079, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, 2399, 0, 0);
	touchscreen_parse_properties(ts->input, true, &ts->props);
	ret = input_mt_init_slots(ts->input, FT8722_CONTACTS,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret)
		return ret;
	ret = input_register_device(ts->input);
	if (ret)
		return ret;

	return devm_request_threaded_irq(dev, irq, NULL, ft8722_irq,
					 IRQF_ONESHOT | IRQF_TRIGGER_FALLING,
					 dev_name(dev), ts);
}

static const struct of_device_id ft8722_of_match[] = {
	{ .compatible = "focaltech,ft8722" },
	{}
};
MODULE_DEVICE_TABLE(of, ft8722_of_match);

static const struct spi_device_id ft8722_spi_ids[] = {
	{ "ft8722" },
	{}
};
MODULE_DEVICE_TABLE(spi, ft8722_spi_ids);

static struct spi_driver ft8722_driver = {
	.driver = {
		.name = "ft8722",
		.of_match_table = ft8722_of_match,
	},
	.probe = ft8722_probe,
	.id_table = ft8722_spi_ids,
};
module_spi_driver(ft8722_driver);

MODULE_DESCRIPTION("FocalTech FT8722 SPI touchscreen");
MODULE_LICENSE("GPL");
