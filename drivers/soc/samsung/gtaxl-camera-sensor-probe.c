// SPDX-License-Identifier: GPL-2.0
/*
 * Power-on and identification check of the Galaxy Tab A 10.1 rear sensor
 * (S5K4H5YC). Powers the sensor in the order of the vendor kernel
 * (fimc-is-device-module-4h5yc.c), reads the ID registers over I2C and
 * powers it off again. No V4L2 device is created.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/regulator/consumer.h>

/* registers read by the vendor driver; no expected value is defined there */
#define REG_MODEL_ID		0x0000	/* 16 bit */
#define REG_REVISION		0x0002	/* 8 bit */

#define VDDCORE_UV		1200000

struct gtaxl_sensor {
	struct i2c_client *client;
	struct clk *mclk;
	struct gpio_desc *reset;
	struct gpio_desc *avdd_en;
	struct regulator *vddcore;
	struct regulator *vddaf;
	struct regulator *vddio;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_off;
	struct pinctrl_state *pins_mclk;
};

static int gtaxl_sensor_power_on(struct gtaxl_sensor *s)
{
	struct device *dev = &s->client->dev;
	int ret;

	/* asserted reset, the pin is low */
	gpiod_set_value_cansleep(s->reset, 1);
	gpiod_set_value_cansleep(s->avdd_en, 1);

	ret = regulator_enable(s->vddcore);
	if (ret)
		goto err_avdd;
	ret = regulator_enable(s->vddaf);
	if (ret)
		goto err_core;
	usleep_range(5000, 5500);
	ret = regulator_enable(s->vddio);
	if (ret)
		goto err_af;
	usleep_range(2000, 2500);

	ret = clk_prepare_enable(s->mclk);
	if (ret)
		goto err_io;
	ret = pinctrl_select_state(s->pinctrl, s->pins_mclk);
	if (ret)
		goto err_clk;
	usleep_range(50, 100);

	gpiod_set_value_cansleep(s->reset, 0);
	usleep_range(1320, 1500);

	dev_info(dev, "powered: core %d uV, mclk %lu Hz\n",
		 regulator_get_voltage(s->vddcore), clk_get_rate(s->mclk));
	return 0;

err_clk:
	clk_disable_unprepare(s->mclk);
err_io:
	regulator_disable(s->vddio);
err_af:
	regulator_disable(s->vddaf);
err_core:
	regulator_disable(s->vddcore);
err_avdd:
	gpiod_set_value_cansleep(s->avdd_en, 0);
	return ret;
}

static void gtaxl_sensor_power_off(struct gtaxl_sensor *s)
{
	regulator_disable(s->vddaf);
	usleep_range(90, 150);
	pinctrl_select_state(s->pinctrl, s->pins_off);
	gpiod_set_value_cansleep(s->reset, 1);
	clk_disable_unprepare(s->mclk);
	regulator_disable(s->vddio);
	regulator_disable(s->vddcore);
	gpiod_set_value_cansleep(s->avdd_en, 0);
}

static int gtaxl_sensor_read(struct i2c_client *client, u16 reg, u8 *val,
			     u16 len)
{
	u8 addr[2] = { reg >> 8, reg & 0xff };
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .len = sizeof(addr), .buf = addr },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = len,
		  .buf = val },
	};
	int ret;

	ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;

	return ret == ARRAY_SIZE(msgs) ? 0 : -EIO;
}

static int gtaxl_sensor_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct gtaxl_sensor *s;
	u8 model[2], rev;
	int ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->client = client;

	s->mclk = devm_clk_get(dev, "mclk");
	if (IS_ERR(s->mclk))
		return dev_err_probe(dev, PTR_ERR(s->mclk), "no mclk\n");

	s->vddcore = devm_regulator_get(dev, "vddcore");
	if (IS_ERR(s->vddcore))
		return dev_err_probe(dev, PTR_ERR(s->vddcore), "no vddcore\n");
	s->vddaf = devm_regulator_get(dev, "vddaf");
	if (IS_ERR(s->vddaf))
		return dev_err_probe(dev, PTR_ERR(s->vddaf), "no vddaf\n");
	s->vddio = devm_regulator_get(dev, "vddio");
	if (IS_ERR(s->vddio))
		return dev_err_probe(dev, PTR_ERR(s->vddio), "no vddio\n");

	s->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(s->reset))
		return dev_err_probe(dev, PTR_ERR(s->reset), "no reset gpio\n");
	s->avdd_en = devm_gpiod_get(dev, "avdd-enable", GPIOD_OUT_LOW);
	if (IS_ERR(s->avdd_en))
		return dev_err_probe(dev, PTR_ERR(s->avdd_en),
				     "no avdd gpio\n");

	s->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(s->pinctrl))
		return dev_err_probe(dev, PTR_ERR(s->pinctrl), "no pinctrl\n");
	s->pins_off = pinctrl_lookup_state(s->pinctrl, "default");
	s->pins_mclk = pinctrl_lookup_state(s->pinctrl, "mclk");
	if (IS_ERR(s->pins_off) || IS_ERR(s->pins_mclk))
		return dev_err_probe(dev, -EINVAL, "missing pin states\n");

	/* never power the sensor with a wrong core rail setting */
	ret = regulator_get_voltage(s->vddcore);
	if (ret != VDDCORE_UV)
		return dev_err_probe(dev, -EINVAL, "vddcore is %d uV\n", ret);

	ret = gtaxl_sensor_power_on(s);
	if (ret)
		return dev_err_probe(dev, ret, "power on failed\n");

	ret = gtaxl_sensor_read(client, REG_MODEL_ID, model, sizeof(model));
	if (!ret)
		ret = gtaxl_sensor_read(client, REG_REVISION, &rev, 1);

	if (ret)
		dev_err(dev, "4h5yc: chip id read failed: %d\n", ret);
	else
		dev_info(dev, "4h5yc: chip id 0x%02x%02x, revision 0x%02x\n",
			 model[0], model[1], rev);

	gtaxl_sensor_power_off(s);

	return ret;
}

static const struct of_device_id gtaxl_sensor_of_match[] = {
	{ .compatible = "samsung,gtaxl-s5k4h5yc-probe" },
	{ }
};
MODULE_DEVICE_TABLE(of, gtaxl_sensor_of_match);

static struct i2c_driver gtaxl_sensor_driver = {
	.probe = gtaxl_sensor_probe,
	.driver = {
		.name = "gtaxl-4h5yc-probe",
		.of_match_table = gtaxl_sensor_of_match,
	},
};
module_i2c_driver(gtaxl_sensor_driver);

MODULE_DESCRIPTION("gtaxl rear camera sensor identification check");
MODULE_LICENSE("GPL");
