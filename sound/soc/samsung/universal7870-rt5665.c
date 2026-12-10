// SPDX-License-Identifier: GPL-2.0
/*
 * Universal7870 RT5665 + SMA1303 L/R + S1402X ASoC machine driver
 * (Set B: revision 07 only)
 *
 * Written for Linux 6.18 ASoC APIs using DAI link, codec, and routing
 * definitions from Samsung Exynos7870 3.18.140 kernel (universal7870-rt5665.c
 * and exynos7870-gtaxl_sound_07.dtsi).
 */

#include <linux/clk.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/jack.h>
#include <sound/soc.h>

#include "i2s.h"

struct universal7870_rt5665_priv {
	struct snd_soc_card card;
	struct snd_soc_jack headset_jack;
	struct clk *xclkout;
	const char *mixer_paths;
};

static struct snd_soc_jack_pin rt5665_headset_pins[] = {
	{
		.pin = "HEADPHONE",
		.mask = SND_JACK_HEADPHONE,
	},
	{
		.pin = "HEADSETMIC",
		.mask = SND_JACK_MICROPHONE,
	},
};

static int universal7870_rt5665_hw_params(struct snd_pcm_substream *substream,
					  struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *codec_dai;
	unsigned int freq = params_rate(params) * 256;
	int i, ret;

	for_each_rtd_codec_dais(rtd, i, codec_dai) {
		ret = snd_soc_dai_set_sysclk(codec_dai, 0, freq,
					     SND_SOC_CLOCK_IN);
		if (ret < 0 && ret != -ENOTSUPP)
			return ret;
	}

	return 0;
}

static int universal7870_rt5665_init(struct snd_soc_pcm_runtime *rtd)
{
	struct universal7870_rt5665_priv *priv =
		snd_soc_card_get_drvdata(rtd->card);
	int ret;

	ret = snd_soc_card_jack_new_pins(rtd->card, "Headset",
					 SND_JACK_HEADSET | SND_JACK_BTN_0,
					 &priv->headset_jack,
					 rt5665_headset_pins,
					 ARRAY_SIZE(rt5665_headset_pins));
	if (ret)
		return ret;

	snd_soc_component_set_jack(snd_soc_rtd_to_codec(rtd, 0)->component,
				   &priv->headset_jack, NULL);

	return 0;
}

static const struct snd_soc_ops universal7870_rt5665_ops = {
	.hw_params = universal7870_rt5665_hw_params,
};

SND_SOC_DAILINK_DEFS(pri_rt5665,
	DAILINK_COMP_ARRAY(COMP_CPU(SAMSUNG_I2S_DAI)),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "rt5665-aif1"),
			   COMP_CODEC(NULL, "sma1303-amplifier"),
			   COMP_CODEC(NULL, "sma1303-amplifier")),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

static struct snd_soc_dai_link universal7870_rt5665_dai[] = {
	{
		.name = "universal7870-rt5665-pri",
		.stream_name = "i2s0-pri",
		.ops = &universal7870_rt5665_ops,
		.init = universal7870_rt5665_init,
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBS_CFS,
		SND_SOC_DAILINK_REG(pri_rt5665),
	},
};

static int universal7870_rt5665_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct universal7870_rt5665_priv *priv;
	struct snd_soc_card *card;
	struct device_node *cpu_np, *codec_np, *amp_l_np, *amp_r_np;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	card = &priv->card;
	card->dev = dev;
	card->owner = THIS_MODULE;
	card->name = "universal7870-rt5665";
	card->dai_link = universal7870_rt5665_dai;
	card->num_links = ARRAY_SIZE(universal7870_rt5665_dai);
	snd_soc_card_set_drvdata(card, priv);

	of_property_read_string(np, "mixer-paths", &priv->mixer_paths);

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

	amp_l_np = of_parse_phandle(np, "samsung,codec", 2);
	amp_r_np = of_parse_phandle(np, "samsung,codec", 3);

	universal7870_rt5665_dai[0].cpus->of_node = cpu_np;
	universal7870_rt5665_dai[0].platforms->of_node = cpu_np;
	universal7870_rt5665_dai[0].codecs[0].of_node = codec_np;
	universal7870_rt5665_dai[0].codecs[1].of_node = amp_l_np;
	universal7870_rt5665_dai[0].codecs[2].of_node = amp_r_np;
	if (!amp_l_np || !amp_r_np)
		universal7870_rt5665_dai[0].num_codecs = 1;

	priv->xclkout = devm_clk_get_optional_enabled(dev, "xclkout");
	if (IS_ERR(priv->xclkout)) {
		ret = PTR_ERR(priv->xclkout);
		goto put_nodes;
	}

	ret = devm_snd_soc_register_card(dev, card);
put_nodes:
	of_node_put(amp_r_np);
	of_node_put(amp_l_np);
	of_node_put(codec_np);
	of_node_put(cpu_np);
	return ret;
}

static const struct of_device_id universal7870_rt5665_of_match[] = {
	{ .compatible = "samsung,universal7870-rt5665" },
	{ }
};
MODULE_DEVICE_TABLE(of, universal7870_rt5665_of_match);

static struct platform_driver universal7870_rt5665_driver = {
	.driver = {
		.name = "universal7870-rt5665",
		.of_match_table = universal7870_rt5665_of_match,
		.pm = &snd_soc_pm_ops,
	},
	.probe = universal7870_rt5665_probe,
};
module_platform_driver(universal7870_rt5665_driver);

MODULE_DESCRIPTION("ALSA SoC Universal7870 RT5665 Machine Driver (rev07)");
MODULE_LICENSE("GPL");
