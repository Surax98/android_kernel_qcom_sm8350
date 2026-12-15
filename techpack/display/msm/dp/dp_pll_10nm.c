// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2020, The Linux Foundation. All rights reserved.
 */

/*
 * SDM845 (10nm QMP USB3/DP combo PHY) DP PLL for the 5.4 dp_pll framework.
 *
 * Register map, rate table and enable sequence are from msm-4.9
 * drivers/clk/qcom/mdss/mdss-dp-pll-10nm{,-util}.c (LG judyln 4.9 tree);
 * the clk/regmap plumbing follows dp_pll_5nm.c. Clock names are the 4.9
 * ones because dispcc-sdm845 parents on "dp_link_clk_divsel_ten" and
 * "dp_vco_divided_clk_src_mux".
 */

#include <dt-bindings/clock/mdss-10nm-pll-clk.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/regmap.h>
#include "clk-regmap-mux.h"
#include "dp_hpd.h"
#include "dp_debug.h"
#include "dp_pll.h"

#define DP_PHY_CFG				0x0010
#define DP_PHY_PD_CTL				0x0018
#define DP_PHY_MODE				0x001C
#define DP_PHY_AUX_CFG2				0x0028
#define DP_PHY_VCO_DIV				0x0064
#define DP_PHY_TX0_TX1_LANE_CTL			0x006C
#define DP_PHY_TX2_TX3_LANE_CTL			0x0088
#define DP_PHY_SPARE0				0x00AC
#define DP_PHY_STATUS				0x00C0

#define TXn_CLKBUF_ENABLE			0x0008
#define TXn_TX_EMP_POST1_LVL			0x000C
#define TXn_TX_DRV_LVL				0x001C
#define TXn_RESET_TSYNC_EN			0x0024
#define TXn_PRE_STALL_LDO_BOOST_EN		0x0028
#define TXn_TX_BAND				0x002C
#define TXn_INTERFACE_SELECT			0x0034
#define TXn_RES_CODE_LANE_OFFSET_TX		0x0044
#define TXn_RES_CODE_LANE_OFFSET_RX		0x0048
#define TXn_TRANSCEIVER_BIAS_EN			0x005C
#define TXn_HIGHZ_DRVR_EN			0x0060
#define TXn_TX_POL_INV				0x0064
#define TXn_PARRATE_REC_DETECT_IDLE_EN		0x0068
#define TXn_TRAN_DRVR_EMP_EN			0x00C0
#define TXn_TX_INTERFACE_MODE			0x00C4
#define TXn_VMODE_CTRL1				0x00F0

#define QSERDES_COM_BG_TIMER			0x000C
#define QSERDES_COM_BIAS_EN_CLKBUFLR_EN		0x0034
#define QSERDES_COM_CLK_ENABLE1			0x0038
#define QSERDES_COM_SYS_CLK_CTRL		0x003C
#define QSERDES_COM_SYSCLK_BUF_ENABLE		0x0040
#define QSERDES_COM_PLL_IVCO			0x0048
#define QSERDES_COM_CP_CTRL_MODE0		0x0060
#define QSERDES_COM_PLL_RCTRL_MODE0		0x0068
#define QSERDES_COM_PLL_CCTRL_MODE0		0x0070
#define QSERDES_COM_SYSCLK_EN_SEL		0x0080
#define QSERDES_COM_RESETSM_CNTRL		0x0088
#define QSERDES_COM_LOCK_CMP_EN			0x0090
#define QSERDES_COM_LOCK_CMP1_MODE0		0x0098
#define QSERDES_COM_LOCK_CMP2_MODE0		0x009C
#define QSERDES_COM_LOCK_CMP3_MODE0		0x00A0
#define QSERDES_COM_DEC_START_MODE0		0x00B0
#define QSERDES_COM_DIV_FRAC_START1_MODE0	0x00B8
#define QSERDES_COM_DIV_FRAC_START2_MODE0	0x00BC
#define QSERDES_COM_DIV_FRAC_START3_MODE0	0x00C0
#define QSERDES_COM_INTEGLOOP_GAIN0_MODE0	0x00D8
#define QSERDES_COM_INTEGLOOP_GAIN1_MODE0	0x00DC
#define QSERDES_COM_VCO_TUNE_CTRL		0x00EC
#define QSERDES_COM_VCO_TUNE_MAP		0x00F0
#define QSERDES_COM_CLK_SEL			0x0138
#define QSERDES_COM_HSCLK_SEL			0x013C
#define QSERDES_COM_CORECLK_DIV_MODE0		0x0148
#define QSERDES_COM_CORE_CLK_EN			0x0154
#define QSERDES_COM_C_READY_STATUS		0x0158
#define QSERDES_COM_CMN_CONFIG			0x015C
#define QSERDES_COM_SVS_MODE_CLK_SEL		0x0164

/*
 * The QMP combo PHY is only clocked (ahb2phy, ref) while DP is powered;
 * 4.9 wrapped every access in mdss_pll_resource_enable(). Clock
 * registration calls recalc_rate/get_parent right away, so keep those
 * off the hardware until a DP session has prepared the PLL.
 */
static bool dp_10nm_phy_active;

#define DP_PHY_PLL_POLL_SLEEP_US		500
#define DP_PHY_PLL_POLL_TIMEOUT_US		10000

static int dp_vco_pll_init_db_10nm(struct dp_pll_db *pdb, unsigned long rate)
{
	struct dp_pll *pll = pdb->pll;
	u32 spare_value = dp_pll_read(dp_phy, DP_PHY_SPARE0);

	pdb->lane_cnt = spare_value & 0x0F;
	pdb->orientation = (spare_value & 0xF0) >> 4;

	DP_DEBUG("spare_value=0x%x, ln_cnt=0x%x, orientation=0x%x\n",
			spare_value, pdb->lane_cnt, pdb->orientation);

	/* common to all rates on 10nm; lock_cmp3 and vco_tune_map are 0 */
	pdb->div_frac_start1_mode0 = 0x00;
	pdb->integloop_gain0_mode0 = 0x3f;
	pdb->integloop_gain1_mode0 = 0x00;

	switch (rate) {
	case DP_VCO_HSCLK_RATE_1620MHZDIV1000:
		pdb->hsclk_sel = 0x0c;
		pdb->dec_start_mode0 = 0x69;
		pdb->div_frac_start2_mode0 = 0x80;
		pdb->div_frac_start3_mode0 = 0x07;
		pdb->lock_cmp1_mode0 = 0x6f;
		pdb->lock_cmp2_mode0 = 0x08;
		pdb->phy_vco_div = 0x1;
		pdb->lock_cmp_en = 0x00;
		break;
	case DP_VCO_HSCLK_RATE_2700MHZDIV1000:
		pdb->hsclk_sel = 0x04;
		pdb->dec_start_mode0 = 0x69;
		pdb->div_frac_start2_mode0 = 0x80;
		pdb->div_frac_start3_mode0 = 0x07;
		pdb->lock_cmp1_mode0 = 0x0f;
		pdb->lock_cmp2_mode0 = 0x0e;
		pdb->phy_vco_div = 0x1;
		pdb->lock_cmp_en = 0x00;
		break;
	case DP_VCO_HSCLK_RATE_5400MHZDIV1000:
		pdb->hsclk_sel = 0x00;
		pdb->dec_start_mode0 = 0x8c;
		pdb->div_frac_start2_mode0 = 0x00;
		pdb->div_frac_start3_mode0 = 0x0a;
		pdb->lock_cmp1_mode0 = 0x1f;
		pdb->lock_cmp2_mode0 = 0x1c;
		pdb->phy_vco_div = 0x2;
		pdb->lock_cmp_en = 0x00;
		break;
	case DP_VCO_HSCLK_RATE_8100MHZDIV1000:
		pdb->hsclk_sel = 0x03;
		pdb->dec_start_mode0 = 0x69;
		pdb->div_frac_start2_mode0 = 0x80;
		pdb->div_frac_start3_mode0 = 0x07;
		pdb->lock_cmp1_mode0 = 0x2f;
		pdb->lock_cmp2_mode0 = 0x2a;
		pdb->phy_vco_div = 0x0;
		pdb->lock_cmp_en = 0x08;
		break;
	default:
		DP_ERR("unsupported rate %ld\n", rate);
		return -EINVAL;
	}
	return 0;
}

static void dp_pll_config_tx_10nm(struct dp_pll *pll)
{
	struct dp_io_data *lanes[] = { pll->io.dp_ln_tx0, pll->io.dp_ln_tx1 };
	int i;

	dp_pll_write(dp_phy, DP_PHY_TX0_TX1_LANE_CTL, 0x05);
	dp_pll_write(dp_phy, DP_PHY_TX2_TX3_LANE_CTL, 0x05);

	for (i = 0; i < ARRAY_SIZE(lanes); i++) {
		void __iomem *b = lanes[i]->io.base;

		writel_relaxed(0x1a, b + TXn_TRANSCEIVER_BIAS_EN);
		writel_relaxed(0x40, b + TXn_VMODE_CTRL1);
		writel_relaxed(0x30, b + TXn_PRE_STALL_LDO_BOOST_EN);
		writel_relaxed(0x3d, b + TXn_INTERFACE_SELECT);
		writel_relaxed(0x0f, b + TXn_CLKBUF_ENABLE);
		writel_relaxed(0x03, b + TXn_RESET_TSYNC_EN);
		writel_relaxed(0x03, b + TXn_TRAN_DRVR_EMP_EN);
		writel_relaxed(0x00, b + TXn_PARRATE_REC_DETECT_IDLE_EN);
		writel_relaxed(0x00, b + TXn_TX_INTERFACE_MODE);
		writel_relaxed(0x04, b + TXn_TX_BAND);
	}
}

static int dp_config_vco_rate_10nm(struct dp_pll_vco_clk *vco,
		unsigned long rate)
{
	struct dp_pll *pll = vco->priv;
	struct dp_pll_db *pdb = (struct dp_pll_db *)pll->priv;
	int rc;

	rc = dp_vco_pll_init_db_10nm(pdb, rate);
	if (rc)
		return rc;

	if (pdb->lane_cnt != 4) {
		if (pdb->orientation == ORIENTATION_CC2)
			dp_pll_write(dp_phy, DP_PHY_PD_CTL, 0x6d);
		else
			dp_pll_write(dp_phy, DP_PHY_PD_CTL, 0x75);
	} else {
		dp_pll_write(dp_phy, DP_PHY_PD_CTL, 0x7d);
	}
	wmb(); /* Make sure the PHY register writes are done */

	dp_pll_write(dp_pll, QSERDES_COM_SVS_MODE_CLK_SEL, 0x01);
	dp_pll_write(dp_pll, QSERDES_COM_SYSCLK_EN_SEL, 0x37);
	dp_pll_write(dp_pll, QSERDES_COM_SYS_CLK_CTRL, 0x02);
	dp_pll_write(dp_pll, QSERDES_COM_CLK_ENABLE1, 0x0e);
	dp_pll_write(dp_pll, QSERDES_COM_SYSCLK_BUF_ENABLE, 0x06);
	dp_pll_write(dp_pll, QSERDES_COM_CLK_SEL, 0x30);
	dp_pll_write(dp_pll, QSERDES_COM_CMN_CONFIG, 0x02);

	/* Different for each clock rate */
	dp_pll_write(dp_pll, QSERDES_COM_HSCLK_SEL, pdb->hsclk_sel);
	dp_pll_write(dp_pll, QSERDES_COM_DEC_START_MODE0, pdb->dec_start_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_DIV_FRAC_START1_MODE0,
			pdb->div_frac_start1_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_DIV_FRAC_START2_MODE0,
			pdb->div_frac_start2_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_DIV_FRAC_START3_MODE0,
			pdb->div_frac_start3_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_INTEGLOOP_GAIN0_MODE0,
			pdb->integloop_gain0_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_INTEGLOOP_GAIN1_MODE0,
			pdb->integloop_gain1_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_VCO_TUNE_MAP, 0x00);
	dp_pll_write(dp_pll, QSERDES_COM_LOCK_CMP1_MODE0, pdb->lock_cmp1_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_LOCK_CMP2_MODE0, pdb->lock_cmp2_mode0);
	dp_pll_write(dp_pll, QSERDES_COM_LOCK_CMP3_MODE0, 0x00);
	wmb(); /* Make sure the PLL register writes are done */

	dp_pll_write(dp_pll, QSERDES_COM_BG_TIMER, 0x0a);
	dp_pll_write(dp_pll, QSERDES_COM_CORECLK_DIV_MODE0, 0x0a);
	dp_pll_write(dp_pll, QSERDES_COM_VCO_TUNE_CTRL, 0x00);
	dp_pll_write(dp_pll, QSERDES_COM_BIAS_EN_CLKBUFLR_EN, 0x3f);
	dp_pll_write(dp_pll, QSERDES_COM_CORE_CLK_EN, 0x1f);
	dp_pll_write(dp_pll, QSERDES_COM_PLL_IVCO, 0x07);
	dp_pll_write(dp_pll, QSERDES_COM_LOCK_CMP_EN, pdb->lock_cmp_en);
	dp_pll_write(dp_pll, QSERDES_COM_PLL_CCTRL_MODE0, 0x36);
	dp_pll_write(dp_pll, QSERDES_COM_PLL_RCTRL_MODE0, 0x16);
	dp_pll_write(dp_pll, QSERDES_COM_CP_CTRL_MODE0, 0x06);
	wmb(); /* Make sure the PLL register writes are done */

	if (pdb->orientation == ORIENTATION_CC2)
		dp_pll_write(dp_phy, DP_PHY_MODE, 0x4c);
	else
		dp_pll_write(dp_phy, DP_PHY_MODE, 0x5c);
	wmb(); /* Make sure the PHY register writes are done */

	dp_pll_config_tx_10nm(pll);
	wmb(); /* Make sure the PHY register writes are done */

	/* dependent on the vco frequency */
	dp_pll_write(dp_phy, DP_PHY_VCO_DIV, pdb->phy_vco_div);

	return 0;
}

static bool dp_10nm_poll(void __iomem *addr, u32 bit, const char *what)
{
	u32 status;

	if (readl_poll_timeout_atomic(addr, status, (status & bit) > 0,
			DP_PHY_PLL_POLL_SLEEP_US, DP_PHY_PLL_POLL_TIMEOUT_US)) {
		DP_ERR("%s is not high, status=%x\n", what, status);
		return false;
	}
	return true;
}

static int dp_pll_enable_10nm(struct clk_hw *hw)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	struct dp_pll *pll = vco->priv;
	struct dp_pll_db *pdb = (struct dp_pll_db *)pll->priv;
	void __iomem *tx0 = pll->io.dp_ln_tx0->io.base;
	void __iomem *tx1 = pll->io.dp_ln_tx1->io.base;
	u32 bias_en, drvr_en;

	pll->aux->state &= ~DP_STATE_PLL_LOCKED;

	dp_pll_write(dp_phy, DP_PHY_AUX_CFG2, 0x04);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x01);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x05);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x01);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x09);
	wmb(); /* Make sure the PHY register writes are done */

	dp_pll_write(dp_pll, QSERDES_COM_RESETSM_CNTRL, 0x20);
	wmb(); /* Make sure the PLL register writes are done */

	if (!dp_10nm_poll(dp_pll_get_base(dp_pll) + QSERDES_COM_C_READY_STATUS,
			BIT(0), "C_READY"))
		return -EINVAL;

	dp_pll_write(dp_phy, DP_PHY_CFG, 0x19);
	wmb(); /* Make sure the PHY register writes are done */

	if (!dp_10nm_poll(dp_pll_get_base(dp_phy) + DP_PHY_STATUS, BIT(1),
			"PHY_READY"))
		return -EINVAL;

	if (pdb->lane_cnt == 1) {
		bias_en = 0x3e;
		drvr_en = 0x13;
	} else {
		bias_en = 0x3f;
		drvr_en = 0x10;
	}

	if (pdb->lane_cnt != 4) {
		void __iomem *b = (pdb->orientation == ORIENTATION_CC1) ?
					tx1 : tx0;

		writel_relaxed(drvr_en, b + TXn_HIGHZ_DRVR_EN);
		writel_relaxed(bias_en, b + TXn_TRANSCEIVER_BIAS_EN);
	} else {
		writel_relaxed(drvr_en, tx0 + TXn_HIGHZ_DRVR_EN);
		writel_relaxed(bias_en, tx0 + TXn_TRANSCEIVER_BIAS_EN);
		writel_relaxed(drvr_en, tx1 + TXn_HIGHZ_DRVR_EN);
		writel_relaxed(bias_en, tx1 + TXn_TRANSCEIVER_BIAS_EN);
	}

	writel_relaxed(0x0a, tx0 + TXn_TX_POL_INV);
	writel_relaxed(0x0a, tx1 + TXn_TX_POL_INV);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x18);
	udelay(2000);
	dp_pll_write(dp_phy, DP_PHY_CFG, 0x19);
	wmb(); /* Make sure the register writes are done */

	if (!dp_10nm_poll(dp_pll_get_base(dp_phy) + DP_PHY_STATUS, BIT(1),
			"PHY_READY"))
		return -EINVAL;

	writel_relaxed(0x38, tx0 + TXn_TX_DRV_LVL);
	writel_relaxed(0x38, tx1 + TXn_TX_DRV_LVL);
	writel_relaxed(0x20, tx0 + TXn_TX_EMP_POST1_LVL);
	writel_relaxed(0x20, tx1 + TXn_TX_EMP_POST1_LVL);
	writel_relaxed(0x06, tx0 + TXn_RES_CODE_LANE_OFFSET_TX);
	writel_relaxed(0x06, tx1 + TXn_RES_CODE_LANE_OFFSET_TX);
	writel_relaxed(0x07, tx0 + TXn_RES_CODE_LANE_OFFSET_RX);
	writel_relaxed(0x07, tx1 + TXn_RES_CODE_LANE_OFFSET_RX);
	wmb(); /* Make sure the PHY register writes are done */

	pll->aux->state |= DP_STATE_PLL_LOCKED;
	DP_DEBUG("PLL is locked\n");
	return 0;
}

static int dp_pll_disable_10nm(struct clk_hw *hw)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	struct dp_pll *pll = vco->priv;

	/* Assert DP PHY power down */
	dp_pll_write(dp_phy, DP_PHY_PD_CTL, 0x2);
	wmb(); /* Make sure the PHY power down is done */
	return 0;
}

static struct clk_ops mux_clk_ops;
static struct regmap_config dp_pll_10nm_cfg = {
	.reg_bits	= 32,
	.reg_stride	= 4,
	.val_bits	= 32,
	.max_register = 0x910,
};

static int dp_mux_set_parent_10nm(void *context, unsigned int reg,
		unsigned int val)
{
	struct dp_pll *pll = context;
	u32 auxclk_div;

	if (!context) {
		DP_ERR("invalid input parameters\n");
		return -EINVAL;
	}

	auxclk_div = dp_pll_read(dp_phy, DP_PHY_VCO_DIV);
	auxclk_div &= ~0x03;
	if (val == 0)
		auxclk_div |= 1;
	else if (val == 1)
		auxclk_div |= 2;
	/* val == 2: divider field 0 */

	dp_pll_write(dp_phy, DP_PHY_VCO_DIV, auxclk_div);
	wmb(); /* Make sure the PHY registers writes are done */
	DP_DEBUG("mux=%d auxclk_div=%x\n", val, auxclk_div);
	return 0;
}

static int dp_mux_get_parent_10nm(void *context, unsigned int reg,
		unsigned int *val)
{
	struct dp_pll *pll = context;
	u32 auxclk_div;

	if (!context || !val) {
		DP_ERR("invalid input parameters\n");
		return -EINVAL;
	}

	if (!dp_10nm_phy_active || is_gdsc_disabled(pll)) {
		*val = 0;
		return 0;
	}

	auxclk_div = dp_pll_read(dp_phy, DP_PHY_VCO_DIV) & 0x03;
	if (auxclk_div == 1) /* Default divider */
		*val = 0;
	else if (auxclk_div == 2)
		*val = 1;
	else if (auxclk_div == 0)
		*val = 2;

	DP_DEBUG("auxclk_div=%d, val=%d\n", auxclk_div, *val);
	return 0;
}

static struct regmap_bus dp_pixel_mux_regmap_ops = {
	.reg_write = dp_mux_set_parent_10nm,
	.reg_read = dp_mux_get_parent_10nm,
};

static int dp_vco_set_rate_10nm(struct clk_hw *hw, unsigned long rate,
		unsigned long parent_rate)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);

	DP_DEBUG("DP lane CLK rate=%ld\n", rate);
	/* set_rate only runs from the DP link setup, with the PHY powered */
	dp_10nm_phy_active = true;
	if (dp_config_vco_rate_10nm(vco, rate))
		DP_ERR("Failed to set clk rate\n");

	vco->rate = rate;
	return 0;
}

static int dp_vco_prepare_10nm(struct clk_hw *hw)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	struct dp_pll *pll = vco->priv;
	int rc;

	DP_DEBUG("rate=%ld\n", vco->rate);
	dp_10nm_phy_active = true;

	if (pll->vco_cached_rate && pll->vco_cached_rate == vco->rate) {
		rc = dp_vco_set_rate_10nm(hw, pll->vco_cached_rate,
				pll->vco_cached_rate);
		if (rc) {
			DP_ERR("index=%d vco_set_rate failed. rc=%d\n",
				pll->index, rc);
			return rc;
		}
	}

	rc = dp_pll_enable_10nm(hw);
	if (rc)
		DP_ERR("ndx=%d failed to enable dp pll\n", pll->index);
	return rc;
}

static void dp_vco_unprepare_10nm(struct clk_hw *hw)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	struct dp_pll *pll = vco->priv;

	if (!pll) {
		DP_ERR("invalid input parameter\n");
		return;
	}

	pll->vco_cached_rate = vco->rate;
	dp_pll_disable_10nm(hw);
	dp_10nm_phy_active = false;
}

static unsigned long dp_vco_recalc_rate_10nm(struct clk_hw *hw,
		unsigned long parent_rate)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	struct dp_pll *pll = vco->priv;
	u32 div, hsclk_div, link_clk_div = 0;
	unsigned long vco_rate;

	if (!dp_10nm_phy_active || is_gdsc_disabled(pll))
		return vco->rate;

	div = dp_pll_read(dp_pll, QSERDES_COM_HSCLK_SEL) & 0x0f;
	if (div == 12)
		hsclk_div = 6; /* Default */
	else if (div == 4)
		hsclk_div = 4;
	else if (div == 0)
		hsclk_div = 2;
	else if (div == 3)
		hsclk_div = 1;
	else {
		DP_DEBUG("unknown divider. forcing to default\n");
		hsclk_div = 5;
	}

	div = (dp_pll_read(dp_phy, DP_PHY_AUX_CFG2) >> 2) & 0x3;
	if (div == 0)
		link_clk_div = 5;
	else if (div == 1)
		link_clk_div = 10;
	else if (div == 2)
		link_clk_div = 20;
	else
		DP_ERR("unsupported div. Phy_mode: %d\n", div);

	if (link_clk_div == 20)
		vco_rate = DP_VCO_HSCLK_RATE_2700MHZDIV1000;
	else if (hsclk_div == 6)
		vco_rate = DP_VCO_HSCLK_RATE_1620MHZDIV1000;
	else if (hsclk_div == 4)
		vco_rate = DP_VCO_HSCLK_RATE_2700MHZDIV1000;
	else if (hsclk_div == 2)
		vco_rate = DP_VCO_HSCLK_RATE_5400MHZDIV1000;
	else
		vco_rate = DP_VCO_HSCLK_RATE_8100MHZDIV1000;

	DP_DEBUG("returning vco rate = %lu\n", vco_rate);
	pll->vco_cached_rate = vco->rate = vco_rate;
	return vco_rate;
}

static long dp_vco_round_rate_10nm(struct clk_hw *hw, unsigned long rate,
		unsigned long *parent_rate)
{
	struct dp_pll_vco_clk *vco = to_dp_vco_hw(hw);
	unsigned long rrate;

	if (rate <= vco->min_rate)
		rrate = vco->min_rate;
	else if (rate <= DP_VCO_HSCLK_RATE_2700MHZDIV1000)
		rrate = DP_VCO_HSCLK_RATE_2700MHZDIV1000;
	else if (rate <= DP_VCO_HSCLK_RATE_5400MHZDIV1000)
		rrate = DP_VCO_HSCLK_RATE_5400MHZDIV1000;
	else
		rrate = vco->max_rate;

	if (parent_rate)
		*parent_rate = rrate;
	return rrate;
}

static const struct clk_ops dp_10nm_vco_clk_ops = {
	.recalc_rate = dp_vco_recalc_rate_10nm,
	.set_rate = dp_vco_set_rate_10nm,
	.round_rate = dp_vco_round_rate_10nm,
	.prepare = dp_vco_prepare_10nm,
	.unprepare = dp_vco_unprepare_10nm,
};

static struct dp_pll_vco_clk dp_vco_clk = {
	.min_rate = DP_VCO_HSCLK_RATE_1620MHZDIV1000,
	.max_rate = DP_VCO_HSCLK_RATE_8100MHZDIV1000,
	.hw.init = &(struct clk_init_data){
		.name = "dp_vco_clk",
		.parent_names = (const char *[]){ "bi_tcxo" },
		.num_parents = 1,
		.ops = &dp_10nm_vco_clk_ops,
	},
};

static struct clk_fixed_factor dp_link_clk_divsel_ten = {
	.div = 10,
	.mult = 1,
	.hw.init = &(struct clk_init_data){
		.name = "dp_link_clk_divsel_ten",
		.parent_names = (const char *[]){ "dp_vco_clk" },
		.num_parents = 1,
		.flags = CLK_SET_RATE_PARENT,
		.ops = &clk_fixed_factor_ops,
	},
};

static struct clk_fixed_factor dp_vco_divsel_two_clk_src = {
	.div = 2,
	.mult = 1,
	.hw.init = &(struct clk_init_data){
		.name = "dp_vco_divsel_two_clk_src",
		.parent_names = (const char *[]){ "dp_vco_clk" },
		.num_parents = 1,
		.ops = &clk_fixed_factor_ops,
	},
};

static struct clk_fixed_factor dp_vco_divsel_four_clk_src = {
	.div = 4,
	.mult = 1,
	.hw.init = &(struct clk_init_data){
		.name = "dp_vco_divsel_four_clk_src",
		.parent_names = (const char *[]){ "dp_vco_clk" },
		.num_parents = 1,
		.ops = &clk_fixed_factor_ops,
	},
};

static struct clk_fixed_factor dp_vco_divsel_six_clk_src = {
	.div = 6,
	.mult = 1,
	.hw.init = &(struct clk_init_data){
		.name = "dp_vco_divsel_six_clk_src",
		.parent_names = (const char *[]){ "dp_vco_clk" },
		.num_parents = 1,
		.ops = &clk_fixed_factor_ops,
	},
};

static struct clk_regmap_mux dp_vco_divided_clk_src_mux = {
	.reg = 0x64,
	.shift = 0,
	.width = 2,
	.clkr = {
		.hw.init = &(struct clk_init_data){
			.name = "dp_vco_divided_clk_src_mux",
			.parent_names =
				(const char *[]){"dp_vco_divsel_two_clk_src",
					"dp_vco_divsel_four_clk_src",
					"dp_vco_divsel_six_clk_src"},
			.num_parents = 3,
			.ops = &mux_clk_ops,
			.flags = CLK_SET_RATE_PARENT,
		},
	},
};

static int clk_mux_determine_rate(struct clk_hw *hw,
		struct clk_rate_request *req)
{
	int ret = __clk_mux_determine_rate_closest(hw, req);

	if (ret)
		return ret;

	/* Set the new parent of mux if there is a new valid parent */
	if (hw->clk && req->best_parent_hw->clk)
		clk_set_parent(hw->clk, req->best_parent_hw->clk);
	return 0;
}

static unsigned long mux_recalc_rate(struct clk_hw *hw,
		unsigned long parent_rate)
{
	struct clk *div_clk, *vco_clk;
	struct dp_pll_vco_clk *vco;

	div_clk = clk_get_parent(hw->clk);
	if (!div_clk)
		return 0;
	vco_clk = clk_get_parent(div_clk);
	if (!vco_clk)
		return 0;
	vco = to_dp_vco_hw(__clk_get_hw(vco_clk));

	if (vco->rate == DP_VCO_HSCLK_RATE_8100MHZDIV1000)
		return vco->rate / 6;
	else if (vco->rate == DP_VCO_HSCLK_RATE_5400MHZDIV1000)
		return vco->rate / 4;
	return vco->rate / 2;
}

static struct clk_hw *mdss_dp_pllcc_10nm[] = {
	[DP_VCO_CLK] = &dp_vco_clk.hw,
	[DP_LINK_CLK_DIVSEL_TEN] = &dp_link_clk_divsel_ten.hw,
	[DP_VCO_DIVIDED_TWO_CLK_SRC] = &dp_vco_divsel_two_clk_src.hw,
	[DP_VCO_DIVIDED_FOUR_CLK_SRC] = &dp_vco_divsel_four_clk_src.hw,
	[DP_VCO_DIVIDED_SIX_CLK_SRC] = &dp_vco_divsel_six_clk_src.hw,
	[DP_VCO_DIVIDED_CLK_SRC_MUX] = &dp_vco_divided_clk_src_mux.clkr.hw,
};

static struct dp_pll_db dp_pdb_10nm;

int dp_pll_clock_register_10nm(struct dp_pll *pll)
{
	int rc, i;
	struct platform_device *pdev = pll->pdev;
	struct regmap *regmap;
	struct clk *clk;
	int num_clks = ARRAY_SIZE(mdss_dp_pllcc_10nm);

	pll->clk_data = kzalloc(sizeof(*pll->clk_data), GFP_KERNEL);
	if (!pll->clk_data)
		return -ENOMEM;

	pll->clk_data->clks = kcalloc(num_clks, sizeof(struct clk *),
			GFP_KERNEL);
	if (!pll->clk_data->clks) {
		kfree(pll->clk_data);
		return -ENOMEM;
	}
	pll->clk_data->clk_num = num_clks;

	pll->priv = &dp_pdb_10nm;
	dp_pdb_10nm.pll = pll;

	regmap = regmap_init(&pdev->dev, &dp_pixel_mux_regmap_ops, pll,
			&dp_pll_10nm_cfg);
	if (IS_ERR(regmap)) {
		rc = PTR_ERR(regmap);
		goto clk_reg_fail;
	}
	mux_clk_ops = clk_regmap_mux_closest_ops;
	mux_clk_ops.determine_rate = clk_mux_determine_rate;
	mux_clk_ops.recalc_rate = mux_recalc_rate;

	dp_vco_clk.priv = pll;
	dp_vco_divided_clk_src_mux.clkr.regmap = regmap;

	for (i = DP_VCO_CLK; i <= DP_VCO_DIVIDED_CLK_SRC_MUX; i++) {
		clk = clk_register(&pdev->dev, mdss_dp_pllcc_10nm[i]);
		if (IS_ERR(clk)) {
			DP_ERR("clk registration failed for DP: %d\n",
					pll->index);
			rc = -EINVAL;
			goto clk_reg_fail;
		}
		pll->clk_data->clks[i] = clk;
	}

	rc = of_clk_add_provider(pdev->dev.of_node, of_clk_src_onecell_get,
			pll->clk_data);
	if (rc) {
		DP_ERR("Clock register failed rc=%d\n", rc);
		rc = -EPROBE_DEFER;
		goto clk_reg_fail;
	}
	return 0;

clk_reg_fail:
	dp_pll_clock_unregister_5nm(pll);
	return rc;
}
