/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The structures the GPU firmware of macOS 13.5 shares with the main CPU on
 * an M1 (AGX G13): the init data and its tree, the channels' state and
 * messages. One firmware, one GPU generation: nothing else may use them.
 *
 * Transcribed from the Asahi Linux GPU driver, drivers/gpu/drm/asahi/fw/
 * initdata.rs, channels.rs, event.rs, job.rs, workqueue.rs, buffer.rs,
 * vertex.rs, fragment.rs and microseq.rs of github.com/AsahiLinux/linux, commit
 * 201be96df565 ("SPDX-License-Identifier: GPL-2.0-only OR MIT"), used here
 * under the MIT license:
 *
 *   Copyright The Asahi Linux Contributors
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a
 *   copy of this software and associated documentation files (the
 *   "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish,
 *   distribute, sublicense, and/or sell copies of the Software, and to
 *   permit persons to whom the Software is furnished to do so, subject to
 *   the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included
 *   in all copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 *   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *   IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 *   CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 *   TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 *   SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The structures were transcribed mechanically (test/rust2cpp.py: every
 * "#[ver(...)]" condition evaluated for V13_5 and G13, every type mapped to
 * one of fixed size) and are checked against m1n1's Python model of the same
 * firmware (proxyclient/m1n1/fw/agx, MIT): every size below, and every
 * offset in agx_fw_offsets_13_5.h, which test/layout.py generates from it.
 * Rust's repr(C) rules are C's: natural alignment, so a "uint64" is 8-byte
 * aligned where the Rust has u64; the Rust's U32/U64 are packed (agx_u32,
 * agx_u64), GPU pointers are plain u64.
 */
#ifndef AGX_FW_13_5_H
#define AGX_FW_13_5_H


#include <SupportDefs.h>


namespace agx {


// "apple,firmware-compat" of the GPU node this header is for
#define AGX_FIRMWARE_13_5	((13 << 16) | (5 << 8) | 0)

// an IEEE 754 single as its bits (agx_float.h computes them)
typedef uint32 agx_f32;

// the Rust driver's U32 and U64: no alignment
struct agx_u32 {
	uint32	value;
} __attribute__((packed));

struct agx_u64 {
	uint64	value;
} __attribute__((packed));

// a GPU virtual address (0 is "none"); packed, as the Rust driver has them
typedef agx_u64 agx_gpu_pointer;

// a channel: its state (read and write pointers) and its ring of messages
struct ChannelRing {
	agx_gpu_pointer	state;
	agx_gpu_pointer	ring;
};


//	#pragma mark - init data (fw/initdata.rs)


struct FwStatusFlags {
	uint64 halt_count;
	uint8 __pad0[8];
	uint32 halted;
	uint8 __pad1[0xc];
	uint32 resume;
	uint8 __pad2[0xc];
	uint32 unk_40;
	uint8 __pad3[0xc];
	uint32 unk_ctr;
	uint8 __pad4[0xc];
	uint32 unk_60;
	uint8 __pad5[0xc];
	uint32 unk_70;
	uint8 __pad6[0xc];
};

struct PipeChannels {
	ChannelRing vtx;
	ChannelRing frag;
	ChannelRing comp;
};

struct FwStatus {
	ChannelRing fwctl_channel;
	FwStatusFlags flags;
};

struct HwDataShared1 {
	int32 table[0x10];
	uint8 unk_44[0x60];
	uint32 unk_a4;
	uint32 unk_a8;
};

struct HwDataShared2Curve {
	uint32 unk_0;
	uint32 unk_4;
	uint16 t1[0x10];
	int16 t2[0x10];
	int32 t3[8][0x10];
};

struct HwDataShared2G14 {
	uint32 unk_0[5];
	uint32 unk_14;
	uint32 unk_18[8];
	HwDataShared2Curve curve1;
	HwDataShared2Curve curve2;
};

struct HwDataShared2 {
	int32 table[0xa];
	uint8 unk_28[0x10];
	HwDataShared2G14 g14;
	uint32 unk_500;
	uint32 unk_504;
	uint32 unk_508;
	uint32 unk_50c;
};

struct HwDataShared3 {
	uint32 unk_0;
	uint32 unk_4;
	uint32 unk_8;
	uint32 table[0x10];
	uint32 unk_4c;
};

struct HwDataA130Extra {
	uint8 unk_0[0x38];
	uint32 unk_38;
	uint32 unk_3c;
	uint32 gpu_se_inactive_threshold;
	uint32 unk_44;
	int32 gpu_se_engagement_criteria;
	uint32 gpu_se_reset_criteria;
	uint32 unk_50;
	uint32 unk_54;
	uint32 unk_58;
	uint32 unk_5c;
	agx_f32 gpu_se_filter_a_neg;
	agx_f32 gpu_se_filter_1_a_neg;
	agx_f32 gpu_se_filter_a;
	agx_f32 gpu_se_filter_1_a;
	agx_f32 gpu_se_ki_dt;
	agx_f32 gpu_se_ki_1_dt;
	agx_f32 unk_78;
	agx_f32 unk_7c;
	agx_f32 gpu_se_kp;
	agx_f32 gpu_se_kp_1;
	uint32 unk_88;
	uint32 unk_8c;
	uint32 max_pstate_scaled_1;
	uint32 unk_94;
	uint32 unk_98;
	agx_f32 unk_9c;
	uint32 unk_a0;
	uint32 unk_a4;
	uint32 gpu_se_filter_time_constant_ms;
	uint32 gpu_se_filter_time_constant_1_ms;
	agx_u64 gpu_se_filter_time_constant_clks;
	agx_u64 gpu_se_filter_time_constant_1_clks;
	uint32 unk_c0;
	agx_f32 unk_c4;
	uint8 unk_c8[0x4c];
	agx_f32 unk_114;
	uint32 unk_118;
	uint32 unk_11c;
	uint32 unk_120;
	uint32 unk_124;
	uint32 max_pstate_scaled_2;
	uint8 unk_12c[0x8c];
};

struct T81xxData {
	uint32 unk_d8c;
	uint32 unk_d90;
	uint32 unk_d94;
	uint32 unk_d98;
	agx_f32 unk_d9c;
	uint32 unk_da0;
	agx_f32 unk_da4;
	uint32 unk_da8;
	agx_f32 unk_dac;
	uint32 unk_db0;
	uint32 unk_db4;
	agx_f32 unk_db8;
	agx_f32 unk_dbc;
	uint32 unk_dc0;
	uint32 unk_dc4;
	uint32 unk_dc8;
	uint32 max_pstate_scaled;
};

struct PowerZone {
	agx_f32 val;
	uint32 target;
	uint32 target_off;
	uint32 filter_tc_x4;
	uint32 filter_tc_xperiod;
	uint32 unk_10;
	uint32 unk_14;
	agx_f32 filter_a_neg;
	agx_f32 filter_a;
	uint32 pad;
};

struct AuxLeakCoef {
	agx_f32 afr_1[2];
	agx_f32 cs_1[2];
	agx_f32 afr_2[2];
	agx_f32 cs_2[2];
};

struct HwDataA {
	uint32 unk_0;
	uint32 clocks_per_period;
	uint32 clocks_per_period_2;
	uint32 unk_8;
	uint32 pwr_status;
	agx_f32 unk_10;
	uint32 unk_14;
	uint32 unk_18;
	uint32 unk_1c;
	uint32 unk_20;
	uint32 unk_24;
	uint32 actual_pstate;
	uint32 tgt_pstate;
	uint32 unk_30;
	uint32 cur_pstate;
	uint32 unk_38;
	uint32 unk_3c_0;
	uint32 base_pstate_scaled;
	uint32 unk_40;
	uint32 max_pstate_scaled;
	uint32 unk_48;
	uint32 min_pstate_scaled;
	agx_f32 freq_mhz;
	uint8 unk_54[0x20];
	uint32 unk_74_0;
	agx_f32 sram_k[0x10];
	uint8 unk_b4[0x100];
	uint32 unk_1b4;
	uint32 temp_c;
	uint32 avg_power_mw;
	agx_u64 update_ts;
	uint32 unk_1c8;
	uint8 unk_1cc[0x478];
	uint8 pad_644[8];
	uint32 unk_64c;
	uint32 unk_650;
	uint32 pad_654;
	agx_f32 pwr_filter_a_neg;
	uint32 pad_65c;
	agx_f32 pwr_filter_a;
	uint32 pad_664;
	agx_f32 pwr_integral_gain;
	uint32 pad_66c;
	agx_f32 pwr_integral_min_clamp;
	agx_f32 max_power_1;
	agx_f32 pwr_proportional_gain;
	uint32 pad_67c;
	agx_f32 pwr_pstate_related_k;
	int32 pwr_pstate_max_dc_offset;
	uint32 unk_688;
	uint32 max_pstate_scaled_2;
	uint32 pad_690;
	uint32 unk_694;
	uint32 max_power_2;
	uint8 pad_69c[0x18];
	uint32 unk_6b4;
	uint8 unk_6b8_0[0x10];
	uint32 max_pstate_scaled_3;
	uint32 unk_6bc;
	uint8 pad_6c0[0x14];
	uint32 ppm_filter_tc_periods_x4;
	uint32 unk_6d8;
	uint32 pad_6dc;
	agx_f32 ppm_filter_a_neg;
	uint32 pad_6e4;
	agx_f32 ppm_filter_a;
	uint32 pad_6ec;
	agx_f32 ppm_ki_dt;
	uint32 pad_6f4;
	uint32 pwr_integral_min_clamp_2;
	agx_f32 unk_6fc;
	agx_f32 ppm_kp;
	uint32 pad_704;
	uint32 unk_708;
	uint32 pwr_min_duty_cycle;
	uint32 max_pstate_scaled_4;
	uint32 unk_714;
	uint32 pad_718;
	agx_f32 unk_71c;
	uint32 max_power_3;
	uint32 cur_power_mw_2;
	uint32 ppm_filter_tc_ms;
	uint32 unk_72c;
	uint32 ppm_filter_tc_clks;
	uint32 unk_730_4;
	uint32 unk_730_8;
	uint32 unk_730_c;
	agx_f32 unk_730;
	uint32 unk_734;
	uint32 unk_738;
	uint32 unk_73c;
	uint32 unk_740;
	uint32 unk_744;
	agx_f32 unk_748[4];
	uint32 unk_758;
	uint32 perf_tgt_utilization;
	uint32 pad_760;
	uint32 perf_boost_min_util;
	uint32 perf_boost_ce_step;
	uint32 perf_reset_iters;
	uint32 pad_770;
	uint32 unk_774;
	uint32 unk_778;
	uint32 perf_filter_drop_threshold;
	agx_f32 perf_filter_a_neg;
	agx_f32 perf_filter_a2_neg;
	agx_f32 perf_filter_a;
	agx_f32 perf_filter_a2;
	agx_f32 perf_ki;
	agx_f32 perf_ki2;
	agx_f32 perf_integral_min_clamp;
	agx_f32 unk_79c;
	agx_f32 perf_kp;
	agx_f32 perf_kp2;
	agx_f32 boost_state_unk_k;
	uint32 base_pstate_scaled_2;
	uint32 max_pstate_scaled_5;
	uint32 base_pstate_scaled_3;
	uint32 pad_7b8;
	agx_f32 perf_cur_utilization;
	uint32 perf_tgt_utilization_2;
	uint8 pad_7c4[0x18];
	uint32 unk_7dc;
	uint8 unk_7e0_0[0x10];
	uint32 base_pstate_scaled_4;
	uint32 pad_7e4;
	uint8 unk_7e8[0x14];
	agx_f32 unk_7fc;
	agx_f32 pwr_min_duty_cycle_2;
	agx_f32 max_pstate_scaled_6;
	uint32 max_freq_mhz;
	uint32 pad_80c;
	uint32 unk_810;
	uint32 pad_814;
	uint32 pwr_min_duty_cycle_3;
	uint32 unk_81c;
	uint32 pad_820;
	agx_f32 min_pstate_scaled_4;
	uint32 max_pstate_scaled_7;
	uint32 unk_82c;
	agx_f32 unk_alpha_neg;
	agx_f32 unk_alpha;
	uint32 unk_838;
	uint32 unk_83c;
	uint8 pad_840[0x2c];
	uint32 unk_86c;
	agx_u64 fast_die0_sensor_mask;
	uint32 fast_die0_release_temp_cc;
	int32 unk_87c;
	uint32 unk_880;
	uint32 unk_884;
	uint32 pad_888;
	uint32 unk_88c;
	uint32 pad_890;
	agx_f32 unk_894;
	uint32 pad_898;
	agx_f32 fast_die0_ki_dt;
	uint32 pad_8a0;
	uint32 unk_8a4;
	agx_f32 unk_8a8;
	agx_f32 fast_die0_kp;
	uint32 pad_8b0;
	uint32 unk_8b4;
	uint32 pwr_min_duty_cycle_4;
	uint32 max_pstate_scaled_8;
	uint32 max_pstate_scaled_9;
	uint32 fast_die0_prop_tgt_delta;
	uint32 unk_8c8;
	uint32 unk_8cc;
	uint8 pad_8d0[0x14];
	uint8 unk_8e4_0[0x10];
	uint32 unk_8e4;
	uint32 unk_8e8;
	uint32 max_pstate_scaled_10;
	uint32 unk_8f0;
	uint32 unk_8f4;
	uint32 pad_8f8;
	uint32 pad_8fc;
	uint8 unk_900[0x24];
	agx_f32 unk_coef_a1[8][8];
	agx_f32 unk_coef_a2[8][8];
	uint8 pad_b24[0x70];
	uint32 max_pstate_scaled_11;
	uint32 freq_with_off;
	uint32 unk_b9c;
	agx_u64 unk_ba0;
	agx_u64 unk_ba8;
	uint32 unk_bb0;
	uint32 unk_bb4;
	uint8 pad_bb8_0[0x200];
	uint8 pad_bb8_200[8];
	uint8 pad_bb8[0x74];
	uint32 unk_c2c;
	uint32 power_zone_count;
	uint32 max_power_4;
	uint32 max_power_5;
	uint32 max_power_6;
	uint32 unk_c40;
	agx_f32 unk_c44;
	agx_f32 avg_power_target_filter_a_neg;
	agx_f32 avg_power_target_filter_a;
	uint32 avg_power_target_filter_tc_x4;
	uint32 avg_power_target_filter_tc_xperiod;
	uint32 avg_power_target_filter_tc_clks;
	uint32 unk_c58_4;
	PowerZone power_zones[5];
	uint32 avg_power_filter_tc_periods_x4;
	uint32 unk_cfc;
	uint32 unk_d00;
	agx_f32 avg_power_filter_a_neg;
	uint32 unk_d08;
	agx_f32 avg_power_filter_a;
	uint32 unk_d10;
	agx_f32 avg_power_ki_dt;
	uint32 unk_d18;
	uint32 unk_d1c;
	agx_f32 unk_d20;
	agx_f32 avg_power_kp;
	uint32 unk_d28;
	uint32 unk_d2c;
	uint32 avg_power_min_duty_cycle;
	uint32 max_pstate_scaled_12;
	uint32 max_pstate_scaled_13;
	uint32 unk_d3c;
	agx_f32 max_power_7;
	uint32 max_power_8;
	uint32 unk_d48;
	uint32 avg_power_filter_tc_ms;
	uint32 unk_d50;
	uint32 avg_power_filter_tc_clks;
	uint8 unk_d54_4[0xc];
	uint8 unk_d54[0x10];
	uint32 max_pstate_scaled_14;
	uint8 unk_d68[0x24];
	T81xxData t81xx_data;
	uint8 unk_dd0[0x40];
	uint8 unk_e10_pad[0x10];
	HwDataA130Extra unk_e10_0;
	uint8 unk_e10[0xc];
	agx_u64 fast_die0_sensor_mask_2;
	uint32 unk_e24;
	uint32 unk_e28;
	uint8 unk_e2c[0x1c];
	agx_f32 unk_coef_b1[8][8];
	agx_f32 unk_coef_b2[8][8];
	uint8 pad_1048[0x5e4];
	agx_u64 fast_die0_sensor_mask_alt;
	uint32 unk_163c;
	uint8 unk_1640[0x2000];
	uint32 unk_3640;
	uint32 unk_3644;
	HwDataShared1 hws1;
	uint16 unk_hws2[0x10];
	HwDataShared2 hws2;
	uint32 unk_3c00;
	uint32 unk_3c04;
	HwDataShared3 hws3;
	uint8 unk_3c58[0x3c];
	uint32 unk_3c94;
	agx_u64 unk_3c98;
	agx_u64 unk_3ca0;
	agx_u64 unk_3ca8;
	agx_u64 unk_3cb0;
	agx_u64 ts_last_idle;
	agx_u64 ts_last_poweron;
	agx_u64 ts_last_poweroff;
	agx_u64 unk_3cd0;
	agx_u64 unk_3cd8;
	uint32 unk_3ce0_0;
	uint32 unk_3ce0;
	uint32 unk_3ce4;
	uint32 unk_3ce8;
	uint32 unk_3cec;
	uint32 unk_3cf0;
	agx_f32 core_leak_coef[8];
	agx_f32 sram_leak_coef[8];
	AuxLeakCoef aux_leak_coef;
	uint8 unk_3d34_0[0x18];
	uint8 unk_3d34[0x38];
};

struct IOMapping {
	agx_u64 phys_addr;
	agx_u64 virt_addr;
	uint32 total_size;
	uint32 element_size;
	agx_u64 readwrite;
};

struct HwDataBAuxPStates {
	uint32 cs_max_pstate;
	uint32 cs_frequencies[0x10];
	uint32 cs_voltages[0x10][2];
	uint32 cs_voltages_sram[0x10][2];
	uint32 cs_unkpad;
	uint32 afr_max_pstate;
	uint32 afr_frequencies[8];
	uint32 afr_voltages[8][2];
	uint32 afr_voltages_sram[8][2];
	uint32 afr_unkpad;
};

struct HwDataB {
	agx_u64 unk_8;
	agx_u64 unk_18;
	agx_u64 unk_20;
	agx_u64 unk_28;
	agx_u64 unk_30;
	agx_u64 timestamp_area_base;
	uint8 pad_40[0x20];
	int16 yuv_matrices[0x3f][3][4];
	uint8 pad_1c8[8];
	IOMapping io_mappings[0x19];
	agx_u64 sgx_sram_ptr;
	uint32 chip_id;
	uint32 unk_454;
	uint32 unk_458;
	uint32 unk_45c;
	uint32 unk_460;
	uint32 unk_464;
	uint32 unk_468;
	uint32 unk_46c;
	uint32 unk_470;
	uint32 unk_474;
	uint32 unk_478;
	uint32 unk_47c;
	uint32 unk_480;
	uint32 unk_484;
	uint32 unk_488;
	uint32 unk_48c;
	uint32 base_clock_khz;
	uint32 power_sample_period;
	uint8 pad_498[4];
	uint32 unk_49c;
	uint32 unk_4a0;
	uint32 unk_4a4;
	uint8 pad_4a8[4];
	uint32 unk_4ac;
	uint8 pad_4b0[8];
	uint32 unk_4b8;
	uint8 unk_4bc[4];
	uint32 unk_4c0;
	uint32 unk_4c4;
	uint32 unk_4c8;
	uint32 unk_4cc;
	uint32 unk_4d0;
	uint32 unk_4d4;
	uint8 unk_4d8[4];
	uint32 unk_4dc;
	agx_u64 unk_4e0;
	uint32 unk_4e8;
	uint32 unk_4ec;
	uint32 unk_4f0;
	uint32 unk_4f4;
	uint32 unk_4f8;
	uint32 unk_4fc;
	uint32 unk_500;
	uint32 unk_504_0;
	uint32 unk_504;
	uint32 unk_508;
	uint32 unk_50c;
	uint32 unk_510;
	uint32 unk_514;
	uint32 unk_518;
	uint32 unk_51c;
	uint32 unk_520;
	uint32 unk_524;
	uint32 unk_528;
	uint32 unk_52c;
	uint32 unk_530;
	uint32 unk_534_0;
	uint32 unk_534;
	uint32 unk_538;
	uint32 num_frags;
	uint32 unk_540;
	uint32 unk_544;
	uint32 unk_548;
	uint32 unk_54c;
	uint32 unk_550;
	uint32 unk_554;
	agx_u64 uat_ttb_base;
	uint32 gpu_core_id;
	uint32 gpu_rev_id;
	uint32 num_cores;
	uint32 max_pstate;
	uint32 frequencies[0x10];
	uint32 voltages[0x10][8];
	uint32 voltages_sram[0x10][8];
	uint8 unk_9f4_0[0x40];
	agx_f32 sram_k[0x10];
	uint32 unk_9f4[0x10];
	uint32 rel_max_powers[0x10];
	uint32 rel_boost_freqs[0x10];
	uint32 unk_arr_0[0x20];
	HwDataBAuxPStates aux_ps;
	uint8 pad_ac4_0[0x44c];
	uint8 pad_ac4[8];
	uint32 unk_acc;
	uint32 unk_ad0;
	uint8 pad_ad4[0x10];
	uint32 unk_ae4[4];
	uint8 pad_af4[4];
	uint32 unk_af8;
	uint8 pad_afc[8];
	uint32 unk_b04;
	uint32 unk_b08;
	uint32 unk_b0c;
	uint32 unk_b10;
	agx_u64 timer_offset;
	uint32 unk_b1c;
	uint32 unk_b20;
	uint32 unk_b24;
	uint32 unk_b28;
	uint32 unk_b2c;
	uint32 unk_b30;
	uint32 unk_b34;
	uint32 unk_b38_0;
	uint32 unk_b38_4;
	uint32 unk_b38_8;
	uint32 unk_b38[0xc];
	uint32 unk_b68;
	uint8 unk_b6c[0xd0];
	uint8 unk_c3c_8[0x10];
	uint8 unk_c3c_18[0x20];
	uint32 unk_c3c;
};

struct GpuStatsVtx {
	uint8 opaque[0x3000];
} __attribute__((packed));

struct GpuStatsFrag {
	uint8 unk1[0x100];
	int32 cur_stamp_id;
	uint8 unk2[0x14];
	int32 unk_id;
	uint8 unk3[0x1000];
};

struct GpuGlobalStatsVtx {
	uint32 total_cmds;
	GpuStatsVtx stats;
};

struct GpuGlobalStatsFrag {
	uint32 total_cmds;
	uint32 unk_4;
	GpuStatsFrag stats;
};

struct GpuStatsComp {
	uint8 opaque[0x3000];
};

struct RuntimeScratch {
	uint8 unk_280[0x6800];
	uint32 unk_6a80;
	uint32 gpu_idle;
	uint8 unkpad_6a88[0x14];
	uint32 unk_6a9c;
	uint32 unk_ctr0;
	uint32 unk_ctr1;
	uint32 unk_6aa8;
	uint32 unk_6aac;
	uint32 unk_ctr2;
	uint32 unk_6ab4;
	uint32 unk_6ab8;
	uint32 unk_6abc;
	uint32 unk_6ac0;
	uint32 unk_6ac4;
	uint32 unk_ctr3;
	uint32 unk_6acc;
	uint32 unk_6ad0;
	uint32 unk_6ad4;
	uint32 unk_6ad8;
	uint32 unk_6adc;
	uint32 unk_6ae0;
	uint32 unk_6ae4;
	uint32 unk_6ae8;
	uint32 unk_6aec;
	uint32 unk_6af0;
	uint32 unk_ctr4;
	uint32 unk_ctr5;
	uint32 unk_6afc;
	uint8 pad_6b00[0x38];
	uint32 unk_6b38;
	uint8 pad_6b3c[0x84];
};

struct RuntimePointers {
	PipeChannels pipes[4];
	ChannelRing device_control;
	ChannelRing event;
	ChannelRing fw_log;
	ChannelRing ktrace;
	ChannelRing stats;
	uint8 __pad0[0x50];
	agx_u64 unk_160;
	agx_u64 unk_168;
	agx_gpu_pointer stats_vtx;
	agx_gpu_pointer stats_frag;
	agx_gpu_pointer stats_comp;
	agx_gpu_pointer hwdata_a;
	agx_gpu_pointer unkptr_190;
	agx_gpu_pointer unkptr_198;
	agx_gpu_pointer hwdata_b;
	agx_gpu_pointer hwdata_b_2;
	agx_gpu_pointer fwlog_buf;
	agx_gpu_pointer unkptr_1b8;
	agx_gpu_pointer unkptr_1c0;
	agx_gpu_pointer unkptr_1c8;
	uint32 unk_1d0;
	uint32 unk_1d4;
	uint8 unk_1d8[0x3c];
	agx_u64 buffer_mgr_ctl_gpu_addr;
	agx_u64 buffer_mgr_ctl_fw_addr;
	uint8 __pad1[0x5c];
	RuntimeScratch gpu_scratch;
};

struct PendingStamp {
	uint32 info;
	uint32 wait_value;
};

struct FaultInfo {
	uint32 unk_0;
	uint32 unk_4;
	uint32 queue_uuid;
	uint32 unk_c;
	uint32 unk_10;
	uint32 unk_14;
} __attribute__((packed));

struct PowerZoneGlobal {
	uint32 target;
	uint32 target_off;
	uint32 filter_tc;
};

struct Globals {
	uint32 ktrace_enable;
	uint8 unk_4[0x20];
	uint32 unk_24_0;
	uint32 unk_24;
	uint32 debug;
	uint32 unk_28_4;
	uint32 unk_28;
	uint32 unk_2c_0;
	uint32 unk_2c;
	uint32 unk_30;
	uint32 unk_34;
	uint8 unk_38[0x1c];
	uint16 unk_54;
	uint16 unk_56;
	uint16 unk_58;
	agx_u32 unk_5a;
	agx_u32 unk_5e;
	agx_u32 unk_62;
	uint8 unk_66_0[0xc];
	agx_u32 unk_66;
	uint8 unk_6a[0x16];
	uint8 unk_80[0xf80];
	uint8 unk_1000[0x7000];
	uint8 unk_8000[0x900];
	uint8 unk_8900_pad2[0x54];
	uint32 unk_8900;
	uint32 pending_submissions;
	uint32 max_power;
	uint32 max_pstate_scaled;
	uint32 max_pstate_scaled_2;
	uint32 unk_8914;
	uint32 unk_8918;
	uint32 max_pstate_scaled_3;
	uint32 unk_8920;
	uint32 power_zone_count;
	uint32 avg_power_filter_tc_periods;
	agx_f32 avg_power_ki_dt;
	agx_f32 avg_power_kp;
	uint32 avg_power_min_duty_cycle;
	uint32 avg_power_target_filter_tc;
	PowerZoneGlobal power_zones[5];
	uint8 unk_8978[0x44];
	uint8 unk_89bc_0[0x3c];
	uint32 unk_89bc;
	uint32 fast_die0_release_temp;
	int32 unk_89c4;
	uint32 fast_die0_prop_tgt_delta;
	agx_f32 fast_die0_kp;
	agx_f32 fast_die0_ki_dt;
	uint8 unk_89d4[0xc];
	uint32 unk_89e0;
	uint32 max_power_2;
	agx_f32 ppm_kp;
	agx_f32 ppm_ki_dt;
	uint32 unk_89f0;
	uint8 unk_89f4_0[8];
	uint32 unk_89f4_8;
	uint8 unk_89f4_c[0x50];
	uint8 unk_89f4_5c[0xc];
	uint32 unk_89f4;
	HwDataShared1 hws1;
	HwDataShared2 hws2;
	uint32 idle_off_standby_timer;
	agx_f32 unk_hws2_4[8];
	uint32 unk_hws2_24;
	uint32 unk_hws2_28;
	HwDataShared3 hws3;
	uint8 unk_9004[8];
	uint32 unk_900c;
	uint32 unk_9010_0;
	uint8 unk_9010_4[0x14];
	uint8 unk_9010[0x2c];
	uint32 unk_903c;
	uint8 unk_9040[0xc0];
	uint8 unk_9100[0x6f00];
	uint8 unk_10000[0xe50];
	uint32 unk_10e50;
	uint8 unk_10e54[0x2c];
	uint8 unk_x_pad[4];
	uint32 fault_control;
	uint32 do_init;
	uint8 unk_10e88[0x188];
	agx_u64 idle_ts;
	agx_u64 idle_unk;
	uint32 progress_check_interval_3d;
	uint32 progress_check_interval_ta;
	uint32 progress_check_interval_cl;
	uint32 unk_1102c_0;
	uint32 unk_1102c_4;
	uint32 unk_1102c_8;
	uint32 unk_1102c_c;
	uint32 unk_1102c_10;
	uint32 unk_1102c;
	uint32 idle_off_delay_ms;
	uint32 fender_idle_off_delay_ms;
	uint32 fw_early_wake_timeout_ms;
	PendingStamp pending_stamps[0x100];
	uint8 ps_pad_0[8];
	uint8 unkpad_ps[0x78];
	uint32 unk_117bc;
	FaultInfo fault_info;
	uint32 counter;
	uint32 unk_118dc;
	uint8 unk_118e0_0[0x9c];
	uint8 unk_118e0_9c_x[8];
	uint32 cl_context_switch_timeout_ms;
	uint32 cl_kill_timeout_ms;
	uint32 cdm_context_store_latency_threshold;
	uint32 unk_118e8;
	uint8 unk_118ec[0x400];
	uint8 unk_11cec[0x54];
	uint8 unk_11d40[0x19c];
	uint32 unk_11edc;
	uint8 unk_11ee0[0x1c];
	uint32 unk_11efc;
	uint8 unk_11f00[0x280];
};

struct UatLevelInfo {
	uint8 unk_3;
	uint8 unk_1;
	uint8 unk_2;
	uint8 index_shift;
	uint16 num_entries;
	uint16 unk_4;
	agx_u64 unk_8;
	agx_u64 unk_10;
	agx_u64 index_mask;
} __attribute__((packed));

struct InitData {
	uint16 ver_info[4];
	agx_gpu_pointer unk_buf;
	uint32 unk_8;
	uint32 unk_c;
	agx_gpu_pointer runtime_pointers;
	agx_gpu_pointer globals;
	agx_gpu_pointer fw_status;
	uint16 uat_page_size;
	uint8 uat_page_bits;
	uint8 uat_num_levels;
	UatLevelInfo uat_level_info[3];
	uint8 __pad0[0x14];
	uint32 host_mapped_fw_allocations;
	uint32 unk_ac;
	uint32 unk_b0;
	uint32 unk_b4;
	uint32 unk_b8;
};


//	#pragma mark - channels (fw/channels.rs)


struct ChannelState {
	uint32 read_ptr;
	uint8 __pad0[0x1c];
	uint32 write_ptr;
	uint8 __pad1[0xc];
};

struct FwCtlChannelState {
	uint32 read_ptr;
	uint8 __pad0[0xc];
	uint32 write_ptr;
	uint8 __pad1[0xc];
};

struct FwCtlMsg {
	agx_u64 addr;
	uint32 unk_8;
	uint32 slot;
	uint16 page_count;
	uint16 unk_12;
};

struct RawFwLogMsg {
	uint32 msg_type;
	uint32 __pad0;
	agx_u64 msg_index;
	uint8 __pad1[0x28];
};

struct RawFwLogPayloadMsg {
	uint32 msg_type;
	uint32 seq_no;
	agx_u64 timestamp;
	uint8 msg[0xc8];
};

struct RawKTraceMsg {
	uint32 msg_type;
	agx_u64 timestamp;
	agx_u64 args[4];
	uint8 code;
	uint8 channel;
	uint8 __pad[1];
	uint8 thread;
	agx_u64 unk_flag;
};


// A work queue's run request on a pipe channel (the Rust driver's
// RunWorkQueueMsg for G13).
struct PipeMsg {
	uint32	pipe_type;
	agx_gpu_pointer work_queue;
	uint32	wptr;
	uint32	event_slot;
	uint8	is_new;
	uint8	__pad[0x1b];
};

enum {
	AGX_PIPE_VERTEX		= 0,
	AGX_PIPE_FRAGMENT	= 1,
	AGX_PIPE_COMPUTE	= 2,
};

// Device control: a type and 0x2c bytes (the Rust driver's
// DeviceControlMsg, a repr(C, u32) enum: the discriminant is the type).
#define AGX_DEVICE_CONTROL_SIZE		0x2c

enum {
	AGX_DC_GROW_TVB_ACK			= 0x0e,
	AGX_DC_RECOVER_CHANNEL		= 0x0f,
	AGX_DC_IDLE_POWER_OFF		= 0x10,
	AGX_DC_DESTROY_CONTEXT		= 0x18,
	AGX_DC_INITIALIZE			= 0x1a,
		// "update RegionC": the first command after the init message
	AGX_DC_UPDATE_IDLE_TS		= 0x23,
		// m1n1's model (DC_UpdateIdleTS, the same type for every
		// version); not in the Rust driver
};

struct DeviceControlDestroyContext {
	uint32	unk_4;
	uint8	ctx_23;
	agx_u32	unk_c;
	agx_u32	unk_10;
	uint8	ctx_0;
	uint8	ctx_1;
	uint8	ctx_4;
	agx_gpu_pointer gpu_context;
	uint8	__pad2[AGX_DEVICE_CONTROL_SIZE - 0x18];
};

struct DeviceControlGrowTVBAck {
	uint32	unk_4;
	uint32	buffer_slot;
	uint32	vm_slot;
	uint32	counter;
	uint32	subpipe;
	agx_u64	halt_count;
	uint8	__pad[AGX_DEVICE_CONTROL_SIZE - 0x1c];
};

struct DeviceControlMsg {
	uint32	type;
	union {
		uint8	raw[AGX_DEVICE_CONTROL_SIZE];
		DeviceControlDestroyContext destroy_context;
		DeviceControlGrowTVBAck grow_tvb_ack;
	};
};

// The firmware's events (EventMsg): a type and 0x34 bytes.
#define AGX_EVENT_SIZE	0x34

enum {
	AGX_EVENT_FAULT			= 0,
	AGX_EVENT_FLAG			= 1,
	AGX_EVENT_TIMEOUT		= 4,
	AGX_EVENT_GROW_TVB		= 7,
	AGX_EVENT_CHANNEL_ERROR	= 8,
};

struct EventMsg {
	uint32	type;
	union {
		uint8	raw[AGX_EVENT_SIZE];
		struct {
			uint32	firing[4];
			uint16	unk_14;
		} flag;
		struct {
			uint32	counter;
			uint32	unk_8;
			int32	event_slot;
		} timeout;
		struct {
			uint32	vm_slot;
			uint32	buffer_slot;
			uint32	counter;
		} grow_tvb;
		struct {
			uint32	error_type;
			uint32	pipe_type;
			uint32	event_slot;
			uint32	event_value;
		} channel_error;
	};
};

// The firmware's statistics (StatsMsg): a type and 0x3c bytes.
#define AGX_STATS_SIZE	0x3c

enum {
	AGX_STATS_POWER			= 0x00,
	AGX_STATS_POWER_ON		= 0x02,
	AGX_STATS_POWER_OFF		= 0x03,
	AGX_STATS_UTILIZATION	= 0x04,
	AGX_STATS_AVG_POWER		= 0x09,
	AGX_STATS_TEMPERATURE	= 0x0a,
	AGX_STATS_POWER_STATE	= 0x0b,
	AGX_STATS_FW_BUSY		= 0x0c,
	AGX_STATS_PSTATE		= 0x0d,
	AGX_STATS_TEMP_SENSOR	= 0x0e,
};

struct StatsMsg {
	uint32	type;
	union {
		uint8	raw[AGX_STATS_SIZE];
		struct {
			uint8	__pad[0x18];
			agx_u64	power;
		} power;
		struct {
			agx_u64	off_time;
		} power_on;
		struct {
			agx_u64	on_time;
		} power_off;
		struct {
			agx_u64	timestamp;
			uint32	util1;
			uint32	util2;
			uint32	util3;
			uint32	util4;
		} utilization;
		struct {
			agx_u64	active_cs;
			uint32	unk2;
			uint32	unk3;
			uint32	unk4;
			uint32	avg_power;
		} avg_power;
		struct {
			agx_u64	timestamp;
			agx_u64	last_busy_ts;
			uint32	active;
			uint32	poweroff;
			uint32	unk1;
			uint32	pstate;
			uint32	unk2;
			uint32	unk3;
		} power_state;
		struct {
			agx_u64	timestamp;
			uint32	busy;
		} fw_busy;
	};
};

// The firmware log: 6 rings (levels 0 to 5) of RawFwLogMsg, each naming an
// entry of its level's part of a payload buffer (0x100 entries a level).
#define AGX_FWLOG_LEVELS		6
#define AGX_FWLOG_RING_SIZE		0x100
#define AGX_FWLOG_BUFFER_SIZE	0x100

//	#pragma mark - work submission (fw/event.rs, job.rs, workqueue.rs,
//	buffer.rs, vertex.rs, fragment.rs, microseq.rs)


struct LinkedListHead {
	agx_gpu_pointer prev;
	agx_gpu_pointer next;
};

struct NotifierList {
	LinkedListHead list_head;
	agx_u64 unkptr_10;
};

struct NotifierState {
	uint32 unk_14;
	agx_u64 unk_18;
	uint32 unk_20;
	uint32 vm_slot;
	uint32 has_vtx;
	agx_u64 pstamp_vtx[4];
	uint32 has_frag;
	agx_u64 pstamp_frag[4];
	uint32 has_comp;
	agx_u64 pstamp_comp[4];
	uint32 in_list;
	LinkedListHead list_head;
	uint8 unk_buf[8];
};

struct Notifier {
	agx_gpu_pointer threshold;
	uint32 generation;
	uint32 cur_count;
	uint32 unk_10;
	NotifierState state;
};

struct JobMeta {
	uint16 unk_0;
	uint8 unk_2;
	uint8 no_preemption;
	agx_gpu_pointer stamp;
	agx_gpu_pointer fw_stamp;
	uint32 stamp_value;
	uint32 stamp_slot;
	uint32 evctl_index;
	uint32 flush_stamps;
	uint32 uuid;
	uint32 event_seq;
};

struct EncoderParams {
	uint32 unk_8;
	uint32 sync_grow;
	uint32 unk_10;
	uint32 encoder_id;
	uint32 unk_18;
	uint32 unk_mask;
	agx_u64 sampler_array;
	uint32 sampler_count;
	uint32 sampler_max;
};

struct JobTimestamps {
	uint64 start;
	uint64 end;
};

struct RenderTimestamps {
	JobTimestamps vtx;
	JobTimestamps frag;
};

struct TimestampPointers {
	agx_gpu_pointer start_addr;
	agx_gpu_pointer end_addr;
};

// A work queue's priority (fw/workqueue.rs, Priority, a tuple struct)
struct Priority {
	uint32 p0;
	uint32 p1;
	agx_u64 p2;
	uint32 p3;
	uint32 p4;
	uint32 p5;
};

struct Barrier {
	uint32 tag;
	agx_gpu_pointer wait_stamp;
	uint32 wait_value;
	uint32 wait_slot;
	uint32 stamp_self;
	uint32 uuid;
	uint32 external_barrier;
	uint32 internal_barrier_type;
	uint8 padding[0x1c];
};

struct GpuContextData {
	uint8 unk_0;
	uint8 unk_1;
	uint8 unk_2[2];
	uint8 unk_4;
	uint8 unk_5;
	uint8 unk_6[0x18];
	uint8 unk_1e;
	uint8 unk_1f;
	uint8 unk_20[3];
	uint8 unk_23;
	uint8 unk_24[0x1c];
};

struct RingState {
	uint32 gpu_doneptr;
	uint8 __pad0[0xc];
	uint32 unk_10;
	uint8 __pad1[0xc];
	uint32 unk_20;
	uint8 __pad2[0xc];
	uint32 gpu_rptr;
	uint8 __pad3[0xc];
	uint32 cpu_wptr;
	uint8 __pad4[0xc];
	uint32 rb_size;
	uint8 __pad5[0xc];
	uint32 cpu_freeptr;
	uint8 __pad6[0xc];
};

struct QueueInfo {
	agx_gpu_pointer state;
	agx_gpu_pointer ring;
	agx_gpu_pointer notifier_list;
	agx_gpu_pointer gpu_buf;
	uint32 gpu_rptr1;
	uint32 gpu_rptr2;
	uint32 gpu_rptr3;
	int32 event_id;
	Priority priority;
	int32 unk_4c;
	uint32 uuid;
	int32 unk_54;
	agx_u64 unk_58;
	uint32 busy;
	uint8 __pad[0x20];
	uint32 unk_84_0;
	uint32 unk_84_state;
	uint32 error_count;
	uint32 unk_8c;
	uint32 unk_90;
	uint32 unk_94;
	uint32 pending;
	uint32 unk_9c;
	agx_gpu_pointer gpu_context;
	agx_u64 unk_a8;
	uint32 unk_b0;
};

struct BufferBlockControl {
	uint32 total;
	uint32 wptr;
	uint32 unk;
	uint8 pad[0x34];
};

struct BufferCounter {
	uint32 count;
	uint8 __pad[0x3c];
};

struct BufferStats {
	uint32 max_pages;
	uint32 max_b;
	uint32 overflow_count;
	uint32 gpu_c;
	uint8 __pad0[0x10];
	uint32 reset;
	uint8 __pad1[0x1c];
};

struct BufferInfo {
	uint32 gpu_counter;
	uint32 unk_4;
	int32 last_id;
	int32 cur_id;
	uint32 unk_10;
	uint32 gpu_counter2;
	uint32 unk_18;
	agx_gpu_pointer page_list;
	uint32 page_list_size;
	uint32 page_count;
	uint32 max_blocks;
	uint32 block_count;
	uint32 unk_38;
	agx_gpu_pointer block_list;
	agx_gpu_pointer block_ctl;
	uint32 last_page;
	uint32 gpu_page_ptr1;
	uint32 gpu_page_ptr2;
	uint32 unk_58;
	uint32 block_size;
	agx_u64 unk_60;
	agx_gpu_pointer counter;
	uint32 unk_70;
	uint32 unk_74;
	uint32 unk_78;
	uint32 unk_7c;
	uint32 unk_80;
	uint32 max_pages;
	uint32 max_pages_nomemless;
	uint32 unk_8c;
	uint8 unk_90[0x30];
};

struct Scene {
	uint32 pass_page_count;
	uint32 unk_4;
	agx_u64 unk_8;
	agx_u64 unk_10;
	agx_gpu_pointer user_buffer;
	uint32 unk_20;
	agx_u64 unk_28;
	agx_gpu_pointer stats;
	uint32 total_page_count;
	agx_u64 unk_30;
	agx_u64 unk_38;
};

struct InitBuffer {
	uint32 tag;
	uint32 vm_slot;
	uint32 buffer_slot;
	uint32 unk_c;
	uint32 block_count;
	agx_gpu_pointer buffer;
	uint32 stamp_value;
};

struct TilingParameters {
	uint32 rgn_size;
	uint32 unk_4;
	uint32 ppp_ctrl;
	uint16 x_max;
	uint16 y_max;
	uint32 te_screen;
	uint32 te_mtile1;
	uint32 te_mtile2;
	uint32 tiles_per_mtile;
	uint32 tpc_stride;
	uint32 unk_24;
	uint32 unk_28;
	uint32 helper_cfg;
	uint8 __pad[0x70];
};

struct VertexJobParameters1 {
	agx_u64 unk_0;
	agx_f32 unk_8;
	agx_f32 unk_c;
	agx_gpu_pointer tvb_tilemap;
	agx_gpu_pointer tvb_cluster_tilemaps;
	agx_gpu_pointer tpc;
	agx_gpu_pointer tvb_heapmeta;
	agx_u64 iogpu_unk_54;
	agx_u64 iogpu_unk_56;
	agx_gpu_pointer tvb_cluster_meta1;
	uint32 utile_config;
	uint32 unk_4c;
	agx_u64 ppp_multisamplectl;
	agx_gpu_pointer tvb_layermeta;
	agx_gpu_pointer tvb_cluster_layermeta;
	uint32 core_mask[2];
	agx_gpu_pointer preempt_buf1;
	agx_gpu_pointer preempt_buf2;
	agx_u64 unk_80;
	agx_gpu_pointer preempt_buf3;
	agx_u64 vdm_ctrl_stream_base;
	agx_gpu_pointer tvb_cluster_meta2;
	agx_gpu_pointer tvb_cluster_meta3;
	uint32 tiling_control;
	uint32 unk_ac;
	agx_u64 unk_b0[6];
	agx_u64 usc_exec_base_ta;
	agx_gpu_pointer tvb_cluster_meta4;
	agx_u64 unk_f0;
	agx_u64 unk_f8;
	uint32 helper_program;
	uint32 unk_104;
	agx_u64 helper_arg;
	agx_u64 unk_110;
	uint32 unk_118;
	uint8 __pad[0x268];
};

struct VertexJobParameters2 {
	uint32 unk_480[4];
	agx_u64 unk_498;
	uint32 unk_4a0;
	agx_gpu_pointer preempt_buf1;
	uint32 unk_4ac;
	agx_u64 unk_4b0;
	uint32 unk_4b8;
	agx_u64 unk_4bc;
	uint8 unk_4c4_padding[0x48];
	uint32 unk_50c;
	agx_u64 unk_510;
	agx_u64 unk_518;
	agx_u64 unk_520;
};

struct RunVertex {
	uint32 tag;
	agx_u64 counter;
	uint32 vm_slot;
	uint32 unk_8;
	agx_gpu_pointer notifier;
	uint32 buffer_slot;
	uint32 unk_1c;
	agx_gpu_pointer buffer;
	agx_gpu_pointer scene;
	agx_gpu_pointer unk_buffer_buf;
	uint32 unk_34;
	VertexJobParameters1 job_params1;
	TilingParameters tiling_params;
	agx_gpu_pointer tpc;
	agx_u64 tpc_size;
	agx_gpu_pointer microsequence;
	uint32 microsequence_size;
	uint32 fragment_stamp_slot;
	uint32 fragment_stamp_value;
	uint32 unk_pointee;
	uint32 unk_pad;
	VertexJobParameters2 job_params2;
	EncoderParams encoder_params;
	uint32 unk_55c;
	uint32 unk_560;
	uint32 sync_grow;
	uint32 unk_568;
	uint32 uses_scratch;
	JobMeta meta;
	uint32 unk_after_meta;
	agx_u64 unk_buf_0;
	agx_u64 unk_buf_8;
	agx_u64 unk_buf_10;
	agx_u64 command_time;
	TimestampPointers timestamp_pointers;
	TimestampPointers user_timestamp_pointers;
	uint8 client_sequence;
	uint8 pad_5d5[3];
	uint32 unk_5d8;
	uint8 unk_5dc;
	agx_u64 unk_ts;
	uint8 unk_5dd_8[0x1b];
};

struct BackgroundProgram {
	agx_u64 rsrc_spec;
	agx_u64 address;
};

struct EotProgram {
	agx_u64 unk_0;
	uint32 unk_8;
	uint32 rsrc_spec;
	uint32 unk_10;
	uint32 address;
	uint32 unk_18;
	uint32 unk_1c_padding;
};

struct ArrayAddr {
	agx_u64 ptr;
	agx_u64 unk_padding;
};

struct AuxFBInfo {
	uint32 isp_ctl;
	uint32 unk2;
	uint32 width;
	uint32 height;
	agx_u64 unk3;
};

struct FragmentJobParameters1 {
	uint32 utile_config;
	uint32 unk_4;
	BackgroundProgram bg;
	agx_u64 ppp_multisamplectl;
	agx_u64 isp_scissor_base;
	agx_u64 isp_dbias_base;
	AuxFBInfo aux_fb_info;
	agx_u64 isp_zls_pixels;
	agx_u64 isp_oclqry_base;
	agx_u64 zls_ctrl;
	agx_u64 z_load;
	agx_u64 z_store;
	agx_u64 s_load;
	agx_u64 s_store;
	agx_u64 z_load_stride;
	agx_u64 z_store_stride;
	agx_u64 s_load_stride;
	agx_u64 s_store_stride;
	agx_u64 z_load_comp;
	agx_u64 z_load_comp_stride;
	agx_u64 z_store_comp;
	agx_u64 z_store_comp_stride;
	agx_u64 s_load_comp;
	agx_u64 s_load_comp_stride;
	agx_u64 s_store_comp;
	agx_u64 s_store_comp_stride;
	agx_gpu_pointer tvb_tilemap;
	agx_gpu_pointer tvb_layermeta;
	agx_u64 mtile_stride_dwords;
	agx_gpu_pointer tvb_heapmeta;
	agx_u64 tile_config;
	agx_gpu_pointer aux_fb;
	agx_u64 unk_108[6];
	agx_u64 usc_exec_base_isp;
	agx_u64 unk_140;
	uint32 helper_program;
	uint32 unk_14c;
	agx_u64 helper_arg;
	agx_u64 unk_158;
	agx_u64 unk_160;
	uint8 __pad[0x1d8];
};

struct FragmentJobParameters2 {
	uint32 eot_rsrc_spec;
	uint32 eot_usc;
	uint32 unk_8;
	uint32 unk_c;
	agx_f32 isp_merge_upper_x;
	agx_f32 isp_merge_upper_y;
	agx_u64 unk_18;
	uint16 utiles_per_mtile_y;
	uint16 utiles_per_mtile_x;
	uint32 unk_24;
	uint32 tile_counts;
	uint32 tib_blocks;
	uint32 isp_bgobjdepth;
	uint32 isp_bgobjvals;
	uint32 unk_38;
	uint32 unk_3c;
	uint32 helper_cfg;
	uint8 __pad[0xac];
};

struct FragmentJobParameters3 {
	ArrayAddr isp_dbias_base;
	ArrayAddr isp_scissor_base;
	agx_u64 isp_oclqry_base;
	agx_u64 unk_118;
	agx_u64 unk_120[0x25];
	BackgroundProgram unk_partial_bg;
	agx_u64 unk_258;
	agx_u64 unk_260;
	agx_u64 unk_268;
	agx_u64 unk_270;
	BackgroundProgram partial_bg;
	agx_u64 zls_ctrl;
	agx_u64 unk_290;
	agx_u64 z_load;
	agx_u64 z_partial_stride;
	agx_u64 z_partial_comp_stride;
	agx_u64 z_store;
	agx_u64 z_partial;
	agx_u64 z_partial_comp;
	agx_u64 s_load;
	agx_u64 s_partial_stride;
	agx_u64 s_partial_comp_stride;
	agx_u64 s_store;
	agx_u64 s_partial;
	agx_u64 s_partial_comp;
	agx_u64 unk_2f8[2];
	uint32 tib_blocks;
	uint32 unk_30c;
	AuxFBInfo aux_fb_info;
	agx_u64 tile_config;
	uint8 unk_328_padding[8];
	EotProgram unk_partial_eot;
	EotProgram partial_eot;
	uint32 isp_bgobjdepth;
	uint32 isp_bgobjvals;
	uint32 sample_size;
	uint32 unk_37c;
	agx_u64 unk_380;
	agx_u64 unk_388;
	agx_u64 unk_390_0;
	agx_u64 isp_zls_pixels;
};

struct RunFragment {
	uint32 tag;
	agx_u64 counter;
	uint32 vm_slot;
	uint32 unk_8;
	agx_gpu_pointer microsequence;
	uint32 microsequence_size;
	agx_gpu_pointer notifier;
	agx_gpu_pointer buffer;
	agx_gpu_pointer scene;
	agx_gpu_pointer unk_buffer_buf;
	agx_gpu_pointer tvb_tilemap;
	agx_u64 ppp_multisamplectl;
	uint32 samples;
	uint16 tiles_per_mtile_y;
	uint16 tiles_per_mtile_x;
	agx_u64 unk_50;
	agx_u64 unk_58;
	agx_f32 isp_merge_upper_x;
	agx_f32 isp_merge_upper_y;
	agx_u64 unk_68;
	agx_u64 tile_count;
	FragmentJobParameters1 job_params1;
	FragmentJobParameters2 job_params2;
	FragmentJobParameters3 job_params3;
	uint32 unk_758_flag;
	uint32 unk_75c_flag;
	uint8 unk_buf[0x110];
	uint32 busy_flag;
	uint32 tvb_overflow_count;
	uint32 unk_878;
	EncoderParams encoder_params;
	uint32 process_empty_tiles;
	uint32 no_clear_pipeline_textures;
	uint32 msaa_zs;
	uint32 unk_pointee;
	uint32 unk_v13_3;
	JobMeta meta;
	uint32 unk_after_meta;
	agx_u64 unk_buf_0;
	agx_u64 unk_buf_8;
	agx_u64 unk_buf_10;
	agx_u64 command_time;
	TimestampPointers timestamp_pointers;
	TimestampPointers user_timestamp_pointers;
	uint8 client_sequence;
	uint8 pad_925[3];
	uint32 unk_928;
	uint8 unk_92c;
	agx_u64 unk_ts;
	uint8 unk_92d_8[0x1b];
};

struct Attachment {
	agx_u64 address;
	uint32 size;
	uint16 unk_c;
	uint16 unk_e;
};

struct Attachments {
	Attachment list[0x10];
	uint32 count;
};

struct TimestampOp {
	uint32 header;
	agx_gpu_pointer command_time;
	agx_gpu_pointer ts_pointers;
	agx_gpu_pointer update_ts;
	agx_gpu_pointer work_queue;
	agx_gpu_pointer user_ts_pointers;
	agx_gpu_pointer unk_ts;
	uint32 uuid;
	uint32 unk_30_padding;
};

struct StartVertex {
	uint32 header;
	agx_gpu_pointer tiling_params;
	agx_gpu_pointer job_params1;
	agx_gpu_pointer buffer;
	agx_gpu_pointer scene;
	agx_gpu_pointer stats;
	agx_gpu_pointer work_queue;
	uint32 vm_slot;
	uint32 unk_38;
	uint32 event_generation;
	uint32 buffer_slot;
	uint32 unk_44;
	agx_u64 event_seq;
	uint32 unk_50;
	agx_gpu_pointer unk_pointer;
	agx_gpu_pointer unk_job_buf;
	uint32 unk_64;
	uint32 unk_68;
	uint32 uuid;
	Attachments attachments;
	uint32 padding;
	agx_u64 counter;
	agx_gpu_pointer notifier_buf;
	uint32 unk_178;
};

struct FinalizeVertex {
	uint32 header;
	agx_gpu_pointer scene;
	agx_gpu_pointer buffer;
	agx_gpu_pointer stats;
	agx_gpu_pointer work_queue;
	uint32 vm_slot;
	uint32 unk_28;
	agx_gpu_pointer unk_pointer;
	uint32 unk_34;
	uint32 uuid;
	agx_gpu_pointer fw_stamp;
	uint32 stamp_value;
	agx_u64 unk_48;
	uint32 unk_50;
	uint32 unk_54;
	agx_u64 unk_58;
	uint32 unk_60;
	uint32 unk_64;
	uint32 unk_68;
	int32 restart_branch_offset;
	uint32 has_attachments;
	uint8 unk_74[0x10];
};

struct StartFragment {
	uint32 header;
	agx_gpu_pointer job_params2;
	agx_gpu_pointer job_params1;
	agx_gpu_pointer scene;
	agx_gpu_pointer stats;
	agx_gpu_pointer busy_flag;
	agx_gpu_pointer tvb_overflow_count;
	agx_gpu_pointer unk_pointer;
	agx_gpu_pointer work_queue;
	agx_gpu_pointer work_item;
	uint32 vm_slot;
	uint32 unk_50;
	uint32 event_generation;
	uint32 buffer_slot;
	uint32 sync_grow;
	agx_u64 event_seq;
	uint32 unk_68;
	agx_gpu_pointer unk_758_flag;
	agx_gpu_pointer unk_job_buf;
	agx_u64 unk_7c_0;
	uint32 unk_7c;
	uint32 unk_80;
	uint32 unk_84;
	uint32 uuid;
	Attachments attachments;
	uint32 padding;
	agx_u64 counter;
	agx_gpu_pointer notifier_buf;
};

struct FinalizeFragment {
	uint32 header;
	uint32 uuid;
	uint32 unk_8;
	agx_gpu_pointer fw_stamp;
	uint32 stamp_value;
	uint32 unk_18;
	agx_gpu_pointer scene;
	agx_gpu_pointer buffer;
	agx_u64 unk_2c;
	agx_gpu_pointer stats;
	agx_gpu_pointer unk_pointer;
	agx_gpu_pointer busy_flag;
	agx_gpu_pointer work_queue;
	agx_gpu_pointer work_item;
	uint32 vm_slot;
	uint32 unk_60;
	agx_gpu_pointer unk_758_flag;
	agx_u64 unk_6c_0;
	agx_u64 unk_6c;
	agx_u64 unk_74;
	agx_u64 unk_7c;
	agx_u64 unk_84;
	agx_u64 unk_8c;
	int32 restart_branch_offset;
	uint32 has_attachments;
	uint8 unk_9c[0x10];
};


// The compute command (fw/compute.rs; microseq.rs' StartCompute and
// FinalizeCompute), transcribed by test/rust2cpp.py like the rest; the
// Rust driver's raw JobParameters1/2 of compute.rs are named Compute* here.
// m1n1's model (WorkCommandCP, StartComputeCmd, FinalizeComputeCmd) puts
// the micro sequence's pointer at the same offset (0x1f0) and makes the
// two operations the same sizes (0x16c and 0x7c).

struct ComputeJobParameters1 {
	agx_gpu_pointer preempt_buf1;
	agx_u64 cdm_ctrl_stream_base;
	agx_gpu_pointer preempt_buf2;
	agx_gpu_pointer preempt_buf3;
	agx_gpu_pointer preempt_buf4;
	agx_gpu_pointer preempt_buf5;
	agx_u64 usc_exec_base_cp;
	agx_u64 unk_38;
	uint32 helper_program;
	uint32 unk_44;
	agx_u64 helper_arg;
	uint32 helper_cfg;
	uint32 unk_54;
	uint32 unk_58;
	uint32 unk_5c;
	uint32 iogpu_unk_40;
	uint8 __pad[0xfc];
};

struct ComputeJobParameters2 {
	uint32 unk_0_0;
	uint8 unk_0[0x24];
	agx_gpu_pointer preempt_buf1;
	agx_u64 cdm_ctrl_stream_end;
	uint8 unk_34[0x20];
	uint32 unk_g14x;
	uint32 unk_58;
};

struct RunCompute {
	uint32 tag;
	agx_u64 counter;
	uint32 unk_4;
	uint32 vm_slot;
	agx_gpu_pointer notifier;
	uint32 unk_pointee;
	uint8 __pad0[0x50];
	ComputeJobParameters1 job_params1;
	uint8 __pad1[0x20];
	agx_gpu_pointer microsequence;
	uint32 microsequence_size;
	ComputeJobParameters2 job_params2;
	EncoderParams encoder_params;
	JobMeta meta;
	agx_u64 command_time;
	TimestampPointers timestamp_pointers;
	TimestampPointers user_timestamp_pointers;
	uint8 client_sequence;
	uint8 pad_2d1[3];
	uint32 unk_2d4;
	uint8 unk_2d8;
	agx_u64 context_store_req;
	agx_u64 context_store_compl;
	uint8 unk_2e9[0x14];
	agx_u32 unk_flag;
	uint8 unk_pad[0x10];
};

struct StartCompute {
	uint32 header;
	agx_gpu_pointer unk_pointer;
	agx_gpu_pointer job_params1;
	agx_gpu_pointer stats;
	agx_gpu_pointer work_queue;
	uint32 vm_slot;
	uint32 unk_28;
	uint32 event_generation;
	agx_u64 event_seq;
	uint32 unk_38;
	agx_gpu_pointer job_params2;
	uint32 unk_44;
	uint32 uuid;
	Attachments attachments;
	uint32 padding;
	agx_gpu_pointer unk_flag;
	agx_u64 counter;
	agx_gpu_pointer notifier_buf;
};

struct FinalizeCompute {
	uint32 header;
	agx_gpu_pointer stats;
	agx_gpu_pointer work_queue;
	uint32 vm_slot;
	agx_gpu_pointer job_params2;
	uint32 unk_24;
	uint32 uuid;
	agx_gpu_pointer fw_stamp;
	uint32 stamp_value;
	uint32 unk_38;
	uint32 unk_3c;
	uint32 unk_40;
	uint32 unk_44;
	uint32 unk_48;
	uint32 unk_4c;
	uint32 unk_50;
	uint32 unk_54;
	uint32 unk_58;
	int32 restart_branch_offset;
	uint32 has_attachments;
	uint8 unk_64[0xd];
	agx_gpu_pointer unk_flag;
	uint8 unk_79[7];
};

static_assert(offsetof(RunCompute, microsequence) == 0x1f0, "RunCompute");
static_assert(sizeof(StartCompute) == 0x16c, "StartCompute");
static_assert(sizeof(FinalizeCompute) == 0x7c, "FinalizeCompute");
static_assert(offsetof(FinalizeCompute, restart_branch_offset) == 0x58,
	"FinalizeCompute");

// the work submission's sizes; the micro sequences' are what the Linux
// driver sends to this firmware (traced: 0x218 and 0x268 bytes)
static_assert(sizeof(RunVertex) == 0x608, "RunVertex");
static_assert(sizeof(RunFragment) == 0x96c, "RunFragment");
static_assert(sizeof(StartVertex) + 4 + sizeof(FinalizeVertex) + 4 == 0x218,
	"vertex micro sequence");
static_assert(sizeof(StartFragment) + 4 + sizeof(FinalizeFragment) + 4
	== 0x268, "fragment micro sequence");
static_assert(sizeof(Barrier) == 0x40, "Barrier");
static_assert(sizeof(TimestampOp) == 0x3c, "TimestampOp");
static_assert(sizeof(InitBuffer) == 0x20, "InitBuffer");
static_assert(sizeof(QueueInfo) == 0xb8, "QueueInfo");
static_assert(sizeof(RingState) == 0x70, "RingState");
static_assert(sizeof(Notifier) == 0xb0, "Notifier");
static_assert(sizeof(BufferInfo) == 0xbc, "BufferInfo");
static_assert(sizeof(Scene) == 0x48, "Scene");

// sizes the Rust driver asserts, for what m1n1's model has as register maps
static_assert(sizeof(ChannelRing) == 0x10, "ChannelRing");
static_assert(sizeof(ChannelState) == 0x30, "ChannelState");
static_assert(sizeof(FwCtlChannelState) == 0x20, "FwCtlChannelState");
static_assert(sizeof(RawFwLogMsg) == 0x38, "RawFwLogMsg");
static_assert(sizeof(DeviceControlMsg) == 4 + AGX_DEVICE_CONTROL_SIZE,
	"DeviceControlMsg");
static_assert(sizeof(EventMsg) == 4 + AGX_EVENT_SIZE, "EventMsg");
static_assert(sizeof(StatsMsg) == 4 + AGX_STATS_SIZE, "StatsMsg");


}	// namespace agx


#include "agx_fw_offsets_13_5.h"


#endif	// AGX_FW_13_5_H
