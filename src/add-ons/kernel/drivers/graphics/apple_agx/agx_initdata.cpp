/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The init data's three blobs for firmware 13.5 on the T8103, line by line
 * as the Asahi Linux driver builds them (initdata.rs: hwdata_a(),
 * hwdata_b(), globals(), hw_shared1/2/3(), t81xx_data(); hw/mod.rs:
 * PwrConfig::load(); hw/t8103.rs: the constants; regs.rs: get_gpu_id()),
 * github.com/AsahiLinux/linux commit 201be96df565, "GPL-2.0-only OR MIT",
 * used here under the MIT license (Copyright The Asahi Linux Contributors;
 * the full notice is in agx_fw_13_5.h). Every "#[ver(...)]" branch is the
 * one for V13_5 and G13.
 */


#include "agx_initdata.h"

#include <stdio.h>
#include <string.h>

extern "C" {
#include <libfdt.h>
}


namespace agx {


// hw/t8103.rs: io_mappings, in the firmware's slot order
const IOMappingConfig kT8103IOMappings[AGX_IO_MAPPING_SLOTS] = {
	{ 0x204d00000, 0x1c000, true, "Fender" },
	{ 0x20e100000, 0x4000, false, "AICTimer" },
	{ 0x23b104000, 0x4000, true, "AICSWInt" },
	{ 0x204000000, 0x20000, true, "RGX" },
	{ 0, 0, false, "UVD" },
	{ 0, 0, false, "unused" },
	{ 0, 0, false, "DisplayUnderrunWA" },
	{ 0x23b2e8000, 0x1000, false, "AnalogTempSensorControllerRegs" },
	{ 0x23bc00000, 0x1000, true, "PMPDoorbell" },
	{ 0x204d80000, 0x5000, true, "MetrologySensorRegs" },
	{ 0x204d61000, 0x1000, true, "GMGIFAFRegs" },
	{ 0x200000000, 0xd6400, true, "MCache registers" },
	{ 0, 0, false, "AICBankedRegisters" },
	{ 0x23b738000, 0x1000, true, "PMGRScratch" },
	{ 0, 0, false, "NIA Special agent idle register die 0" },
	{ 0, 0, false, "NIA Special agent idle register die 1" },
	{ 0, 0, false, "CRE registers" },
	{ 0, 0, false, "Streaming codec registers" },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
	{ 0, 0, false, NULL },
};

// hw/t8103.rs, the rest of what the builders read
static const int32 kShared1Table[] = { -1, 0x7282, 0x50ea, 0x370a, 0x25be,
	0x1c1f, 0x16fb, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static const uint32 kShared1A4 = 0xffff;
static const int32 kShared2Table[] = { 0x800, 0x1555, -1, -1, -1, -1, -1,
	-1, 0, 0 };
static const uint32 kShared2Unk508 = 0xc00007;
static const int32 kDaUnk87c = -220;
static const uint32 kDaUnk8cc = 9880;
static const uint32 kDaUnkE24 = 112;
static const uint32 kDbUnk454 = 1;
static const uint64 kDbUnk4e0 = 0;
static const uint32 kDbUnk534 = 0;
static const uint32 kDbUnkB30 = 0;
static const uint32 kIdleOffStandbyTimerDefault = 0;
static const uint32 kUnkHws224 = 0;
static const uint16 kGlobalUnk54 = 0xffff;
static const uint64 kFastSensorMask = 0x12;
static const uint64 kFastSensorMaskAlt = 0x12;


//	#pragma mark - device tree


namespace {

class PropertyReader {
public:
	PropertyReader(const void* fdt, int node, char* error, size_t errorSize)
		:
		fFDT(fdt),
		fNode(node),
		fError(error),
		fErrorSize(errorSize),
		fFailed(false)
	{
	}

	bool Failed() const { return fFailed; }

	// a u32 that must be there
	uint32 U32(const char* name)
	{
		uint32 value = 0;
		if (!_Read(name, value))
			_Fail(name);
		return value;
	}

	uint32 U32(const char* name, uint32 fallback)
	{
		uint32 value;
		return _Read(name, value) ? value : fallback;
	}

	F32 Float(const char* name)
	{
		return F32::FromBits(U32(name));
	}

	F32 Float(const char* name, F32 fallback)
	{
		return F32::FromBits(U32(name, fallback.Bits()));
	}

	const fdt32_t* Cells(const char* name, int* _count)
	{
		int length;
		const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fFDT, fNode, name,
			&length);
		*_count = cells != NULL && length > 0 ? length / 4 : 0;
		return cells;
	}

	void Fail(const char* what)
	{
		_Fail(what);
	}

private:
	bool _Read(const char* name, uint32& value)
	{
		int length;
		const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fFDT, fNode, name,
			&length);
		if (cells == NULL || length != 4)
			return false;
		value = fdt32_to_cpu(*cells);
		return true;
	}

	void _Fail(const char* what)
	{
		if (!fFailed && fError != NULL)
			snprintf(fError, fErrorSize, "%s missing or invalid", what);
		fFailed = true;
	}

	const void*	fFDT;
	int			fNode;
	char*		fError;
	size_t		fErrorSize;
	bool		fFailed;
};

}	// namespace


status_t
read_power_config(const void* fdt, int gpuNode, PowerConfig& c,
	char* error, size_t errorSize)
{
	c = PowerConfig();
	PropertyReader p(fdt, gpuNode, error, errorSize);

	// operating points (load_opp(): one voltage per cluster)
	int length;
	const fdt32_t* phandle = (const fdt32_t*)fdt_getprop(fdt, gpuNode,
		"operating-points-v2", &length);
	int opps = phandle != NULL && length == 4
		? fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*phandle)) : -1;
	if (opps < 0) {
		p.Fail("operating-points-v2");
		return B_BAD_DATA;
	}
	int opp;
	fdt_for_each_subnode(opp, fdt, opps) {
		if (c.perf_state_count >= AGX_MAX_PSTATES) {
			p.Fail("operating-points-v2 (too many)");
			return B_BAD_DATA;
		}
		const fdt32_t* hz = (const fdt32_t*)fdt_getprop(fdt, opp, "opp-hz",
			&length);
		if (hz == NULL || length != 8) {
			p.Fail("opp-hz");
			return B_BAD_DATA;
		}
		const fdt32_t* uv = (const fdt32_t*)fdt_getprop(fdt, opp,
			"opp-microvolt", &length);
		if (uv == NULL || length != 4 * AGX_T8103_MAX_CLUSTERS) {
			p.Fail("opp-microvolt (one voltage per cluster)");
			return B_BAD_DATA;
		}
		const fdt32_t* uw = (const fdt32_t*)fdt_getprop(fdt, opp,
			"opp-microwatt", &length);
		if (uw == NULL || length != 4) {
			p.Fail("opp-microwatt");
			return B_BAD_DATA;
		}
		PState& ps = c.perf_states[c.perf_state_count++];
		uint64 freq = ((uint64)fdt32_to_cpu(hz[0]) << 32)
			| fdt32_to_cpu(hz[1]);
		ps.freq_hz = (uint32)freq;
		ps.volt_mv = fdt32_to_cpu(uv[0]) / 1000;
		ps.pwr_mw = fdt32_to_cpu(uw[0]) / 1000;
	}
	if (c.perf_state_count == 0) {
		p.Fail("operating points");
		return B_BAD_DATA;
	}

	int count;
	const fdt32_t* zones = p.Cells("apple,power-zones", &count);
	if (count > 3 * AGX_MAX_POWER_ZONES || count % 3 != 0) {
		p.Fail("apple,power-zones");
		return B_BAD_DATA;
	}
	// The reference steps through the zones' index by 3 ("(0..pz_count)
	// .step_by(3)"): right for the one zone the M1 has.
	c.power_zone_count = 0;
	for (int i = 0; i < count / 3; i += 3) {
		PowerZoneConfig& zone = c.power_zones[c.power_zone_count++];
		zone.target = fdt32_to_cpu(zones[i]);
		zone.target_offset = fdt32_to_cpu(zones[i + 1]);
		zone.filter_tc = fdt32_to_cpu(zones[i + 2]);
	}

	const fdt32_t* coef = p.Cells("apple,core-leak-coef", &count);
	if (coef == NULL || count != AGX_T8103_MAX_CLUSTERS) {
		p.Fail("apple,core-leak-coef");
		return B_BAD_DATA;
	}
	c.core_leak_coef = F32::FromBits(fdt32_to_cpu(coef[0]));
	coef = p.Cells("apple,sram-leak-coef", &count);
	if (coef == NULL || count != AGX_T8103_MAX_CLUSTERS) {
		p.Fail("apple,sram-leak-coef");
		return B_BAD_DATA;
	}
	c.sram_leak_coef = F32::FromBits(fdt32_to_cpu(coef[0]));

	c.power_sample_period = p.U32("apple,power-sample-period");
	c.max_power_mw = 0;
	c.max_freq_mhz = 0;
	for (uint32 i = 0; i < c.perf_state_count; i++) {
		if (c.perf_states[i].pwr_mw > c.max_power_mw)
			c.max_power_mw = c.perf_states[i].pwr_mw;
		if (c.perf_states[i].freq_hz / 1000000 > c.max_freq_mhz)
			c.max_freq_mhz = c.perf_states[i].freq_hz / 1000000;
	}
	c.perf_base_pstate = p.U32("apple,perf-base-pstate", 1);
	c.perf_max_pstate = c.perf_state_count - 1;
	c.min_sram_microvolt = p.U32("apple,min-sram-microvolt");
	c.avg_power_filter_tc_ms = p.U32("apple,avg-power-filter-tc-ms");
	c.avg_power_ki_only = p.Float("apple,avg-power-ki-only");
	c.avg_power_kp = p.Float("apple,avg-power-kp");
	c.avg_power_min_duty_cycle = p.U32("apple,avg-power-min-duty-cycle");
	c.avg_power_target_filter_tc = p.U32("apple,avg-power-target-filter-tc");
	c.fast_die0_integral_gain = p.Float("apple,fast-die0-integral-gain");
	c.fast_die0_proportional_gain
		= p.Float("apple,fast-die0-proportional-gain");
	c.fast_die0_prop_tgt_delta = p.U32("apple,fast-die0-prop-tgt-delta", 0);
	c.fast_die0_release_temp = p.U32("apple,fast-die0-release-temp", 80);
	c.fender_idle_off_delay_ms = p.U32("apple,fender-idle-off-delay-ms", 40);
	c.fw_early_wake_timeout_ms = p.U32("apple,fw-early-wake-timeout-ms", 5);
	c.idle_off_delay_ms = p.U32("apple,idle-off-delay-ms", 2);
	c.idle_off_standby_timer = p.U32("apple,idleoff-standby-timer",
		kIdleOffStandbyTimerDefault);
	c.perf_boost_ce_step = p.U32("apple,perf-boost-ce-step", 25);
	c.perf_boost_min_util = p.U32("apple,perf-boost-min-util", 100);
	c.perf_filter_drop_threshold = p.U32("apple,perf-filter-drop-threshold");
	c.perf_filter_time_constant2 = p.U32("apple,perf-filter-time-constant2");
	c.perf_filter_time_constant = p.U32("apple,perf-filter-time-constant");
	c.perf_integral_gain2 = p.Float("apple,perf-integral-gain2");
	c.perf_integral_gain = p.Float("apple,perf-integral-gain",
		AGX_F32(7.8956833));
	c.perf_integral_min_clamp = p.U32("apple,perf-integral-min-clamp");
	c.perf_proportional_gain2 = p.Float("apple,perf-proportional-gain2");
	c.perf_proportional_gain = p.Float("apple,perf-proportional-gain",
		AGX_F32(14.707963));
	c.perf_reset_iters = p.U32("apple,perf-reset-iters", 6);
	c.perf_tgt_utilization = p.U32("apple,perf-tgt-utilization");
	c.ppm_filter_time_constant_ms
		= p.U32("apple,ppm-filter-time-constant-ms");
	c.ppm_ki = p.Float("apple,ppm-ki");
	c.ppm_kp = p.Float("apple,ppm-kp");
	c.pwr_filter_time_constant = p.U32("apple,pwr-filter-time-constant", 313);
	c.pwr_integral_gain = p.Float("apple,pwr-integral-gain",
		AGX_F32(0.0202129));
	c.pwr_integral_min_clamp = p.U32("apple,pwr-integral-min-clamp", 0);
	c.pwr_min_duty_cycle = p.U32("apple,pwr-min-duty-cycle");
	c.pwr_proportional_gain = p.Float("apple,pwr-proportional-gain",
		AGX_F32(5.2831855));
	c.pwr_sample_period_aic_clks = p.U32("apple,pwr-sample-period-aic-clks",
		AGX_T8103_BASE_CLOCK_HZ / 1000 * c.power_sample_period);
	c.se_engagement_criteria
		= (int32)p.U32("apple,se-engagement-criteria", (uint32)-1);
	c.se_filter_time_constant = p.U32("apple,se-filter-time-constant", 9);
	c.se_filter_time_constant_1 = p.U32("apple,se-filter-time-constant-1", 3);
	c.se_inactive_threshold = p.U32("apple,se-inactive-threshold", 2500);
	c.se_ki = p.Float("apple,se-ki", AGX_F32(-50.0));
	c.se_ki_1 = p.Float("apple,se-ki-1", AGX_F32(-100.0));
	c.se_kp = p.Float("apple,se-kp", AGX_F32(-5.0));
	c.se_kp_1 = p.Float("apple,se-kp-1", AGX_F32(-10.0));
	c.se_reset_criteria = p.U32("apple,se-reset-criteria", 50);

	if (p.Failed())
		return B_BAD_DATA;
	if (c.power_sample_period == 0 || c.perf_filter_time_constant == 0
		|| c.perf_filter_time_constant2 == 0
		|| c.avg_power_target_filter_tc == 0
		|| c.ppm_filter_time_constant_ms < c.power_sample_period
		|| c.avg_power_filter_tc_ms < c.power_sample_period
		|| c.pwr_filter_time_constant == 0 || c.se_filter_time_constant == 0
		|| c.se_filter_time_constant_1 == 0
		|| c.perf_base_pstate >= c.perf_max_pstate || c.max_power_mw == 0) {
		p.Fail("a time constant, a power or the base P-state");
		return B_BAD_DATA;
	}
	for (uint32 i = 0; i < c.power_zone_count; i++) {
		if (c.power_zones[i].filter_tc == 0) {
			p.Fail("apple,power-zones (filter time constant 0)");
			return B_BAD_DATA;
		}
	}
	return B_OK;
}


status_t
decode_gpu_id(GpuId& id, char* error, size_t errorSize)
{
	uint32 generation = (id.id_version >> 24) & 0xff;
	uint32 variant = (id.id_version >> 16) & 0xff;
	uint32 revision = (id.id_version >> 8) & 0xff;
	if (generation != 4 || variant != 2) {
		snprintf(error, errorSize, "not a G13G: generation %" B_PRIu32
			", variant %" B_PRIu32, generation, variant);
		return B_NOT_SUPPORTED;
	}
	id.gpu_gen = 13;
	id.gpu_variant = 'G';
	switch (revision) {
		case 0x00: id.gpu_rev_id = 1; break;
		case 0x01: id.gpu_rev_id = 2; break;
		case 0x10: id.gpu_rev_id = 3; break;
		case 0x11: id.gpu_rev_id = 4; break;
		case 0x20: id.gpu_rev_id = 5; break;
		case 0x21: id.gpu_rev_id = 6; break;
		default:
			snprintf(error, errorSize, "unknown revision %#" B_PRIx32,
				revision);
			return B_NOT_SUPPORTED;
	}
	id.num_clusters = (id.id_clusters >> 12) & 0xff;
	id.num_cores = id.id_counts_1 & 0xff;
	id.num_frags = id.num_cores;
	id.num_gps = (id.id_counts_2 >> 16) & 0xff;
	if (id.num_clusters != 1 || id.num_cores == 0
		|| id.num_cores > AGX_T8103_MAX_CORES
		|| id.num_gps > AGX_T8103_MAX_GPS) {
		snprintf(error, errorSize, "%" B_PRIu32 " clusters of %" B_PRIu32
			" cores, %" B_PRIu32 " GPs: not a T8103's", id.num_clusters,
			id.num_cores, id.num_gps);
		return B_NOT_SUPPORTED;
	}
	uint32 mask = id.core_mask_0 & ((1u << id.num_cores) - 1);
	uint32 leftover = (id.core_mask_0 >> id.num_cores)
		| (id.core_mask_1 << (32 - id.num_cores));
	if (leftover != 0 || (id.core_mask_1 >> id.num_cores) != 0) {
		snprintf(error, errorSize, "core masks %#" B_PRIx32 " %#" B_PRIx32
			" have more cores than %" B_PRIu32, id.core_mask_0,
			id.core_mask_1, id.num_cores);
		return B_BAD_DATA;
	}
	id.core_mask = mask;
	id.total_active_cores = __builtin_popcount(mask);
	return B_OK;
}


//	#pragma mark - the blobs


static void
build_shared1(HwDataShared1& s)
{
	memset(&s, 0, sizeof(s));
	s.unk_a4 = kShared1A4;
	for (size_t i = 0; i < B_COUNT_OF(kShared1Table); i++)
		s.table[i] = kShared1Table[i];
}


static void
build_shared2(HwDataShared2& s)
{
	memset(&s, 0, sizeof(s));
	memset(s.unk_28, 0xff, sizeof(s.unk_28));
	s.unk_508 = kShared2Unk508;
	for (size_t i = 0; i < B_COUNT_OF(kShared2Table); i++)
		s.table[i] = kShared2Table[i];
	// the T8103 has no curves (shared2_curves: None): g14 stays zero
}


static void
build_shared3(HwDataShared3& s)
{
	// shared3_tab is empty on the T8103: all zero
	memset(&s, 0, sizeof(s));
}


static agx_u64
u64(uint64 value)
{
	agx_u64 v;
	v.value = value;
	return v;
}


static agx_u32
u32(uint32 value)
{
	agx_u32 v;
	v.value = value;
	return v;
}


void
build_hwdata_a(HwDataA& a, const PowerConfig& pwr, const GpuId& id)
{
	(void)id;
	const uint32 periodMs = pwr.power_sample_period;
	const F32 one = AGX_F32(1.0);
	const F32 periodS = F32::FromUInt(periodMs) / AGX_F32(1000.0);
	const uint32 ppmFilterTcPeriods = pwr.ppm_filter_time_constant_ms
		/ periodMs;
	const uint32 ppmFilterTcMsRounded = ppmFilterTcPeriods * periodMs;
	const F32 ppmFilterA = one / F32::FromUInt(ppmFilterTcPeriods);
	const F32 perfFilterA = one / F32::FromUInt(pwr.perf_filter_time_constant);
	const F32 perfFilterA2
		= one / F32::FromUInt(pwr.perf_filter_time_constant2);
	const F32 avgPowerTargetFilterA
		= one / F32::FromUInt(pwr.avg_power_target_filter_tc);
	const uint32 avgPowerFilterTcPeriods = pwr.avg_power_filter_tc_ms
		/ periodMs;
	const uint32 avgPowerFilterTcMsRounded = avgPowerFilterTcPeriods
		* periodMs;
	const F32 avgPowerFilterA = one / F32::FromUInt(avgPowerFilterTcPeriods);
	const F32 pwrFilterA = one / F32::FromUInt(pwr.pwr_filter_time_constant);

	const uint32 baseScaled = 100 * pwr.perf_base_pstate;
	const uint32 maxScaled = 100 * pwr.perf_max_pstate;
	const uint32 boostCount = pwr.perf_max_pstate - pwr.perf_base_pstate;
	const uint32 baseClockKhz = AGX_T8103_BASE_CLOCK_HZ / 1000;
	const uint32 clocksPerPeriodCoarse = AGX_T8103_BASE_CLOCK_HZ / 1000
		* pwr.power_sample_period;

	memset(&a, 0, sizeof(a));
	a.clocks_per_period = pwr.pwr_sample_period_aic_clks;
	a.clocks_per_period_2 = pwr.pwr_sample_period_aic_clks;
	a.pwr_status = 4;
	a.unk_10 = one.Bits();
	a.actual_pstate = 1;
	a.tgt_pstate = 1;
	a.base_pstate_scaled = baseScaled;
	a.unk_40 = 1;
	a.max_pstate_scaled = maxScaled;
	a.min_pstate_scaled = 100;
	a.unk_64c = 625;
	a.pwr_filter_a_neg = (one - pwrFilterA).Bits();
	a.pwr_filter_a = pwrFilterA.Bits();
	a.pwr_integral_gain = pwr.pwr_integral_gain.Bits();
	a.pwr_integral_min_clamp
		= F32::FromUInt(pwr.pwr_integral_min_clamp).Bits();
	a.max_power_1 = F32::FromUInt(pwr.max_power_mw).Bits();
	a.pwr_proportional_gain = pwr.pwr_proportional_gain.Bits();
	a.pwr_pstate_related_k = (-F32::FromUInt(maxScaled)
		/ F32::FromUInt(pwr.max_power_mw)).Bits();
	a.pwr_pstate_max_dc_offset = (int32)pwr.pwr_min_duty_cycle
		- (int32)maxScaled;
	a.max_pstate_scaled_2 = maxScaled;
	a.max_power_2 = pwr.max_power_mw;
	a.max_pstate_scaled_3 = maxScaled;
	a.ppm_filter_tc_periods_x4 = ppmFilterTcPeriods * 4;
	a.ppm_filter_a_neg = (one - ppmFilterA).Bits();
	a.ppm_filter_a = ppmFilterA.Bits();
	a.ppm_ki_dt = (pwr.ppm_ki * periodS).Bits();
	a.unk_6fc = AGX_F32(65536.0).Bits();
	a.ppm_kp = pwr.ppm_kp.Bits();
	a.pwr_min_duty_cycle = pwr.pwr_min_duty_cycle;
	a.max_pstate_scaled_4 = maxScaled;
	a.unk_71c = AGX_F32(0.0).Bits();
	a.max_power_3 = pwr.max_power_mw;
	a.cur_power_mw_2 = 0;
	a.ppm_filter_tc_ms = pwr.ppm_filter_time_constant_ms;
	a.ppm_filter_tc_clks = ppmFilterTcMsRounded * baseClockKhz;
	a.perf_tgt_utilization = pwr.perf_tgt_utilization;
	a.perf_boost_min_util = pwr.perf_boost_min_util;
	a.perf_boost_ce_step = pwr.perf_boost_ce_step;
	a.perf_reset_iters = pwr.perf_reset_iters;
	a.unk_774 = 6;
	a.unk_778 = 1;
	a.perf_filter_drop_threshold = pwr.perf_filter_drop_threshold;
	a.perf_filter_a_neg = (one - perfFilterA).Bits();
	a.perf_filter_a2_neg = (one - perfFilterA2).Bits();
	a.perf_filter_a = perfFilterA.Bits();
	a.perf_filter_a2 = perfFilterA2.Bits();
	a.perf_ki = pwr.perf_integral_gain.Bits();
	a.perf_ki2 = pwr.perf_integral_gain2.Bits();
	a.perf_integral_min_clamp
		= F32::FromUInt(pwr.perf_integral_min_clamp).Bits();
	a.unk_79c = AGX_F32(95.0).Bits();
	a.perf_kp = pwr.perf_proportional_gain.Bits();
	a.perf_kp2 = pwr.perf_proportional_gain2.Bits();
	a.boost_state_unk_k = (F32::FromUInt(boostCount) / AGX_F32(0.95)).Bits();
	a.base_pstate_scaled_2 = baseScaled;
	a.max_pstate_scaled_5 = maxScaled;
	a.base_pstate_scaled_3 = baseScaled;
	a.perf_tgt_utilization_2 = pwr.perf_tgt_utilization;
	a.base_pstate_scaled_4 = baseScaled;
	a.unk_7fc = AGX_F32(65536.0).Bits();
	a.pwr_min_duty_cycle_2 = F32::FromUInt(pwr.pwr_min_duty_cycle).Bits();
	a.max_pstate_scaled_6 = F32::FromUInt(maxScaled).Bits();
	a.max_freq_mhz = pwr.max_freq_mhz;
	a.pwr_min_duty_cycle_3 = pwr.pwr_min_duty_cycle;
	a.min_pstate_scaled_4 = AGX_F32(100.0).Bits();
	a.max_pstate_scaled_7 = maxScaled;
	a.unk_alpha_neg = AGX_F32(0.8).Bits();
	a.unk_alpha = AGX_F32(0.2).Bits();
	a.fast_die0_sensor_mask = u64(kFastSensorMask);
	a.fast_die0_release_temp_cc = 100 * pwr.fast_die0_release_temp;
	a.unk_87c = kDaUnk87c;
	a.unk_880 = 0x4;
	a.unk_894 = one.Bits();
	a.fast_die0_ki_dt = (pwr.fast_die0_integral_gain * periodS).Bits();
	a.unk_8a8 = AGX_F32(65536.0).Bits();
	a.fast_die0_kp = pwr.fast_die0_proportional_gain.Bits();
	a.pwr_min_duty_cycle_4 = pwr.pwr_min_duty_cycle;
	a.max_pstate_scaled_8 = maxScaled;
	a.max_pstate_scaled_9 = maxScaled;
	a.fast_die0_prop_tgt_delta = 100 * pwr.fast_die0_prop_tgt_delta;
	a.unk_8cc = kDaUnk8cc;
	a.max_pstate_scaled_10 = maxScaled;
	a.max_pstate_scaled_11 = maxScaled;
	a.unk_c2c = 1;
	a.power_zone_count = pwr.power_zone_count;
	a.max_power_4 = pwr.max_power_mw;
	a.max_power_5 = pwr.max_power_mw;
	a.max_power_6 = pwr.max_power_mw;
	a.avg_power_target_filter_a_neg = (one - avgPowerTargetFilterA).Bits();
	a.avg_power_target_filter_a = avgPowerTargetFilterA.Bits();
	a.avg_power_target_filter_tc_x4 = 4 * pwr.avg_power_target_filter_tc;
	a.avg_power_target_filter_tc_xperiod = periodMs
		* pwr.avg_power_target_filter_tc;
	a.avg_power_target_filter_tc_clks = periodMs
		* pwr.avg_power_target_filter_tc * baseClockKhz;
	a.avg_power_filter_tc_periods_x4 = 4 * avgPowerFilterTcPeriods;
	a.avg_power_filter_a_neg = (one - avgPowerFilterA).Bits();
	a.avg_power_filter_a = avgPowerFilterA.Bits();
	a.avg_power_ki_dt = (pwr.avg_power_ki_only * periodS).Bits();
	a.unk_d20 = AGX_F32(65536.0).Bits();
	a.avg_power_kp = pwr.avg_power_kp.Bits();
	a.avg_power_min_duty_cycle = pwr.avg_power_min_duty_cycle;
	a.max_pstate_scaled_12 = maxScaled;
	a.max_pstate_scaled_13 = maxScaled;
	a.max_power_7 = F32::FromUInt(pwr.max_power_mw).Bits();
	a.max_power_8 = pwr.max_power_mw;
	a.avg_power_filter_tc_ms = pwr.avg_power_filter_tc_ms;
	a.avg_power_filter_tc_clks = avgPowerFilterTcMsRounded * baseClockKhz;
	a.max_pstate_scaled_14 = maxScaled;

	// t81xx_data: all of it is "V < V13_3", so zero for 13.5

	{
		HwDataA130Extra& e = a.unk_e10_0;
		const F32 filterA = one / F32::FromUInt(pwr.se_filter_time_constant);
		const F32 filter1A
			= one / F32::FromUInt(pwr.se_filter_time_constant_1);
		e.unk_38 = 4;
		e.unk_3c = 8000;
		e.gpu_se_inactive_threshold = pwr.se_inactive_threshold;
		e.gpu_se_engagement_criteria = pwr.se_engagement_criteria;
		e.gpu_se_reset_criteria = pwr.se_reset_criteria;
		e.unk_54 = 50;
		e.unk_58 = 0x1;
		e.gpu_se_filter_a_neg = (one - filterA).Bits();
		e.gpu_se_filter_1_a_neg = (one - filter1A).Bits();
		e.gpu_se_filter_a = filterA.Bits();
		e.gpu_se_filter_1_a = filter1A.Bits();
		e.gpu_se_ki_dt = (pwr.se_ki * periodS).Bits();
		e.gpu_se_ki_1_dt = (pwr.se_ki_1 * periodS).Bits();
		e.unk_7c = AGX_F32(65536.0).Bits();
		e.gpu_se_kp = pwr.se_kp.Bits();
		e.gpu_se_kp_1 = pwr.se_kp_1.Bits();
		e.unk_8c = 100;		// V >= V13_3
		e.max_pstate_scaled_1 = maxScaled;
		e.unk_9c = AGX_F32(8000.0).Bits();
		e.unk_a0 = 1400;
		e.gpu_se_filter_time_constant_ms = pwr.se_filter_time_constant
			* periodMs;
		e.gpu_se_filter_time_constant_1_ms = pwr.se_filter_time_constant_1
			* periodMs;
		e.gpu_se_filter_time_constant_clks = u64(
			pwr.se_filter_time_constant * clocksPerPeriodCoarse);
		e.gpu_se_filter_time_constant_1_clks = u64(
			pwr.se_filter_time_constant_1 * clocksPerPeriodCoarse);
		e.unk_c4 = AGX_F32(65536.0).Bits();
		e.unk_114 = AGX_F32(65536.0).Bits();
		e.unk_124 = 40;
		e.max_pstate_scaled_2 = maxScaled;
	}

	a.fast_die0_sensor_mask_2 = u64(kFastSensorMask);
	a.unk_e24 = kDaUnkE24;
	a.unk_e28 = 1;
	a.fast_die0_sensor_mask_alt = u64(kFastSensorMaskAlt);
	a.unk_163c = 1;
	a.unk_3644 = 0;
	build_shared1(a.hws1);
	build_shared2(a.hws2);
	build_shared3(a.hws3);
	a.unk_3ce8 = 1;

	for (uint32 i = 0; i < pwr.perf_state_count; i++)
		a.sram_k[i] = AGX_F32(1.02).Bits();
	a.core_leak_coef[0] = pwr.core_leak_coef.Bits();
	a.sram_leak_coef[0] = pwr.sram_leak_coef.Bits();
	// no CS/AFR, no unk_coef_a/b on the T8103
	for (uint32 i = 0; i < pwr.power_zone_count; i++) {
		const PowerZoneConfig& zone = pwr.power_zones[i];
		PowerZone& out = a.power_zones[i];
		out.target = zone.target;
		out.target_off = zone.target - zone.target_offset;
		out.filter_tc_x4 = 4 * zone.filter_tc;
		out.filter_tc_xperiod = periodMs * zone.filter_tc;
		const F32 filterA = one / F32::FromUInt(zone.filter_tc);
		out.filter_a = filterA.Bits();
		out.filter_a_neg = (one - filterA).Bits();
		out.unk_10 = 1320000000;
	}
}


void
build_hwdata_b(HwDataB& b, const PowerConfig& pwr, const GpuId& id,
	uint64 uatTTBBase)
{
	memset(&b, 0, sizeof(b));
	b.unk_8 = u64(0x1400000000ULL);
	b.unk_18 = u64(0xffc00000);
	b.unk_20 = u64(0);
	b.unk_28 = u64(0);
	b.unk_30 = u64(AGX_IOVA_UNK_PAGE);
	b.timestamp_area_base = u64(AGX_IOVA_KERN_TIMESTAMP);
	b.chip_id = AGX_T8103_CHIP_ID;
	b.unk_454 = kDbUnk454;
	b.unk_458 = 0x1;
	b.unk_460 = 0x1;
	b.unk_464 = 0x1;
	b.unk_468 = 0x1;
	b.unk_47c = 0x1;
	b.unk_484 = 0x1;
	b.unk_48c = 0x1;
	b.base_clock_khz = AGX_T8103_BASE_CLOCK_HZ / 1000;
	b.power_sample_period = pwr.power_sample_period;
	b.unk_49c = 0x1;
	b.unk_4a0 = 0x1;
	b.unk_4a4 = 0x1;
	b.unk_4c0 = 0x1f;
	b.unk_4e0 = u64(kDbUnk4e0);
	b.unk_4f0 = 0x1;
	b.unk_4f4 = 0x1;
	b.unk_504 = 0x31;
	b.unk_524 = 0x1;	// use_secure_cache_flush
	b.unk_534 = kDbUnk534;
	b.num_frags = id.num_frags * id.num_clusters;
	b.unk_554 = 0x1;
	b.uat_ttb_base = u64(uatTTBBase);
	b.gpu_core_id = AGX_T8103_GPU_CORE;
	b.gpu_rev_id = id.gpu_rev_id;
	b.num_cores = id.num_cores * id.num_clusters;
	b.max_pstate = pwr.perf_state_count - 1;
	static const uint32 kUnkAe4[4] = { 0x0, 0x3, 0x7, 0x7 };
	memcpy(b.unk_ae4, kUnkAe4, sizeof(kUnkAe4));
	b.unk_b10 = 0x1;
	b.timer_offset = u64(0);
	b.unk_b24 = 0x1;
	b.unk_b28 = 0x1;
	b.unk_b2c = 0x1;
	b.unk_b30 = kDbUnkB30;
	b.unk_b38_0 = 1;
	b.unk_b38_4 = 1;
	memset(b.unk_b38, 0xff, sizeof(b.unk_b38));
	b.unk_c3c = 0x1a;	// V >= V13_3

	for (uint32 i = 0; i < 16; i++)
		b.unk_arr_0[i] = i;

	const uint32 baseFreq = pwr.perf_states[pwr.perf_base_pstate].freq_hz;
	const uint32 maxFreq = pwr.perf_states[pwr.perf_max_pstate].freq_hz;
	const uint32 voltages = B_COUNT_OF(b.voltages[0]);
	for (uint32 i = 0; i < pwr.perf_state_count; i++) {
		const PState& ps = pwr.perf_states[i];
		b.frequencies[i] = ps.freq_hz / 1000000;
		uint32 sramMv = ps.volt_mv;
		if (pwr.min_sram_microvolt / 1000 > sramMv)
			sramMv = pwr.min_sram_microvolt / 1000;
		// one voltage given, the others copied from it
		for (uint32 j = 0; j < voltages; j++) {
			b.voltages[i][j] = ps.volt_mv;
			b.voltages_sram[i][j] = sramMv;
		}
		b.sram_k[i] = AGX_F32(1.02).Bits();
		b.rel_max_powers[i] = ps.pwr_mw * 100 / pwr.max_power_mw;
		b.rel_boost_freqs[i] = i > pwr.perf_base_pstate
			? (ps.freq_hz - baseFreq) / ((maxFreq - baseFreq) / 100) : 0;
	}
}


void
build_globals(Globals& g, const PowerConfig& pwr)
{
	const uint32 periodMs = pwr.power_sample_period;
	const F32 periodS = F32::FromUInt(periodMs) / AGX_F32(1000.0);
	const uint32 avgPowerFilterTcPeriods = pwr.avg_power_filter_tc_ms
		/ periodMs;
	const uint32 maxScaled = 100 * pwr.perf_max_pstate;

	memset(&g, 0, sizeof(g));
	g.ktrace_enable = 0;
	g.unk_24_0 = 3000;
	g.unk_24 = 0;
	g.debug = 0;
	g.unk_28 = 1;
	g.unk_2c_0 = 0;
	g.unk_2c = 1;
	g.unk_30 = 0;
	g.unk_34 = 120;
	g.unk_54 = kGlobalUnk54;
	g.unk_56 = 40;
	g.unk_58 = 0xffff;
	g.unk_5e = u32(1);
	g.unk_66 = u32(1);
	g.unk_8900 = 1;
	g.pending_submissions = 0;
	g.max_power = pwr.max_power_mw;
	g.max_pstate_scaled = maxScaled;
	g.max_pstate_scaled_2 = maxScaled;
	g.max_pstate_scaled_3 = maxScaled;
	g.power_zone_count = pwr.power_zone_count;
	g.avg_power_filter_tc_periods = avgPowerFilterTcPeriods;
	g.avg_power_ki_dt = (pwr.avg_power_ki_only * periodS).Bits();
	g.avg_power_kp = pwr.avg_power_kp.Bits();
	g.avg_power_min_duty_cycle = pwr.avg_power_min_duty_cycle;
	g.avg_power_target_filter_tc = pwr.avg_power_target_filter_tc;
	g.unk_89bc = kDaUnk8cc;
	g.fast_die0_release_temp = 100 * pwr.fast_die0_release_temp;
	g.unk_89c4 = kDaUnk87c;
	g.fast_die0_prop_tgt_delta = 100 * pwr.fast_die0_prop_tgt_delta;
	g.fast_die0_kp = pwr.fast_die0_proportional_gain.Bits();
	g.fast_die0_ki_dt = (pwr.fast_die0_integral_gain * periodS).Bits();
	g.unk_89e0 = 1;
	g.max_power_2 = pwr.max_power_mw;
	g.ppm_kp = pwr.ppm_kp.Bits();
	g.ppm_ki_dt = (pwr.ppm_ki * periodS).Bits();
	g.unk_89f4_8 = 1;
	g.unk_89f4 = 0;
	build_shared1(g.hws1);
	build_shared2(g.hws2);
	build_shared3(g.hws3);
	g.idle_off_standby_timer = pwr.idle_off_standby_timer;
	// unk_hws2_4: none on the T8103 (zero)
	g.unk_hws2_24 = kUnkHws224;
	g.unk_900c = 1;
	g.unk_9010_0 = 1;
	g.unk_903c = 1;
	g.fault_control = 0xb;
		// the Rust driver's module parameter "fault_control": 0xb, "macOS
		// default" (soft faults); 0 would be hard faults
	g.do_init = 1;
	g.progress_check_interval_3d = 40;
	g.progress_check_interval_ta = 10;
	g.progress_check_interval_cl = 250;
	g.unk_1102c_0 = 1;
	g.unk_1102c_4 = 1;
	g.unk_1102c_8 = 100;
	g.unk_1102c_c = 1;
	g.idle_off_delay_ms = pwr.idle_off_delay_ms;
	g.fender_idle_off_delay_ms = pwr.fender_idle_off_delay_ms;
	g.fw_early_wake_timeout_ms = pwr.fw_early_wake_timeout_ms;
	g.cl_context_switch_timeout_ms = 40;
	g.cl_kill_timeout_ms = 50;
	g.unk_11edc = 0;
	g.unk_11efc = 0;

	for (uint32 i = 0; i < pwr.power_zone_count; i++) {
		g.power_zones[i].target = pwr.power_zones[i].target;
		g.power_zones[i].target_off = pwr.power_zones[i].target
			- pwr.power_zones[i].target_offset;
		g.power_zones[i].filter_tc = pwr.power_zones[i].filter_tc;
	}
	// global_tab: none on the T8103
}


UatLevelInfo
uat_level_info(uint32 indexShift, uint32 entries)
{
	UatLevelInfo info;
	memset(&info, 0, sizeof(info));
	info.index_shift = indexShift;
	info.unk_1 = 14;
	info.unk_2 = 14;
	info.unk_3 = 8;
	info.unk_4 = 0x4000;
	info.num_entries = entries;
	info.unk_8 = u64(1);
	info.unk_10 = u64(((1ULL << AGX_T8103_UAT_OAS) - 1) & ~0x3fffULL);
	info.index_mask = u64((uint64)(entries - 1) << indexShift);
	return info;
}


}	// namespace agx
