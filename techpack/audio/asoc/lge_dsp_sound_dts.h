/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * LG DTS:X on the ADSP: LG's DTS module (in the judyln ADSP firmware and in
 * the ACDB playback topology 0x10009010) driven from the kernel.
 */
#ifndef __LGE_DSP_SOUND_DTS_H
#define __LGE_DSP_SOUND_DTS_H

#include <sound/soc.h>
#include <dsp/q6asm-v2.h>

/* LG's parameter order (msm-4.9 lge_dsp_sound_dts.h) */
enum {
	DTS_VIRT_ON = 0,
	DTS_VIRT_MODE,
	DTS_GEQ_ON,
	DTS_GEQ_BAND1,
	DTS_GEQ_BAND2,
	DTS_GEQ_BAND3,
	DTS_GEQ_BAND4,
	DTS_GEQ_BAND5,
	DTS_GEQ_BAND6,
	DTS_GEQ_BAND7,
	DTS_GEQ_BAND8,
	DTS_GEQ_BAND9,
	DTS_GEQ_BAND10,
	DTS_BASSBOOST_ON,
	DTS_VOCALBOOST_ON,
	DTS_LOUDNESS_LEVEL_ON,
	DTS_GEQ_PRESET,
	DTS_BASSBOOST_LEVEL,
	DTS_VOCALBOOST_LEVEL,
	DTS_VOLUME_LEVEL,
	DTS_TURN_ON,
	DTS_SPEAKER_ENABLE,
	DTS_FADE_ENABLE,
	LGE_DTS_PARAM_MAX
};

#define LGE_DTS_UNITY_VOLUME	0x2000	/* Q13, like the compress volume */

#ifdef CONFIG_SND_LGE_DTS
void lge_dts_stream_start(struct audio_client *ac, int fe_id, u32 volume);
void lge_dts_stream_volume(struct audio_client *ac, u32 volume);
void lge_dts_stream_stop(struct audio_client *ac);
void lge_dts_routing_changed(void);
void lge_dts_add_controls(struct snd_soc_component *component);
bool msm_pcm_routing_lge_fe_on_speaker(int fe_id);
#else
static inline void lge_dts_stream_start(struct audio_client *ac, int fe_id,
					u32 volume) {}
static inline void lge_dts_stream_volume(struct audio_client *ac, u32 volume) {}
static inline void lge_dts_stream_stop(struct audio_client *ac) {}
static inline void lge_dts_routing_changed(void) {}
static inline void lge_dts_add_controls(struct snd_soc_component *component) {}
#endif

#endif /* __LGE_DSP_SOUND_DTS_H */
