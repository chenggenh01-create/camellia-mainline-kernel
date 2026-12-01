// SPDX-License-Identifier: GPL-2.0-only

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/spi/spi.h>

#define ICM40607_ACCEL_DATA_X		0x1f
#define ICM40607_ACCEL_DATA_Y		0x21
#define ICM40607_ACCEL_DATA_Z		0x23
#define ICM40607_PWR_MGMT0		0x4e
#define ICM40607_ACCEL_MODE		GENMASK(1, 0)
#define ICM40607_ACCEL_LOW_NOISE		0x03
#define ICM40607_ACCEL_CONFIG0		0x50
#define ICM40607_ACCEL_FS_ODR		GENMASK(7, 0)
#define ICM40607_ACCEL_16G_1KHZ		0x06
#define ICM40607_WHO_AM_I		0x75
#define ICM40607_CHIP_ID		0x38

struct icm40607_data {
	struct regmap *regmap;
	struct iio_mount_matrix orientation;
};

static const struct iio_mount_matrix *
icm40607_get_mount_matrix(const struct iio_dev *indio_dev,
			  const struct iio_chan_spec *chan)
{
	struct icm40607_data *data = iio_priv(indio_dev);

	return &data->orientation;
}

static const struct iio_chan_spec_ext_info icm40607_ext_info[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_DIR, icm40607_get_mount_matrix),
	{ }
};

#define ICM40607_CHANNEL(axis) {					\
	.type = IIO_ACCEL,					\
	.modified = 1,						\
	.channel2 = IIO_MOD_##axis,				\
	.address = ICM40607_ACCEL_DATA_##axis,			\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),	\
	.ext_info = icm40607_ext_info,				\
}

static const struct iio_chan_spec icm40607_channels[] = {
	ICM40607_CHANNEL(X),
	ICM40607_CHANNEL(Y),
	ICM40607_CHANNEL(Z),
};

static int icm40607_read_raw(struct iio_dev *indio_dev,
			     const struct iio_chan_spec *chan,
			     int *val, int *val2, long mask)
{
	struct icm40607_data *data = iio_priv(indio_dev);
	__be16 sample;
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = regmap_bulk_read(data->regmap, chan->address,
				       &sample, sizeof(sample));
		if (ret)
			return ret;

		*val = (s16)be16_to_cpu(sample);
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		/* 9.80665 m/s^2 per g, with 2048 LSB per g at +/-16 g. */
		*val = 0;
		*val2 = 4788403;
		return IIO_VAL_INT_PLUS_NANO;
	default:
		return -EINVAL;
	}
}

static const struct iio_info icm40607_info = {
	.read_raw = icm40607_read_raw,
};

static const struct regmap_config icm40607_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = ICM40607_WHO_AM_I,
	.read_flag_mask = BIT(7),
};

static void icm40607_disable(void *regmap)
{
	regmap_update_bits(regmap, ICM40607_PWR_MGMT0, ICM40607_ACCEL_MODE, 0);
}

static int icm40607_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct icm40607_data *data;
	struct iio_dev *indio_dev;
	unsigned int chip_id;
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->regmap = devm_regmap_init_spi(spi, &icm40607_regmap_config);
	if (IS_ERR(data->regmap))
		return PTR_ERR(data->regmap);

	ret = regmap_read(data->regmap, ICM40607_WHO_AM_I, &chip_id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read chip ID\n");

	if (chip_id != ICM40607_CHIP_ID)
		return dev_err_probe(dev, -ENODEV, "unexpected chip ID %#x\n", chip_id);

	ret = iio_read_mount_matrix(dev, &data->orientation);
	if (ret)
		return ret;

	ret = regmap_update_bits(data->regmap, ICM40607_ACCEL_CONFIG0,
				 ICM40607_ACCEL_FS_ODR, ICM40607_ACCEL_16G_1KHZ);
	if (ret)
		return ret;

	ret = regmap_update_bits(data->regmap, ICM40607_PWR_MGMT0,
				 ICM40607_ACCEL_MODE, ICM40607_ACCEL_LOW_NOISE);
	if (ret)
		return ret;

	ret = devm_add_action_or_reset(dev, icm40607_disable, data->regmap);
	if (ret)
		return ret;

	msleep(50);
	indio_dev->name = "icm40607";
	indio_dev->info = &icm40607_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = icm40607_channels;
	indio_dev->num_channels = ARRAY_SIZE(icm40607_channels);

	return devm_iio_device_register(dev, indio_dev);
}

static const struct of_device_id icm40607_of_match[] = {
	{ .compatible = "invensense,icm40607" },
	{ }
};
MODULE_DEVICE_TABLE(of, icm40607_of_match);

static const struct spi_device_id icm40607_ids[] = {
	{ "icm40607" },
	{ }
};
MODULE_DEVICE_TABLE(spi, icm40607_ids);

static struct spi_driver icm40607_driver = {
	.driver = {
		.name = "icm40607",
		.of_match_table = icm40607_of_match,
	},
	.probe = icm40607_probe,
	.id_table = icm40607_ids,
};
module_spi_driver(icm40607_driver);

MODULE_DESCRIPTION("Polled SPI accelerometer for the InvenSense ICM-40607");
MODULE_LICENSE("GPL");
