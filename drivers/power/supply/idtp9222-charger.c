// SPDX-License-Identifier: GPL-2.0-only
/*
 * IDT P9222 Qi wireless charging receiver (LG judyln, i2c 0x61).
 *
 * Port of the LG msm-4.9 drivers/power/supply/idtp9222-charger.c.
 * The PMI8998 DCIN path carries the power; this driver configures the
 * receiver once it is on a pad, as on 4.9:
 * - FOD (foreign object detection) tables from DT, per TX id or BPP/EPP
 * - DC input current for 5 W (BPP) or 9 W (EPP/mid-power)
 * - charge status packets to the TX (CS100 at full) and EPT on overheat
 * - receiver disable (PMI8998 GPIO 9) while USB is present
 * - "wireless" power supply, VOLTAGE_MAX writable (thermal 9 V -> 5 V)
 *
 * 4.9 dependencies that do not exist on 5.4 are replaced:
 * - veneer IBAT/IDC passover around EPP link setup: not needed, the SMB2
 *   votables are not held by a veneer layer here
 * - CHARGING_ENABLED (set by LG's smb-lib on USB insertion): the driver
 *   follows the "usb" supply PRESENT itself
 * - battery CAPACITY_RAW >= rawfull (EoC): battery STATUS == FULL
 */

#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pmic-voter.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define IDTP9222_NAME_COMPATIBLE	"idt,p9222-charger"
#define IDTP9222_NAME_DRIVER		"idtp9222-charger"
#define IDTP9222_NAME_PSY		"wireless"

#define IDTP9222_VOLTAGE_MV_BPP		5000
#define IDTP9222_VOLTAGE_MV_EPP		9000

#define REG_ADDR_FIRMWARE	0x06
#define REG_ADDR_INT		0x36
#define REG_ADDR_VOUT		0x3C
#define REG_ADDR_CHGSTAT	0x3E
#define REG_ADDR_EPT		0x3F
#define REG_ADDR_OPMODE		0x4C
#define REG_ADDR_COMMAND	0x4E
#define REG_ADDR_TXID		0xC2

#define VOUT_V5P5		0x37
#define VOUT_V9P0		0x5A

#define EPT_BY_EOC		1
#define EPT_BY_OVERTEMP		3
#define EPT_BY_NORESPONSE	8

#define OPMODE_MIDPOWER		BIT(4)
#define OPMODE_WPC		BIT(5)
#define OPMODE_PMA		BIT(6)

#define SEND_CHGSTAT		BIT(4)
#define SEND_EPT		BIT(3)

#define DISABLE_BY_USB		"DISABLE_BY_USB"
#define DISABLE_IN_RECOVERY	"DISABLE_IN_RECOVERY"
#define WLC_CS100_VOTE		"WLC_CS100_VOTE"
#define WLC_THERMAL_VOTER	"WLC_THERMAL_VOTER"

#define OFFLINE_TIMER_MS	5000
#define RECOVERY_TIMER_MS	1000
#define OVERHEAT_TIMER_MS	3000
#define POLLING_TEMP_MS		30000

#define I2C_RETRY_COUNT		5
#define I2C_RETRY_DELAY_MS	10

enum idtp9222_opmode { UNKNOWN = 0, WPC, PMA };

struct idtp9222 {
	struct power_supply	*psy;
	struct i2c_client	*client;
	struct device		*dev;
	struct votable		*wlc_disable;
	struct votable		*wlc_voltage;
	struct mutex		lock;		/* status_* and opmode */

	struct delayed_work	timer_recovery;
	struct delayed_work	timer_setoff;
	struct delayed_work	timer_overheat;
	struct delayed_work	polling_temp;

	bool			status_onpad;
	bool			status_dcin;
	bool			status_full;
	bool			status_overheat;
	bool			dc_online;
	int			capacity;
	int			temperature;

	enum idtp9222_opmode	opmode_type;
	bool			opmode_midpower;

	int			gpio_idtfault;
	int			gpio_detached;
	int			gpio_disabled;

	int			bppcurr_ua;
	int			eppcurr_ua;
	int			overheat_dc;	/* deci-degC */
};

static bool idt_read(struct idtp9222 *idt, u16 reg, u8 *val)
{
	u8 addr[] = { reg >> 8, reg & 0xff };
	struct i2c_msg msg[] = {
		{ .addr = idt->client->addr, .flags = 0, .buf = addr, .len = 2 },
		{ .addr = idt->client->addr, .flags = I2C_M_RD, .buf = val, .len = 1 },
	};
	int retry;

	for (retry = 0; retry < I2C_RETRY_COUNT; retry++) {
		if (i2c_transfer(idt->client->adapter, msg, 2) == 2)
			return true;
		msleep(I2C_RETRY_DELAY_MS);
	}
	dev_err(idt->dev, "i2c read 0x%02x failed\n", reg);
	return false;
}

static bool idt_write(struct idtp9222 *idt, u16 reg, u8 val)
{
	u8 buf[] = { reg >> 8, reg & 0xff, val };
	struct i2c_msg msg = {
		.addr = idt->client->addr, .flags = 0, .buf = buf, .len = 3,
	};
	int retry;

	for (retry = 0; retry < I2C_RETRY_COUNT; retry++) {
		if (i2c_transfer(idt->client->adapter, &msg, 1) == 1)
			return true;
		msleep(I2C_RETRY_DELAY_MS);
	}
	dev_err(idt->dev, "i2c write 0x%02x=0x%02x failed\n", reg, val);
	return false;
}

static int idt_psy_int(const char *name, enum power_supply_property prop,
		       int *out)
{
	struct power_supply *psy = power_supply_get_by_name(name);
	union power_supply_propval val = { 0 };
	int rc;

	if (!psy)
		return -ENODEV;
	rc = power_supply_get_property(psy, prop, &val);
	power_supply_put(psy);
	if (!rc)
		*out = val.intval;
	return rc;
}

static void idt_set_current(struct idtp9222 *idt)
{
	struct power_supply *dc = power_supply_get_by_name("dc");
	union power_supply_propval ua = {
		.intval = idt->opmode_midpower ? idt->eppcurr_ua : idt->bppcurr_ua,
	};

	if (!dc)
		return;
	power_supply_set_property(dc, POWER_SUPPLY_PROP_CURRENT_MAX, &ua);
	power_supply_put(dc);
}

static void idt_set_fod(struct idtp9222 *idt)
{
	struct device_node *np = idt->dev->of_node;
	const u8 *addr, *fod = NULL;
	int len_addr = 0, len_fod = 0, i;
	char name[16];
	u8 txid = 0;

	addr = of_get_property(np, "idt,fod-addr", &len_addr);
	if (!addr)
		return;

	/* TX-specific table first, else the BPP/EPP default */
	if (idt_read(idt, REG_ADDR_TXID, &txid)) {
		snprintf(name, sizeof(name), "idt,fod-0x%04x", txid);
		fod = of_get_property(np, name, &len_fod);
	}
	if (!fod)
		fod = of_get_property(np, idt->opmode_midpower ?
				      "idt,fod-epp" : "idt,fod-bpp", &len_fod);
	if (!fod || len_fod != len_addr) {
		dev_warn(idt->dev, "no FOD table for tx 0x%02x\n", txid);
		return;
	}

	for (i = 0; i < len_fod; i++)
		idt_write(idt, addr[i], fod[i]);
	dev_info(idt->dev, "FOD set (%s, tx 0x%02x)\n",
		 idt->opmode_midpower ? "EPP" : "BPP", txid);
}

/* Caller holds idt->lock */
static void idt_set_overheat(struct idtp9222 *idt)
{
	if (idt->temperature < idt->overheat_dc) {
		idt->status_overheat = false;
		return;
	}
	if (!idt->status_onpad || idt->status_overheat)
		return;

	if (idt_write(idt, REG_ADDR_EPT, EPT_BY_OVERTEMP) &&
	    idt_write(idt, REG_ADDR_COMMAND, SEND_EPT)) {
		dev_warn(idt->dev, "EPT: overheat %d\n", idt->temperature);
		idt->status_overheat = true;
		schedule_delayed_work(&idt->timer_overheat,
				      msecs_to_jiffies(OVERHEAT_TIMER_MS));
	}
}

/* Caller holds idt->lock */
static void idt_set_full(struct idtp9222 *idt, bool full)
{
	if (!idt->status_onpad || idt->status_full == full)
		return;

	if (full) {
		switch (idt->opmode_type) {
		case WPC:
			/* CS100 is the end-of-charge signal for WPC pads */
			idt_write(idt, REG_ADDR_CHGSTAT, 100);
			idt_write(idt, REG_ADDR_COMMAND, SEND_CHGSTAT);
			break;
		case PMA:
			idt_write(idt, REG_ADDR_EPT, EPT_BY_EOC);
			idt_write(idt, REG_ADDR_COMMAND, SEND_EPT);
			break;
		default:
			break;
		}
	}
	idt->status_full = full;
}

/* Caller holds idt->lock */
static void idt_set_capacity(struct idtp9222 *idt, int capacity)
{
	if (idt->capacity == capacity)
		return;
	idt->capacity = capacity;

	if (capacity < 100) {
		if (idt->status_onpad && idt->opmode_type == WPC) {
			idt_write(idt, REG_ADDR_CHGSTAT, capacity);
			idt_write(idt, REG_ADDR_COMMAND, SEND_CHGSTAT);
		}
		vote(idt->wlc_voltage, WLC_CS100_VOTE, false, 0);
	} else {
		vote(idt->wlc_voltage, WLC_CS100_VOTE, true,
		     IDTP9222_VOLTAGE_MV_BPP);
	}
}

/* Caller holds idt->lock */
static void idt_set_onpad(struct idtp9222 *idt, bool onpad)
{
	if (onpad) {
		u8 fw = 0, mode = 0, vout = 0;

		idt_read(idt, REG_ADDR_FIRMWARE, &fw);
		idt_read(idt, REG_ADDR_OPMODE, &mode);
		if (mode & OPMODE_WPC)
			idt->opmode_type = WPC;
		else if (mode & OPMODE_PMA)
			idt->opmode_type = PMA;
		else
			idt->opmode_type = UNKNOWN;
		idt->opmode_midpower = !!(mode & OPMODE_MIDPOWER);
		idt_read(idt, REG_ADDR_VOUT, &vout);
		if (idt->opmode_midpower && vout != VOUT_V9P0)
			idt->opmode_midpower = false;

		idt_set_fod(idt);
		idt_set_current(idt);
		idt->status_overheat = false;
		schedule_delayed_work(&idt->polling_temp, 0);
		dev_info(idt->dev, "on pad: fw 0x%02x %s %s\n", fw,
			 idt->opmode_type == WPC ? "WPC" :
			 idt->opmode_type == PMA ? "PMA" : "UNKNOWN",
			 idt->opmode_midpower ? "9W" : "5W");
	} else {
		idt->opmode_type = UNKNOWN;
		idt->opmode_midpower = false;
		idt->status_full = false;
		cancel_delayed_work(&idt->polling_temp);
	}

	if (idt->status_onpad != onpad) {
		idt->status_onpad = onpad;
		power_supply_changed(idt->psy);
	}
}

/* Caller holds idt->lock */
static void idt_set_dcin(struct idtp9222 *idt, bool dcin)
{
	if (idt->status_dcin == dcin)
		return;
	idt->status_dcin = dcin;

	if (dcin) {
		idt_set_overheat(idt);
		rerun_election(idt->wlc_voltage);
	} else if (!idt->status_overheat) {
		/* DCIN can blink while the link is set up: confirm offline */
		schedule_delayed_work(&idt->timer_setoff,
				      msecs_to_jiffies(OFFLINE_TIMER_MS));
	}
}

static void idt_external_changed(struct power_supply *psy)
{
	struct idtp9222 *idt = power_supply_get_drvdata(psy);
	int val;

	if (!idt->wlc_disable)
		return;

	/* USB has priority: keep the receiver off while USB is present */
	if (!idt_psy_int("usb", POWER_SUPPLY_PROP_PRESENT, &val))
		vote(idt->wlc_disable, DISABLE_BY_USB, !!val, 0);

	mutex_lock(&idt->lock);
	if (!idt_psy_int("dc", POWER_SUPPLY_PROP_ONLINE, &val)) {
		if (val && !idt->dc_online)
			idt_set_onpad(idt, true);
		idt->dc_online = !!val;
	}
	if (!idt_psy_int("dc", POWER_SUPPLY_PROP_PRESENT, &val))
		idt_set_dcin(idt, !!val);
	if (!idt_psy_int("battery", POWER_SUPPLY_PROP_CAPACITY, &val))
		idt_set_capacity(idt, val);
	if (!idt_psy_int("battery", POWER_SUPPLY_PROP_STATUS, &val))
		idt_set_full(idt, val == POWER_SUPPLY_STATUS_FULL);
	mutex_unlock(&idt->lock);
}

static void idt_timer_recovery(struct work_struct *work)
{
	struct idtp9222 *idt = container_of(work, struct idtp9222,
					    timer_recovery.work);

	vote(idt->wlc_disable, DISABLE_IN_RECOVERY, false, 0);
}

static void idt_timer_setoff(struct work_struct *work)
{
	struct idtp9222 *idt = container_of(work, struct idtp9222,
					    timer_setoff.work);
	int present;

	if (!idt->status_onpad ||
	    idt_psy_int("dc", POWER_SUPPLY_PROP_PRESENT, &present) || present)
		return;

	/* Still on pad without DCIN: power-cycle the receiver */
	vote(idt->wlc_disable, DISABLE_IN_RECOVERY, true, 0);
	schedule_delayed_work(&idt->timer_recovery,
			      msecs_to_jiffies(RECOVERY_TIMER_MS));
}

static void idt_timer_overheat(struct work_struct *work)
{
	struct idtp9222 *idt = container_of(work, struct idtp9222,
					    timer_overheat.work);
	int present;

	if (idt_psy_int("dc", POWER_SUPPLY_PROP_PRESENT, &present) || !present)
		return;

	/* The pad ignored the EPT: send it again */
	mutex_lock(&idt->lock);
	idt->status_overheat = false;
	idt_set_overheat(idt);
	mutex_unlock(&idt->lock);
}

static void idt_polling_temp(struct work_struct *work)
{
	struct idtp9222 *idt = container_of(work, struct idtp9222,
					    polling_temp.work);
	int temp;

	if (!idt_psy_int("battery", POWER_SUPPLY_PROP_TEMP, &temp)) {
		mutex_lock(&idt->lock);
		if (idt->temperature != temp) {
			idt->temperature = temp;
			if (idt->status_onpad)
				idt_set_overheat(idt);
		}
		mutex_unlock(&idt->lock);
	}
	schedule_delayed_work(&idt->polling_temp,
			      msecs_to_jiffies(POLLING_TEMP_MS));
}

static int idt_disable_cb(struct votable *votable, void *data, int disabled,
			  const char *client)
{
	struct idtp9222 *idt = data;
	u8 txid = 0;

	/* LG: this TX keeps powering a disabled receiver unless told to stop */
	if (disabled && idt->status_onpad &&
	    idt_read(idt, REG_ADDR_TXID, &txid) && txid == 0x63) {
		idt_write(idt, REG_ADDR_EPT, EPT_BY_NORESPONSE);
		idt_write(idt, REG_ADDR_COMMAND, SEND_EPT);
	}

	gpio_set_value_cansleep(idt->gpio_disabled, !!disabled);
	if (disabled) {
		mutex_lock(&idt->lock);
		idt_set_onpad(idt, false);
		mutex_unlock(&idt->lock);
	}
	msleep(20);
	dev_dbg(idt->dev, "disabled=%d by %s\n", disabled, client);
	return 0;
}

static int idt_voltage_cb(struct votable *votable, void *data, int mv,
			  const char *client)
{
	struct idtp9222 *idt = data;

	if (mv < 0 || !idt->status_onpad || !idt->opmode_midpower)
		return 0;

	idt_write(idt, REG_ADDR_VOUT,
		  mv < IDTP9222_VOLTAGE_MV_EPP ? VOUT_V5P5 : VOUT_V9P0);
	dev_info(idt->dev, "VOUT -> %s by %s\n",
		 mv < IDTP9222_VOLTAGE_MV_EPP ? "5.5V" : "9V", client);
	return 0;
}

static irqreturn_t idt_isr_idtfault(int irq, void *data)
{
	struct idtp9222 *idt = data;
	u8 val = 0;

	/* OTP/OCP/OVP inside the receiver: it shuts itself down */
	if (idt->status_onpad)
		idt_read(idt, REG_ADDR_INT, &val);
	dev_warn(idt->dev, "receiver fault, INT 0x%02x\n", val);
	return IRQ_HANDLED;
}

static irqreturn_t idt_isr_detached(int irq, void *data)
{
	struct idtp9222 *idt = data;

	if (gpio_get_value_cansleep(idt->gpio_detached)) {
		mutex_lock(&idt->lock);
		idt_set_onpad(idt, false);
		mutex_unlock(&idt->lock);
	}
	return IRQ_HANDLED;
}

static enum power_supply_property idt_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
};

static int idt_get_prop(struct power_supply *psy,
			enum power_supply_property prop,
			union power_supply_propval *val)
{
	struct idtp9222 *idt = power_supply_get_drvdata(psy);
	bool epp = idt->opmode_midpower;
	int ua = epp ? idt->eppcurr_ua : idt->bppcurr_ua;
	int mv = epp ? IDTP9222_VOLTAGE_MV_EPP : IDTP9222_VOLTAGE_MV_BPP;
	u8 vout;

	switch (prop) {
	case POWER_SUPPLY_PROP_ONLINE:
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = idt->status_onpad;
		break;
	case POWER_SUPPLY_PROP_POWER_NOW:	/* uW */
		val->intval = idt->status_onpad ? mv * (ua / 1000) : 0;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = idt->status_onpad ? ua : 0;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = idt->status_onpad ? mv * 1000 : 0;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = 0;
		if (idt->status_onpad && idt_read(idt, REG_ADDR_VOUT, &vout))
			val->intval = (vout == VOUT_V9P0 ?
				       IDTP9222_VOLTAGE_MV_EPP :
				       IDTP9222_VOLTAGE_MV_BPP) * 1000;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int idt_set_prop(struct power_supply *psy,
			enum power_supply_property prop,
			const union power_supply_propval *val)
{
	struct idtp9222 *idt = power_supply_get_drvdata(psy);

	if (prop != POWER_SUPPLY_PROP_VOLTAGE_MAX)
		return -EINVAL;
	/* mV from thermal-engine (thermald_vdc); <= 0 releases */
	return vote(idt->wlc_voltage, WLC_THERMAL_VOTER, val->intval > 0,
		    val->intval);
}

static int idt_prop_writeable(struct power_supply *psy,
			      enum power_supply_property prop)
{
	return prop == POWER_SUPPLY_PROP_VOLTAGE_MAX;
}

static char *idt_supplied_from[] = { "battery", "dc", "usb" };

static const struct power_supply_desc idt_psy_desc = {
	.name = IDTP9222_NAME_PSY,
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = idt_props,
	.num_properties = ARRAY_SIZE(idt_props),
	.get_property = idt_get_prop,
	.set_property = idt_set_prop,
	.property_is_writeable = idt_prop_writeable,
	.external_power_changed = idt_external_changed,
};

static int idt_parse_dt(struct idtp9222 *idt)
{
	struct device_node *np = idt->dev->of_node;
	u32 v;

	idt->gpio_idtfault = of_get_named_gpio(np, "idt,gpio-idtfault", 0);
	idt->gpio_detached = of_get_named_gpio(np, "idt,gpio-detached", 0);
	idt->gpio_disabled = of_get_named_gpio(np, "idt,gpio-disabled", 0);
	if (idt->gpio_idtfault < 0 || idt->gpio_detached < 0 ||
	    idt->gpio_disabled < 0)
		return -EPROBE_DEFER;

	idt->bppcurr_ua = of_property_read_u32(np, "idt,configure-bppcurr", &v) ?
			  900000 : v;
	idt->eppcurr_ua = of_property_read_u32(np, "idt,configure-eppcurr", &v) ?
			  900000 : v;
	if (of_property_read_u32(np, "idt,configure-overheat", &v))
		return -EINVAL;
	idt->overheat_dc = v;
	return 0;
}

static void idt_cancel_works(void *data)
{
	struct idtp9222 *idt = data;

	cancel_delayed_work_sync(&idt->timer_recovery);
	cancel_delayed_work_sync(&idt->timer_setoff);
	cancel_delayed_work_sync(&idt->timer_overheat);
	cancel_delayed_work_sync(&idt->polling_temp);
}

static void idt_destroy_votables(void *data)
{
	struct idtp9222 *idt = data;

	destroy_votable(idt->wlc_voltage);
	destroy_votable(idt->wlc_disable);
}

static int idtp9222_probe(struct i2c_client *client,
			  const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct power_supply_config cfg = {};
	struct pinctrl *pinctrl;
	struct idtp9222 *idt;
	int rc;

	idt = devm_kzalloc(dev, sizeof(*idt), GFP_KERNEL);
	if (!idt)
		return -ENOMEM;
	idt->client = client;
	idt->dev = dev;
	idt->capacity = -1;
	mutex_init(&idt->lock);
	i2c_set_clientdata(client, idt);
	INIT_DELAYED_WORK(&idt->timer_recovery, idt_timer_recovery);
	INIT_DELAYED_WORK(&idt->timer_setoff, idt_timer_setoff);
	INIT_DELAYED_WORK(&idt->timer_overheat, idt_timer_overheat);
	INIT_DELAYED_WORK(&idt->polling_temp, idt_polling_temp);
	rc = devm_add_action(dev, idt_cancel_works, idt);
	if (rc)
		return rc;

	rc = idt_parse_dt(idt);
	if (rc)
		return rc;

	pinctrl = devm_pinctrl_get_select(dev, "wlc_pinctrl");
	if (IS_ERR(pinctrl))
		return PTR_ERR(pinctrl);

	rc = devm_gpio_request_one(dev, idt->gpio_idtfault, GPIOF_IN,
				   "wlc_idtfault");
	rc = rc ?: devm_gpio_request_one(dev, idt->gpio_detached, GPIOF_IN,
					 "wlc_detached");
	/* Low = receiver enabled, the state the bootloader leaves it in */
	rc = rc ?: devm_gpio_request_one(dev, idt->gpio_disabled,
					 GPIOF_OUT_INIT_LOW, "wlc_disabled");
	if (rc)
		return rc;

	/* The supply callback runs on registration: votables first */
	idt->wlc_disable = create_votable("WLC_DISABLE", VOTE_SET_ANY,
					  idt_disable_cb, idt);
	if (IS_ERR(idt->wlc_disable))
		return PTR_ERR(idt->wlc_disable);
	idt->wlc_voltage = create_votable("WLC_VOLTAGE", VOTE_MIN,
					  idt_voltage_cb, idt);
	if (IS_ERR(idt->wlc_voltage)) {
		destroy_votable(idt->wlc_disable);
		return PTR_ERR(idt->wlc_voltage);
	}
	rc = devm_add_action_or_reset(dev, idt_destroy_votables, idt);
	if (rc)
		return rc;

	cfg.drv_data = idt;
	cfg.of_node = dev->of_node;
	cfg.supplied_to = NULL;
	idt->psy = devm_power_supply_register(dev, &idt_psy_desc, &cfg);
	if (IS_ERR(idt->psy))
		return PTR_ERR(idt->psy);
	idt->psy->supplied_from = idt_supplied_from;
	idt->psy->num_supplies = ARRAY_SIZE(idt_supplied_from);

	rc = devm_request_threaded_irq(dev, gpio_to_irq(idt->gpio_idtfault),
				       NULL, idt_isr_idtfault,
				       IRQF_ONESHOT | IRQF_TRIGGER_FALLING,
				       "wlc_idtfault", idt);
	rc = rc ?: devm_request_threaded_irq(dev,
				       gpio_to_irq(idt->gpio_detached), NULL,
				       idt_isr_detached,
				       IRQF_ONESHOT | IRQF_TRIGGER_RISING |
				       IRQF_TRIGGER_FALLING,
				       "wlc_detached", idt);
	if (rc)
		return rc;
	enable_irq_wake(gpio_to_irq(idt->gpio_idtfault));
	enable_irq_wake(gpio_to_irq(idt->gpio_detached));

	/* Pick up a pad / USB that is already there */
	idt_external_changed(idt->psy);
	dev_info(dev, "IDT P9222 ready (BPP %d uA, EPP %d uA)\n",
		 idt->bppcurr_ua, idt->eppcurr_ua);
	return 0;
}

static const struct of_device_id idtp9222_match[] = {
	{ .compatible = IDTP9222_NAME_COMPATIBLE },
	{ },
};
MODULE_DEVICE_TABLE(of, idtp9222_match);

static const struct i2c_device_id idtp9222_id[] = {
	{ IDTP9222_NAME_DRIVER, 0 },
	{ },
};
MODULE_DEVICE_TABLE(i2c, idtp9222_id);

static struct i2c_driver idtp9222_driver = {
	.driver = {
		.name = IDTP9222_NAME_DRIVER,
		.of_match_table = idtp9222_match,
	},
	.id_table = idtp9222_id,
	.probe = idtp9222_probe,
};
module_i2c_driver(idtp9222_driver);

MODULE_DESCRIPTION("IDT P9222 wireless charging receiver (LG judyln)");
MODULE_LICENSE("GPL v2");
