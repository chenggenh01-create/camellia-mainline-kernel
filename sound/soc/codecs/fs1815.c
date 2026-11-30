// SPDX-License-Identifier: GPL-2.0-only
/*
 * FourSemi FS1815 analog amplifier.
 * Power sequencing and Camellia speaker tuning from the Xiaomi Camellia
 * vendor kernel (sound/soc/mediatek/fs1815n, fs1815.fsm music profile).
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <sound/soc.h>

#define FS1815_DEVID		0x01
#define FS1815_REVID		0x02
#define FS1815_CHIPINI		0x0e
#define FS1815_PWRCTRL		0x10
#define FS1815_SYSCTRL		0x11
#define FS1815_SPKCOEF		0x14

struct fs1815 {
	struct gpio_desc *reset;
	struct regmap *regmap;
};

static const struct reg_sequence camellia_common[] = {
	{ FS1815_SYSCTRL, 0x0001 },
};

static const struct reg_sequence camellia_protection[] = {
	{ 0x4c, 0x7008 }, { 0x29, 0x000a }, { 0x2a, 0x0030 },
	{ 0x58, 0x827a }, { 0x59, 0xd821 }, { 0x5a, 0xd841 },
	{ 0x5b, 0xd07b }, { 0x5c, 0xd800 }, { 0x88, 0xa000 },
	{ 0x89, 0x0032 }, { 0x1f, 0xca91 }, { 0xe1, 0x5407 },
	{ 0xe8, 0x98cc }, { 0x1f, 0x0000 }, { 0x8f, 0x0001 },
	{ 0x90, 0xcd0c }, { 0x91, 0x8320 }, { 0x92, 0xcd00 },
	{ 0x93, 0xb840 }, { 0x94, 0xbcde }, { 0x95, 0xa850 },
	{ 0x96, 0xabcd }, { 0x97, 0x0860 }, { 0x98, 0x9abc },
	{ 0x99, 0x0000 }, { 0x9a, 0xf2a8 }, { 0x9b, 0xf0a8 },
	{ 0x9c, 0xffa8 }, { 0x9d, 0xff28 }, { 0x9e, 0xff00 },
	{ 0xb8, 0x0002 },
};

struct fs1815_setting {
	unsigned int reg;
	unsigned int mask;
	unsigned int value;
};

static const struct fs1815_setting camellia_music[] = {
	{ 0x4c, 0x0008, 0x0000 }, { 0x23, 0xffff, 0x0003 },
	{ 0x20, 0xffff, 0x0f22 }, { 0x18, 0xffff, 0x000c },
	{ 0x1f, 0xffff, 0xca91 }, { 0x58, 0xffff, 0x821a },
	{ 0x59, 0xf000, 0x0000 }, { 0x19, 0x001f, 0x0013 },
	{ 0x5a, 0xffff, 0xf8c0 }, { 0xbc, 0x01f0, 0x0010 },
	{ 0x1f, 0xffff, 0x0000 },
};

static int fs1815_enable(struct fs1815 *amp)
{
	struct regmap *regmap = amp->regmap;
	unsigned int value;
	int ret;

	gpiod_set_value_cansleep(amp->reset, 0);
	usleep_range(5000, 6000);

	/* The device may NACK the software reset while it reboots. */
	regmap_write(regmap, FS1815_PWRCTRL, 0x0002);
	msleep(15);
	ret = regmap_write(regmap, FS1815_PWRCTRL, 0x0001);
	if (ret)
		return ret;

	ret = regmap_read_poll_timeout(regmap, FS1815_CHIPINI, value,
				       value == 0x0003 || value == 0x0300, 1000, 20000);
	if (ret)
		return ret;

	/* Temperature coefficient from the Camellia speaker preset. */
	ret = regmap_write(regmap, FS1815_SPKCOEF, 0x0102 << 1);
	if (ret)
		return ret;
	ret = regmap_multi_reg_write(regmap, camellia_common, ARRAY_SIZE(camellia_common));
	if (ret)
		return ret;
	ret = regmap_set_bits(regmap, 0x3e, BIT(15));
	if (ret)
		return ret;
	ret = regmap_multi_reg_write(regmap, camellia_protection,
				     ARRAY_SIZE(camellia_protection));
	if (ret)
		return ret;

	for (size_t i = 0; i < ARRAY_SIZE(camellia_music); i++) {
		const struct fs1815_setting *setting = &camellia_music[i];

		ret = regmap_update_bits(regmap, setting->reg, setting->mask, setting->value);
		if (ret)
			return ret;
	}

	ret = regmap_write(regmap, FS1815_SYSCTRL, 0x008f);
	if (ret)
		return ret;
	ret = regmap_write(regmap, FS1815_PWRCTRL, 0x0000);
	if (ret)
		return ret;
	msleep(10);
	return 0;
}

static int fs1815_event(struct snd_soc_dapm_widget *widget,
			struct snd_kcontrol *control, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(widget->dapm);
	struct fs1815 *amp = snd_soc_component_get_drvdata(component);
	int ret;

	if (event == SND_SOC_DAPM_POST_PMU) {
		ret = fs1815_enable(amp);
		if (ret) {
			gpiod_set_value_cansleep(amp->reset, 1);
			dev_err(component->dev, "amplifier startup failed: %d\n", ret);
		}
		return ret;
	}

	regmap_write(amp->regmap, FS1815_PWRCTRL, 0x0001);
	regmap_write(amp->regmap, FS1815_SYSCTRL, 0x0000);
	msleep(10);
	gpiod_set_value_cansleep(amp->reset, 1);
	return 0;
}

static const struct snd_soc_dapm_widget fs1815_widgets[] = {
	SND_SOC_DAPM_INPUT("FS1815 IN"),
	SND_SOC_DAPM_PGA_E("FS1815 Amp", SND_SOC_NOPM, 0, 0, NULL, 0,
			   fs1815_event, SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_OUTPUT("FS1815 OUT"),
};

static const struct snd_soc_dapm_route fs1815_routes[] = {
	{ "FS1815 Amp", NULL, "FS1815 IN" },
	{ "FS1815 OUT", NULL, "FS1815 Amp" },
};

static const struct snd_soc_component_driver fs1815_component = {
	.dapm_widgets = fs1815_widgets,
	.num_dapm_widgets = ARRAY_SIZE(fs1815_widgets),
	.dapm_routes = fs1815_routes,
	.num_dapm_routes = ARRAY_SIZE(fs1815_routes),
};

static const struct regmap_config fs1815_regmap = {
	.reg_bits = 8,
	.val_bits = 16,
	.val_format_endian = REGMAP_ENDIAN_BIG,
};

static int fs1815_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct fs1815 *amp;
	unsigned int id = 0, revision = 0;
	int ret;

	amp = devm_kzalloc(dev, sizeof(*amp), GFP_KERNEL);
	if (!amp)
		return -ENOMEM;

	amp->regmap = devm_regmap_init_i2c(client, &fs1815_regmap);
	if (IS_ERR(amp->regmap))
		return PTR_ERR(amp->regmap);

	amp->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(amp->reset))
		return dev_err_probe(dev, PTR_ERR(amp->reset), "unable to request reset GPIO\n");
	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(amp->reset, 0);
	usleep_range(5000, 6000);
	ret = regmap_read(amp->regmap, FS1815_DEVID, &id);
	if (!ret)
		ret = regmap_read(amp->regmap, FS1815_REVID, &revision);
	gpiod_set_value_cansleep(amp->reset, 1);
	if (ret)
		return dev_err_probe(dev, ret, "unable to read amplifier identification\n");
	if (id != 0x0012 || revision != 0x0012)
		return dev_err_probe(dev, -ENODEV, "unsupported amplifier ID %#x revision %#x\n",
				     id, revision);

	i2c_set_clientdata(client, amp);
	return devm_snd_soc_register_component(dev, &fs1815_component, NULL, 0);
}

static const struct of_device_id fs1815_of_match[] = {
	{ .compatible = "xiaomi,camellia-fs1815" },
	{ }
};
MODULE_DEVICE_TABLE(of, fs1815_of_match);

static struct i2c_driver fs1815_driver = {
	.driver = {
		.name = "fs1815",
		.of_match_table = fs1815_of_match,
	},
	.probe = fs1815_probe,
};
module_i2c_driver(fs1815_driver);

MODULE_DESCRIPTION("FourSemi FS1815 Camellia speaker amplifier");
MODULE_LICENSE("GPL");
