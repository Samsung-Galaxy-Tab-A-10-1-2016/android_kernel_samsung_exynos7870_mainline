// SPDX-License-Identifier: GPL-2.0
/*
 * Universal7870 RT5659 ASoC machine driver (Set A: base)
 *
 * Written for Linux 6.18 ASoC APIs using DAI link and routing definitions
 * from Samsung Exynos7870 3.18.140 kernel (universal7870-rt5659.c).
 */

#include <linux/clk.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/jack.h>
#include <sound/soc.h>

#include "i2s.h"

struct universal7870_rt5659_priv {
	struct snd_soc_card card;
	struct snd_soc_jack headset_jack;
	struct clk *xclkout;
};

static struct snd_soc_jack_pin headset_jack_pins[] = {
	{
		.pin = "HEADPHONE",
		.mask = SND_JACK_HEADPHONE,
	},
	{
		.pin = "HEADSETMIC",
		.mask = SND_JACK_MICROPHONE,
	},
};

static int universal7870_rt5659_hw_params(struct snd_pcm_substream *substream,
					  struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	unsigned int freq = params_rate(params) * 256;
	int ret;

	ret = snd_soc_dai_set_sysclk(codec_dai, 0, freq, SND_SOC_CLOCK_IN);
	if (ret < 0 && ret != -ENOTSUPP)
		return ret;

	return 0;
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

SND_SOC_DAILINK_DEFS(pri,
	DAILINK_COMP_ARRAY(COMP_CPU(SAMSUNG_I2S_DAI)),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "rt5659-aif1")),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

static struct snd_soc_dai_link universal7870_rt5659_dai[] = {
	{
		.name = "universal7870-rt5659-pri",
		.stream_name = "i2s0-pri",
		.ops = &universal7870_rt5659_ops,
		.init = universal7870_rt5659_init,
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBS_CFS,
		SND_SOC_DAILINK_REG(pri),
	},
};

static int universal7870_rt5659_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct universal7870_rt5659_priv *priv;
	struct snd_soc_card *card;
	struct device_node *cpu_np, *codec_np;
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
	snd_soc_card_set_drvdata(card, priv);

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

	universal7870_rt5659_dai[0].cpus->of_node = cpu_np;
	universal7870_rt5659_dai[0].platforms->of_node = cpu_np;
	universal7870_rt5659_dai[0].codecs->of_node = codec_np;

	priv->xclkout = devm_clk_get_optional_enabled(dev, "xclkout");
	if (IS_ERR(priv->xclkout)) {
		ret = PTR_ERR(priv->xclkout);
		goto put_nodes;
	}

	ret = devm_snd_soc_register_card(dev, card);
put_nodes:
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
