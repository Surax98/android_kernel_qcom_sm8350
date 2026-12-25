// SPDX-License-Identifier: GPL-2.0-only
/*
 * LG DTS:X on the ADSP, driven from the kernel.
 *
 * The judyln ADSP firmware has LG's DTS module and the ACDB puts it in the
 * ASM topology of normal and offload playback (app types 69936, 69940-2 ->
 * topology 0x10009010). On stock, LG's audio HAL sent its parameters to
 * offload streams only (msm-4.9 CONFIG_SND_LGE_DTS). Here the kernel keeps
 * the settings and sends them to every PCM and compress playback session
 * when it starts, and to all open sessions when a setting changes.
 *
 * Settings are mixer controls named like LG's ("dts_turn_on", "dts_virt_on",
 * ...), one value each. A setting never written is never sent, so the DSP
 * keeps its ACDB default, and nothing at all is sent until dts_turn_on is
 * written. Like LG's HAL, the kernel sets the volume level (unity for PCM:
 * AudioFlinger applied the volume already; the stream gain for offload) and
 * the speaker flag, and keeps the virtualizer off on the (mono) speaker.
 */
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <sound/soc.h>
#include <dsp/apr_audio-v2.h>
#include <dsp/q6asm-v2.h>
#include "lge_dsp_sound_dts.h"

#define LGE_DTS_MODULE_ID	0x1000F010
#define LGE_DTS_TOPOLOGY	0x10009010	/* LG's ASM topology with the module (ACDB) */
#define LGE_DTS_UNSET		(-1)

static const u32 lge_dts_param_id[LGE_DTS_PARAM_MAX] = {
	0x1000F011, 0x1000F012, 0x1000F013, 0x1000F014, 0x1000F015,
	0x1000F016, 0x1000F017, 0x1000F018, 0x1000F019, 0x1000F01A,
	0x1000F01B, 0x1000F01C, 0x1000F01D, 0x1000F01E, 0x1000F01F,
	0x1000F020, 0x1000F021, 0x1000F024, 0x1000F025, 0x1000F026,
	0x1000F022, 0x1000F023, 0x1000F027,
};

struct lge_dts_stream {
	struct list_head node;
	struct audio_client *ac;
	int fe_id;
	u32 volume;
	bool speaker;
};

static DEFINE_MUTEX(lge_dts_lock);	/* settings and streams */
static LIST_HEAD(lge_dts_streams);
/*
 * LG's defaults: its HAL always sent params 0-19, all 0 unless set (EQ, bass,
 * vocal boost and loudness off). The ACDB has no values for this module, so
 * anything left unsent runs on the module's unknown built-in defaults.
 * Fade on: LG's HAL set it before every change; without it the module ignores
 * mode changes. Nothing at all goes out before dts_turn_on is written.
 */
static int lge_dts_value[LGE_DTS_PARAM_MAX] = {
	[DTS_TURN_ON] = LGE_DTS_UNSET,
	[DTS_FADE_ENABLE] = 1,
};

/*
 * The 3D virtualizer comes out ~13 dB quieter (by ear on earphones; no DTS
 * setting changes it). Made up in the ASM volume module after it in the
 * topology, Q13: PCM playback never sets its master gain, stereo offload uses
 * the per-channel gain. shortcut: a HAL-set master gain (>2 ch offload) is
 * overwritten while DTS:X runs; scale it instead if such streams matter.
 */
static int lge_dts_makeup_gain = 0x8000;	/* +12 dB */

static void lge_dts_send(struct lge_dts_stream *s, int idx, int val)
{
	struct param_hdr_v3 hdr = {
		.module_id = LGE_DTS_MODULE_ID,
		.instance_id = INSTANCE_ID_0,
		.param_id = lge_dts_param_id[idx],
		.param_size = sizeof(val),
	};
	int rc = q6asm_pack_and_set_pp_param_in_band(s->ac, hdr, (u8 *)&val);

	if (rc)
		pr_err("%s: session %d param 0x%x = %d: rc %d\n", __func__,
		       s->ac->session, hdr.param_id, val, rc);
}

/* the value the DSP gets for a user setting on this stream */
static int lge_dts_stream_value(struct lge_dts_stream *s, int idx)
{
	if (idx == DTS_VIRT_ON && s->speaker)
		return 0;
	return lge_dts_value[idx];
}

/* like LG's HAL (lge_dts_set_all): every change resends all of it, turn_on last */
static void lge_dts_send_all(struct lge_dts_stream *s)
{
	int idx, gain, topology;

	if (lge_dts_value[DTS_TURN_ON] == LGE_DTS_UNSET)
		return;
	s->speaker = msm_pcm_routing_lge_fe_on_speaker(s->fe_id);
	lge_dts_send(s, DTS_FADE_ENABLE, lge_dts_value[DTS_FADE_ENABLE]);
	lge_dts_send(s, DTS_SPEAKER_ENABLE, s->speaker);
	for (idx = 0; idx < LGE_DTS_PARAM_MAX; idx++) {
		if (idx == DTS_VOLUME_LEVEL || idx == DTS_TURN_ON ||
		    idx == DTS_SPEAKER_ENABLE || idx == DTS_FADE_ENABLE ||
		    lge_dts_value[idx] == LGE_DTS_UNSET)
			continue;
		lge_dts_send(s, idx, lge_dts_stream_value(s, idx));
	}
	lge_dts_send(s, DTS_VOLUME_LEVEL, s->volume);
	lge_dts_send(s, DTS_TURN_ON, lge_dts_value[DTS_TURN_ON]);
	/* a stream on another topology has no DTS module: the makeup would only clip it */
	topology = q6asm_get_asm_topology(s->ac->session);
	gain = lge_dts_value[DTS_TURN_ON] == 1 &&
	       lge_dts_stream_value(s, DTS_VIRT_ON) == 1 &&
	       topology == LGE_DTS_TOPOLOGY ?
		lge_dts_makeup_gain : LGE_DTS_UNITY_VOLUME;
	if (q6asm_set_volume(s->ac, gain) < 0)
		pr_err("%s: session %d makeup gain 0x%x failed\n", __func__,
		       s->ac->session, gain);
	pr_info("lge_dts: session %d fe %d topology 0x%x: on %d speaker %d virt %d mode %d vol 0x%x gain 0x%x\n",
		s->ac->session, s->fe_id, topology, lge_dts_value[DTS_TURN_ON], s->speaker,
		lge_dts_stream_value(s, DTS_VIRT_ON),
		lge_dts_value[DTS_VIRT_MODE], s->volume, gain);
}

static struct lge_dts_stream *lge_dts_find(struct audio_client *ac)
{
	struct lge_dts_stream *s;

	list_for_each_entry(s, &lge_dts_streams, node)
		if (s->ac == ac)
			return s;
	return NULL;
}

/* a playback session is open in the DSP and about to run (process context) */
void lge_dts_stream_start(struct audio_client *ac, int fe_id, u32 volume)
{
	struct lge_dts_stream *s;

	if (!ac)
		return;
	mutex_lock(&lge_dts_lock);
	s = lge_dts_find(ac);
	if (!s) {
		s = kzalloc(sizeof(*s), GFP_KERNEL);
		if (!s)
			goto out;
		s->ac = ac;
		list_add(&s->node, &lge_dts_streams);
	}
	s->fe_id = fe_id;
	s->volume = volume;
	lge_dts_send_all(s);
out:
	mutex_unlock(&lge_dts_lock);
}

void lge_dts_stream_volume(struct audio_client *ac, u32 volume)
{
	struct lge_dts_stream *s;

	mutex_lock(&lge_dts_lock);
	s = lge_dts_find(ac);
	if (s && s->volume != volume) {
		s->volume = volume;
		if (lge_dts_value[DTS_TURN_ON] != LGE_DTS_UNSET)
			lge_dts_send(s, DTS_VOLUME_LEVEL, volume);
	}
	mutex_unlock(&lge_dts_lock);
}

/* before the session is closed: no parameter is sent to it afterwards */
void lge_dts_stream_stop(struct audio_client *ac)
{
	struct lge_dts_stream *s;

	mutex_lock(&lge_dts_lock);
	s = lge_dts_find(ac);
	if (s) {
		list_del(&s->node);
		kfree(s);
	}
	mutex_unlock(&lge_dts_lock);
}

static void lge_dts_routing_work(struct work_struct *work)
{
	struct lge_dts_stream *s;

	mutex_lock(&lge_dts_lock);
	list_for_each_entry(s, &lge_dts_streams, node)
		if (msm_pcm_routing_lge_fe_on_speaker(s->fe_id) != s->speaker)
			lge_dts_send_all(s);
	mutex_unlock(&lge_dts_lock);
}
static DECLARE_WORK(lge_dts_routing, lge_dts_routing_work);

/* a playback route changed (called with the routing lock held: defer) */
void lge_dts_routing_changed(void)
{
	schedule_work(&lge_dts_routing);
}

static int lge_dts_get(struct snd_kcontrol *kcontrol,
		       struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;
	int val = lge_dts_value[mc->reg];

	ucontrol->value.integer.value[0] = val == LGE_DTS_UNSET ? 0 : val;
	return 0;
}

static int lge_dts_put(struct snd_kcontrol *kcontrol,
		       struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;
	long val = ucontrol->value.integer.value[0];
	struct lge_dts_stream *s;

	if (val < 0 || val > mc->max)
		return -EINVAL;

	mutex_lock(&lge_dts_lock);
	lge_dts_value[mc->reg] = val;
	list_for_each_entry(s, &lge_dts_streams, node)
		lge_dts_send_all(s);
	mutex_unlock(&lge_dts_lock);
	return 1;
}

static int lge_dts_gain_get(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.integer.value[0] = lge_dts_makeup_gain;
	return 0;
}

static int lge_dts_gain_put(struct snd_kcontrol *kcontrol,
			    struct snd_ctl_elem_value *ucontrol)
{
	long val = ucontrol->value.integer.value[0];
	struct lge_dts_stream *s;

	if (val < LGE_DTS_UNITY_VOLUME || val > 0xffff)
		return -EINVAL;
	mutex_lock(&lge_dts_lock);
	lge_dts_makeup_gain = val;
	list_for_each_entry(s, &lge_dts_streams, node)
		lge_dts_send_all(s);
	mutex_unlock(&lge_dts_lock);
	return 1;
}

#define LGE_DTS_CTL(name, idx, max) \
	SOC_SINGLE_EXT(name, idx, 0, max, 0, lge_dts_get, lge_dts_put)

/* LG's names and ranges; volume level and speaker flag are set by the kernel */
static const struct snd_kcontrol_new lge_dts_controls[] = {
	LGE_DTS_CTL("dts_turn_on", DTS_TURN_ON, 1),
	LGE_DTS_CTL("dts_virt_on", DTS_VIRT_ON, 1),
	LGE_DTS_CTL("dts_virt_mode", DTS_VIRT_MODE, 2),
	LGE_DTS_CTL("dts_geq_on", DTS_GEQ_ON, 1),
	LGE_DTS_CTL("dts_geq_band1", DTS_GEQ_BAND1, 20),
	LGE_DTS_CTL("dts_geq_band2", DTS_GEQ_BAND2, 20),
	LGE_DTS_CTL("dts_geq_band3", DTS_GEQ_BAND3, 20),
	LGE_DTS_CTL("dts_geq_band4", DTS_GEQ_BAND4, 20),
	LGE_DTS_CTL("dts_geq_band5", DTS_GEQ_BAND5, 20),
	LGE_DTS_CTL("dts_geq_band6", DTS_GEQ_BAND6, 20),
	LGE_DTS_CTL("dts_geq_band7", DTS_GEQ_BAND7, 20),
	LGE_DTS_CTL("dts_geq_band8", DTS_GEQ_BAND8, 20),
	LGE_DTS_CTL("dts_geq_band9", DTS_GEQ_BAND9, 20),
	LGE_DTS_CTL("dts_geq_band10", DTS_GEQ_BAND10, 20),
	LGE_DTS_CTL("dts_geq_preset", DTS_GEQ_PRESET, 12),
	LGE_DTS_CTL("dts_bassboost_on", DTS_BASSBOOST_ON, 1),
	LGE_DTS_CTL("dts_bassboost_level", DTS_BASSBOOST_LEVEL, 100),
	LGE_DTS_CTL("dts_vocalboost_on", DTS_VOCALBOOST_ON, 1),
	LGE_DTS_CTL("dts_vocalboost_level", DTS_VOCALBOOST_LEVEL, 100),
	LGE_DTS_CTL("dts_loudnesslvl_on", DTS_LOUDNESS_LEVEL_ON, 1),
	LGE_DTS_CTL("dts_fade_enable", DTS_FADE_ENABLE, 1),
	/* Q13 makeup gain while the virtualizer runs (8192 = 0 dB) */
	SOC_SINGLE_EXT("dts_makeup_gain", 0, 0, 0xffff, 0,
		       lge_dts_gain_get, lge_dts_gain_put),
};

void lge_dts_add_controls(struct snd_soc_component *component)
{
	snd_soc_add_component_controls(component, lge_dts_controls,
				       ARRAY_SIZE(lge_dts_controls));
}
