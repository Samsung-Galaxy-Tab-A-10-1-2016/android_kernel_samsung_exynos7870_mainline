// SPDX-License-Identifier: GPL-2.0
/*
 * Universal7870 RT5659 ASoC machine driver (Set A: base)
 *
 * Written for Linux 6.18 ASoC APIs using DAI link and routing definitions
 * from Samsung Exynos7870 3.18.140 kernel (universal7870-rt5659.c).
 */

#include <linux/clk.h>
#include <linux/gpio/consumer.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <sound/jack.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "i2s.h"
#include "../codecs/rt5659.h"

/*
 * As on stock 3.18, the codec MCLK is the 26 MHz oscillator driven on
 * CLKOUT. clk-exynos-clkout does not provide that output on Exynos7870.
 */
#define PMU_DEBUG			0x0a00
#define PMU_CLKOUT_MASK			0x1f01
#define PMU_CLKOUT_XXTI			0x1f00

#define CODEC_MCLK_RATE			26000000
#define CODEC_SYSCLK_RATE		24576000

struct universal7870_rt5659_priv {
	struct snd_soc_card card;
	struct snd_soc_jack headset_jack;
	struct clk *xclkout;
};

static struct snd_soc_jack_pin headset_jack_pins[] = {
	{
		.pin = "HP",
		.mask = SND_JACK_HEADPHONE,
	},
	{
		.pin = "Headset Mic",
		.mask = SND_JACK_MICROPHONE,
	},
};

static const struct snd_soc_dapm_widget universal7870_widgets[] = {
	SND_SOC_DAPM_HP("HP", NULL),
	SND_SOC_DAPM_SPK("SPK", NULL),
	SND_SOC_DAPM_SPK("RCV", NULL),
	SND_SOC_DAPM_MIC("Headset Mic", NULL),
	SND_SOC_DAPM_MIC("Main Mic", NULL),
};

static const struct snd_kcontrol_new universal7870_controls[] = {
	SOC_DAPM_PIN_SWITCH("HP"),
	SOC_DAPM_PIN_SWITCH("SPK"),
	SOC_DAPM_PIN_SWITCH("RCV"),
	SOC_DAPM_PIN_SWITCH("Headset Mic"),
	SOC_DAPM_PIN_SWITCH("Main Mic"),
};

static int universal7870_rt5659_hw_params(struct snd_pcm_substream *substream,
					  struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	int ret;

	ret = snd_soc_dai_set_pll(codec_dai, 0, RT5659_PLL1_S_MCLK,
				  CODEC_MCLK_RATE, CODEC_SYSCLK_RATE);
	if (ret)
		return ret;

	return snd_soc_dai_set_sysclk(codec_dai, RT5659_SCLK_S_PLL1,
				      CODEC_SYSCLK_RATE, SND_SOC_CLOCK_IN);
}

static int universal7870_rt5659_init(struct snd_soc_pcm_runtime *rtd)
{
	struct universal7870_rt5659_priv *priv =
		snd_soc_card_get_drvdata(rtd->card);
	int ret;

	ret = snd_soc_card_jack_new_pins(rtd->card, "Headset",
					 SND_JACK_HEADSET | SND_JACK_BTN_0,
					 &priv->headset_jack,
					 headset_jack_pins,
					 ARRAY_SIZE(headset_jack_pins));
	if (ret) {
		dev_err(rtd->card->dev, "failed to create headset jack: %d\n",
			ret);
		return ret;
	}

	snd_soc_component_set_jack(snd_soc_rtd_to_codec(rtd, 0)->component,
				   &priv->headset_jack, NULL);

	return 0;
}

static const struct snd_soc_ops universal7870_rt5659_ops = {
	.hw_params = universal7870_rt5659_hw_params,
};

/* I2S0 -> audio mixer (S1402X) -> RT5659 */
SND_SOC_DAILINK_DEFS(pri,
	DAILINK_COMP_ARRAY(COMP_CPU(SAMSUNG_I2S_DAI)),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "audmixer-ap")),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

/* Secondary FIFO of I2S0, mixed into the same I2S stream */
SND_SOC_DAILINK_DEFS(sec,
	DAILINK_COMP_ARRAY(COMP_CPU(SAMSUNG_I2S_DAI_SEC)),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "audmixer-ap")),
	DAILINK_COMP_ARRAY(COMP_PLATFORM("148a0000.i2s-sec")));

SND_SOC_DAILINK_DEF(mixer_cpu,
	DAILINK_COMP_ARRAY(COMP_CPU("audmixer-codec")));
SND_SOC_DAILINK_DEF(mixer_codec,
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "rt5659-aif1")));

static const struct snd_soc_pcm_stream universal7870_codec_params = {
	.formats = SNDRV_PCM_FMTBIT_S24_LE,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
};

static struct snd_soc_dai_link universal7870_rt5659_dai[] = {
	{
		/* PCM device 0: playback and capture of the audio HAL */
		.name = "universal7870-rt5659-pri",
		.stream_name = "i2s0-pri",
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBC_CFC,
		SND_SOC_DAILINK_REG(pri),
	},
	{
		/*
		 * PCM device 1: deep buffer playback of the audio HAL. The
		 * device number is the link index, so this must stay second.
		 */
		.name = "universal7870-rt5659-sec",
		.stream_name = "i2s0-sec",
		.playback_only = 1,
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBC_CFC,
		SND_SOC_DAILINK_REG(sec),
	},
	{
		.name = "mixer-codec",
		.ops = &universal7870_rt5659_ops,
		.init = universal7870_rt5659_init,
		.c2c_params = &universal7870_codec_params,
		.num_c2c_params = 1,
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBC_CFC,
		SND_SOC_DAILINK_REG(mixer_cpu, mixer_codec),
	},
};

static int universal7870_rt5659_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct universal7870_rt5659_priv *priv;
	struct snd_soc_card *card;
	struct device_node *cpu_np, *codec_np, *mixer_np;
	struct regmap *pmu;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	card = &priv->card;
	card->dev = dev;
	card->owner = THIS_MODULE;
	card->name = "universal7870-rt5659";
	card->dai_link = universal7870_rt5659_dai;
	card->num_links = ARRAY_SIZE(universal7870_rt5659_dai);
	card->dapm_widgets = universal7870_widgets;
	card->num_dapm_widgets = ARRAY_SIZE(universal7870_widgets);
	card->controls = universal7870_controls;
	card->num_controls = ARRAY_SIZE(universal7870_controls);
	snd_soc_card_set_drvdata(card, priv);

	pmu = syscon_regmap_lookup_by_phandle(np, "samsung,pmu-syscon");
	if (IS_ERR(pmu))
		return dev_err_probe(dev, PTR_ERR(pmu),
				     "missing samsung,pmu-syscon\n");

	ret = regmap_update_bits(pmu, PMU_DEBUG, PMU_CLKOUT_MASK,
				 PMU_CLKOUT_XXTI);
	if (ret)
		return ret;

	if (of_property_present(np, "samsung,audio-routing")) {
		ret = snd_soc_of_parse_audio_routing(card,
						     "samsung,audio-routing");
		if (ret)
			return ret;
	}

	cpu_np = of_parse_phandle(np, "samsung,audio-cpu", 0);
	if (!cpu_np)
		return dev_err_probe(dev, -EINVAL,
				     "missing samsung,audio-cpu phandle\n");

	codec_np = of_parse_phandle(np, "samsung,audio-codec", 0);
	if (!codec_np) {
		of_node_put(cpu_np);
		return dev_err_probe(dev, -EINVAL,
				     "missing samsung,audio-codec phandle\n");
	}

	mixer_np = of_parse_phandle(np, "samsung,audio-mixer", 0);
	if (!mixer_np) {
		of_node_put(codec_np);
		of_node_put(cpu_np);
		return dev_err_probe(dev, -EINVAL,
				     "missing samsung,audio-mixer phandle\n");
	}

	universal7870_rt5659_dai[0].cpus->of_node = cpu_np;
	universal7870_rt5659_dai[0].platforms->of_node = cpu_np;
	universal7870_rt5659_dai[0].codecs->of_node = mixer_np;
	universal7870_rt5659_dai[1].cpus->of_node = cpu_np;
	universal7870_rt5659_dai[1].codecs->of_node = mixer_np;
	universal7870_rt5659_dai[2].cpus->of_node = mixer_np;
	universal7870_rt5659_dai[2].codecs->of_node = codec_np;

	priv->xclkout = devm_clk_get_optional_enabled(dev, "xclkout");
	if (IS_ERR(priv->xclkout)) {
		ret = PTR_ERR(priv->xclkout);
		goto put_nodes;
	}

	ret = devm_snd_soc_register_card(dev, card);
put_nodes:
	of_node_put(mixer_np);
	of_node_put(cpu_np);
	of_node_put(codec_np);
	return ret;
}

static const struct of_device_id universal7870_rt5659_of_match[] = {
	{ .compatible = "samsung,universal7870-rt5659" },
	{ }
};
MODULE_DEVICE_TABLE(of, universal7870_rt5659_of_match);

static struct platform_driver universal7870_rt5659_driver = {
	.driver = {
		.name = "universal7870-rt5659",
		.of_match_table = universal7870_rt5659_of_match,
		.pm = &snd_soc_pm_ops,
	},
	.probe = universal7870_rt5659_probe,
};
module_platform_driver(universal7870_rt5659_driver);

MODULE_DESCRIPTION("ALSA SoC Universal7870 RT5659 Machine Driver");
MODULE_LICENSE("GPL");
