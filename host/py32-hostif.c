// SPDX-License-Identifier: GPL-2.0-only
/*
 * py32-hostif.c - hwmon driver for the PY32 TRES host interface.
 *
 * The PY32 exposes an I2C slave register file (see Core/INC/tres_i2c_slave.h
 * in the firmware tree). This driver binds to it through the device tree and
 * publishes the four values worth watching from the SoC side:
 *
 *   fan1_input   0x0036  u16  BE  fan tach, RPM
 *   temp1_input  0x0038  s32  BE  cold side, milli-degC
 *   temp2_input  0x003C  s32  BE  hot side,  milli-degC
 *   temp3_input  0x0040  s32  BE  dew point, milli-degC
 *
 * Two properties of the firmware side shape this driver:
 *
 *  - The register pointer is 16 bits, MSB first. regmap with reg_bits=16
 *    emits exactly that (address write, repeated start, read), so no manual
 *    address handling is needed.
 *
 *  - Reg_LatchSensorBlock() runs once per transaction, at address match. A
 *    single 4-byte read of one field is therefore internally consistent;
 *    reading two fields in two transactions may straddle a control cycle.
 *    hwmon only promises per-attribute consistency, so that is fine. If a
 *    consumer ever needs a coherent view of all four, read 0x0036..0x0043 in
 *    one 14-byte transfer instead.
 *
 * There is no interrupt line from the PY32 to the SoC, so everything here is
 * polled by whoever reads the hwmon attributes.
 */

#include <linux/byteorder/generic.h>
#include <linux/err.h>
#include <linux/hwmon.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define PY32_REG_VERSION	0x0014
#define PY32_REG_UID		0x0024
#define PY32_REG_FANRPM		0x0036
#define PY32_REG_COLDTEMP	0x0038
#define PY32_REG_HOTTEMP	0x003c
#define PY32_REG_DEWPOINT	0x0040

#define PY32_IF_VERSION		0x06

struct py32_hostif {
	struct regmap *map;
};

static const struct regmap_config py32_regmap_config = {
	.reg_bits	= 16,
	.val_bits	= 8,
	.max_register	= PY32_REG_DEWPOINT + 3,
	.cache_type	= REGCACHE_NONE,	/* everything is live state */
};

static const char *const py32_temp_labels[] = { "cold", "hot", "dewpoint" };
static const char *const py32_fan_labels[] = { "fan" };

static umode_t py32_is_visible(const void *drvdata,
			       enum hwmon_sensor_types type,
			       u32 attr, int channel)
{
	switch (type) {
	case hwmon_temp:
		return channel < ARRAY_SIZE(py32_temp_labels) ? 0444 : 0;
	case hwmon_fan:
		return channel < ARRAY_SIZE(py32_fan_labels) ? 0444 : 0;
	default:
		return 0;
	}
}

static int py32_read(struct device *dev, enum hwmon_sensor_types type,
		     u32 attr, int channel, long *val)
{
	struct py32_hostif *priv = dev_get_drvdata(dev);
	__be32 be32;
	__be16 be16;
	int ret;

	switch (type) {
	case hwmon_temp:
		if (channel >= ARRAY_SIZE(py32_temp_labels))
			return -EOPNOTSUPP;

		ret = regmap_bulk_read(priv->map,
				       channel == 0 ? PY32_REG_COLDTEMP :
				       channel == 1 ? PY32_REG_HOTTEMP :
						      PY32_REG_DEWPOINT,
				       &be32, sizeof(be32));
		if (ret)
			return ret;

		/* The firmware already reports milli-degC, which is exactly
		 * what hwmon expects - no scaling, no rounding. */
		*val = (s32)be32_to_cpu(be32);
		return 0;

	case hwmon_fan:
		if (channel >= ARRAY_SIZE(py32_fan_labels))
			return -EOPNOTSUPP;

		ret = regmap_bulk_read(priv->map, PY32_REG_FANRPM,
				       &be16, sizeof(be16));
		if (ret)
			return ret;

		*val = be16_to_cpu(be16);
		return 0;

	default:
		return -EOPNOTSUPP;
	}
}

static int py32_read_string(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, const char **str)
{
	switch (type) {
	case hwmon_temp:
		if (channel >= ARRAY_SIZE(py32_temp_labels))
			return -EOPNOTSUPP;
		*str = py32_temp_labels[channel];
		return 0;
	case hwmon_fan:
		if (channel >= ARRAY_SIZE(py32_fan_labels))
			return -EOPNOTSUPP;
		*str = py32_fan_labels[channel];
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static const struct hwmon_ops py32_hwmon_ops = {
	.is_visible	= py32_is_visible,
	.read		= py32_read,
	.read_string	= py32_read_string,
};

static const struct hwmon_channel_info *py32_info[] = {
	HWMON_CHANNEL_INFO(temp,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(fan,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	NULL
};

static const struct hwmon_chip_info py32_chip_info = {
	.ops	= &py32_hwmon_ops,
	.info	= py32_info,
};

/* Factory constant, useful in field logs when several boards are on a bench. */
static void py32_log_uid(struct device *dev, struct regmap *map)
{
	u8 uid[12];
	int ret;

	ret = regmap_bulk_read(map, PY32_REG_UID, uid, sizeof(uid));
	if (ret)
		return;

	dev_info(dev, "PY32 UID %*phN\n", (int)sizeof(uid), uid);
}

static int py32_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct py32_hostif *priv;
	struct device *hwmon;
	unsigned int version;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->map = devm_regmap_init_i2c(client, &py32_regmap_config);
	if (IS_ERR(priv->map))
		return PTR_ERR(priv->map);

	dev_set_drvdata(dev, priv);

	/* Bind only to an interface we understand. The firmware asserts the
	 * same thing from its side: a host that speaks a different version
	 * must be rejected, not tolerated. */
	ret = regmap_read(priv->map, PY32_REG_VERSION, &version);
	if (ret)
		return dev_err_probe(dev, ret,
				     "no response at 0x%02x\n", client->addr);

	if (version != PY32_IF_VERSION)
		return dev_err_probe(dev, -ENODEV,
				     "interface version 0x%02x, driver speaks 0x%02x\n",
				     version, PY32_IF_VERSION);

	py32_log_uid(dev, priv->map);

	hwmon = devm_hwmon_device_register_with_info(dev, "py32", priv,
						     &py32_chip_info, NULL);
	return PTR_ERR_OR_ZERO(hwmon);
}

static const struct i2c_device_id py32_id[] = {
	{ "py32-hostif" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, py32_id);

static const struct of_device_id py32_of_match[] = {
	{ .compatible = "tres,py32-hostif" },
	{ }
};
MODULE_DEVICE_TABLE(of, py32_of_match);

static struct i2c_driver py32_driver = {
	.driver = {
		.name		= "py32-hostif",
		.of_match_table	= py32_of_match,
	},
	.probe		= py32_probe,
	.id_table	= py32_id,
};
module_i2c_driver(py32_driver);

MODULE_AUTHOR("TRES");
MODULE_DESCRIPTION("hwmon driver for the PY32 TRES host interface");
MODULE_LICENSE("GPL");
