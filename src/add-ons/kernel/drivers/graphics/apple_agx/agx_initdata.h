/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AGX_INITDATA_H
#define AGX_INITDATA_H


/*!	The GPU's configuration, from the device tree and its ID registers, and
	the three large blobs of the init data built from it: HwDataA (power
	management), HwDataB (the GPU's description) and Globals. Neither the
	kernel nor the hardware is needed: the host test (test/) builds the
	blobs from a Mac's real device tree and compares them with m1n1's.

	The values are those of the Asahi Linux driver's initdata.rs, hw/mod.rs
	and hw/t8103.rs (github.com/AsahiLinux/linux commit 201be96df565,
	"GPL-2.0-only OR MIT", used under the MIT license; Copyright The Asahi
	Linux Contributors; the full notice is in agx_fw_13_5.h) for firmware
	13.5 on the T8103 (M1).
*/


#include "agx_float.h"
#include "agx_fw_13_5.h"


namespace agx {


#define AGX_MAX_PSTATES		16
#define AGX_MAX_POWER_ZONES	5

struct PState {
	uint32	freq_hz;
	uint32	volt_mv;	// one cluster on the M1
	uint32	pwr_mw;
};

struct PowerZoneConfig {
	uint32	target;
	uint32	target_offset;
	uint32	filter_tc;
};

// The Rust driver's PwrConfig: the device tree's values or their defaults.
struct PowerConfig {
	PState	perf_states[AGX_MAX_PSTATES];
	uint32	perf_state_count;
	PowerZoneConfig power_zones[AGX_MAX_POWER_ZONES];
	uint32	power_zone_count;
	F32		core_leak_coef;
	F32		sram_leak_coef;
	uint32	max_power_mw;
	uint32	max_freq_mhz;
	uint32	perf_base_pstate;
	uint32	perf_max_pstate;
	uint32	min_sram_microvolt;
	uint32	avg_power_filter_tc_ms;
	F32		avg_power_ki_only;
	F32		avg_power_kp;
	uint32	avg_power_min_duty_cycle;
	uint32	avg_power_target_filter_tc;
	F32		fast_die0_integral_gain;
	F32		fast_die0_proportional_gain;
	uint32	fast_die0_prop_tgt_delta;
	uint32	fast_die0_release_temp;
	uint32	fender_idle_off_delay_ms;
	uint32	fw_early_wake_timeout_ms;
	uint32	idle_off_delay_ms;
	uint32	idle_off_standby_timer;
	uint32	perf_boost_ce_step;
	uint32	perf_boost_min_util;
	uint32	perf_filter_drop_threshold;
	uint32	perf_filter_time_constant;
	uint32	perf_filter_time_constant2;
	F32		perf_integral_gain;
	F32		perf_integral_gain2;
	uint32	perf_integral_min_clamp;
	F32		perf_proportional_gain;
	F32		perf_proportional_gain2;
	uint32	perf_reset_iters;
	uint32	perf_tgt_utilization;
	uint32	power_sample_period;
	uint32	ppm_filter_time_constant_ms;
	F32		ppm_ki;
	F32		ppm_kp;
	uint32	pwr_filter_time_constant;
	F32		pwr_integral_gain;
	uint32	pwr_integral_min_clamp;
	uint32	pwr_min_duty_cycle;
	F32		pwr_proportional_gain;
	uint32	pwr_sample_period_aic_clks;
	int32	se_engagement_criteria;
	uint32	se_filter_time_constant;
	uint32	se_filter_time_constant_1;
	uint32	se_inactive_threshold;
	F32		se_ki;
	F32		se_ki_1;
	F32		se_kp;
	F32		se_kp_1;
	uint32	se_reset_criteria;
};

// What the ID registers say (regs.rs, get_gpu_id()).
struct GpuId {
	uint32	id_version;
	uint32	id_unk08;
	uint32	id_counts_1;
	uint32	id_counts_2;
	uint32	id_unk18;
	uint32	id_clusters;
	uint32	core_mask_0;
	uint32	core_mask_1;

	uint32	gpu_gen;		// 13
	char	gpu_variant;	// 'G'
	uint32	gpu_rev_id;		// GpuRevisionID: A0 = 1 ... C1 = 6
	uint32	num_clusters;
	uint32	num_cores;
	uint32	num_frags;
	uint32	num_gps;
	uint32	core_mask;		// of the one cluster
	uint32	total_active_cores;
};

// The T8103's constants (hw/t8103.rs) the builders need.
#define AGX_T8103_CHIP_ID			0x8103
#define AGX_T8103_GPU_CORE			11		// GpuCore::G13G
#define AGX_T8103_BASE_CLOCK_HZ		24000000
#define AGX_T8103_UAT_OAS			40
#define AGX_T8103_MAX_CLUSTERS		1
#define AGX_T8103_MAX_CORES			8
#define AGX_T8103_MAX_FRAGS			8
#define AGX_T8103_MAX_GPS			4

// IOMapping of hw/t8103.rs: the registers the firmware has mapped for it
struct IOMappingConfig {
	uint64	base;
	uint32	size;
	bool	writable;
	const char* name;
};

#define AGX_IO_MAPPING_SLOTS	0x19
extern const IOMappingConfig kT8103IOMappings[AGX_IO_MAPPING_SLOTS];

// GPU virtual addresses the init data names (gpu.rs, mmu.rs)
#define AGX_IOVA_USER_TOP			(1ULL << 39)
#define AGX_IOVA_UNK_PAGE			(AGX_IOVA_USER_TOP - 2 * 0x4000)
#define AGX_IOVA_KERN_TIMESTAMP		0xffffffae10000000ULL
#define AGX_IOVA_KERN_GPU_BUFMGR_LOW	0x2000000000ULL
#define AGX_IOVA_KERN_GPU_BUFMGR_HIGH	0xffffffaeffff0000ULL


/*!	Reads the power configuration from the GPU node of a flattened device
	tree, as PwrConfig::load() does. On failure \a error says what was
	wrong.
*/
status_t	read_power_config(const void* fdt, int gpuNode,
				PowerConfig& config, char* error, size_t errorSize);

/*!	Decodes the ID registers (filled in by the caller) into the rest of
	\a id. Fails for anything but a G13G with one cluster.
*/
status_t	decode_gpu_id(GpuId& id, char* error, size_t errorSize);

/*!	The blobs, into zeroed memory. HwDataB's I/O mappings and SRAM pointer
	are not set: the driver fills them in once it has mapped them.
*/
void		build_hwdata_a(HwDataA& a, const PowerConfig& power,
				const GpuId& id);
void		build_hwdata_b(HwDataB& b, const PowerConfig& power,
				const GpuId& id, uint64 uatTTBBase);
void		build_globals(Globals& g, const PowerConfig& power);

/*!	One UatLevelInfo (initdata.rs, uat_level_info()). */
UatLevelInfo	uat_level_info(uint32 indexShift, uint32 entries);


}	// namespace agx


#endif	// AGX_INITDATA_H
