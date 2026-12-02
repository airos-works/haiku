/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Host test of the GPU driver's parts that need neither the kernel nor the
 * Mac (run.sh runs it):
 *
 *   agx_test float                    the soft float against the FPU
 *   agx_test blobs <dtb> <directory>  HwDataA, HwDataB and Globals from a
 *                                     Mac's device tree, into files
 *   agx_test uat <directory>          the page tables: mappings, refusals,
 *                                     and the tables as files for a walk
 *                                     by m1n1's model (uat_walk.py)
 */


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "agx_initdata.h"
#include "agx_uat.h"

extern "C" {
#include <libfdt.h>
}


using namespace agx;


static int sFailures = 0;

#define CHECK(condition, ...) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			sFailures++; \
		} \
	} while (false)


//	#pragma mark - float


static uint32
float_bits(float value)
{
	uint32 bits;
	memcpy(&bits, &value, 4);
	return bits;
}


static int
test_float()
{
	// exact cases must be the FPU's
	struct {
		float a, b;
	} exact[] = {
		{ 1.0f, 8.0f }, { 1.0f, 2.0f }, { 3.0f, 0.5f }, { 1000.0f, 8.0f },
		{ -5.0f, 0.25f }, { 100.0f, 1.0f }, { 6.0f, 3.0f }, { 0.0f, 2.0f },
	};
	for (auto& c : exact) {
		F32 a = F32::FromBits(float_bits(c.a));
		F32 b = F32::FromBits(float_bits(c.b));
		CHECK((a + b).Bits() == float_bits(c.a + c.b), "%g + %g", c.a, c.b);
		CHECK((a - b).Bits() == float_bits(c.a - c.b), "%g - %g", c.a, c.b);
		CHECK((a * b).Bits() == float_bits(c.a * c.b), "%g * %g", c.a, c.b);
		CHECK((a / b).Bits() == float_bits(c.a / c.b), "%g / %g", c.a, c.b);
	}
	CHECK(F32::FromUInt(625).Bits() == float_bits(625.0f), "625");
	CHECK(F32::FromInt(-220).Bits() == float_bits(-220.0f), "-220");
	CHECK(F32::FromUInt(0).Bits() == 0, "0");
	CHECK(AGX_F32(65536.0).Bits() == 0x47800000, "65536");
	// not exact ones: within the last bit of the FPU's, as the reference
	// says ("bit-identical ... with one or two exceptions")
	uint32 a = (AGX_F32(1.0) / F32::FromUInt(313)).Bits();
	uint32 b = float_bits(1.0f / 313.0f);
	CHECK(a - b + 1 <= 2, "1/313: %#x, FPU %#x", a, b);
	uint32 c = (F32::FromUInt(8) / AGX_F32(1000.0)).Bits();
	CHECK(c == float_bits(8.0f / 1000.0f), "8/1000: %#x", c);
	printf("float: %s\n", sFailures ? "FAILED" : "passed");
	return sFailures ? 1 : 0;
}


//	#pragma mark - blobs


static void*
read_file(const char* path, size_t* _size)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	fseek(file, 0, SEEK_END);
	long size = ftell(file);
	fseek(file, 0, SEEK_SET);
	void* data = malloc(size);
	if (data != NULL && fread(data, 1, size, file) != (size_t)size) {
		free(data);
		data = NULL;
	}
	fclose(file);
	*_size = size;
	return data;
}


static bool
write_file(const char* directory, const char* name, const void* data,
	size_t size)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	FILE* file = fopen(path, "wb");
	if (file == NULL)
		return false;
	bool ok = fwrite(data, 1, size, file) == size;
	return fclose(file) == 0 && ok;
}


static int
test_blobs(const char* dtbPath, const char* directory)
{
	size_t size;
	void* fdt = read_file(dtbPath, &size);
	if (fdt == NULL || fdt_check_header(fdt) != 0) {
		printf("%s: not a device tree blob\n", dtbPath);
		return 2;
	}
	int node = fdt_node_offset_by_compatible(fdt, -1, "apple,agx-t8103");
	CHECK(node >= 0, "no apple,agx-t8103 node");
	if (node < 0)
		return 1;

	PowerConfig power;
	char error[128] = "";
	status_t status = read_power_config(fdt, node, power, error,
		sizeof(error));
	CHECK(status == B_OK, "power config: %s", error);
	if (status != B_OK)
		return 1;
	CHECK(power.perf_state_count == 7, "%u P-states",
		(unsigned)power.perf_state_count);
	CHECK(power.perf_base_pstate == 3, "base P-state %u",
		(unsigned)power.perf_base_pstate);
	CHECK(power.max_freq_mhz == 1278, "%u MHz", (unsigned)power.max_freq_mhz);
	CHECK(power.max_power_mw == 19215, "%u mW", (unsigned)power.max_power_mw);
	CHECK(power.power_zone_count == 1 && power.power_zones[0].target == 30000,
		"power zones");
	printf("device tree: %u P-states (%u to %u MHz, %u to %u mV, up to %u "
		"mW), base P-state %u, one power zone (%u mW, filter %u), leakage "
		"%#x/%#x, sample period %u ms\n", (unsigned)power.perf_state_count,
		(unsigned)(power.perf_states[1].freq_hz / 1000000),
		(unsigned)power.max_freq_mhz,
		(unsigned)power.perf_states[0].volt_mv,
		(unsigned)power.perf_states[power.perf_max_pstate].volt_mv,
		(unsigned)power.max_power_mw, (unsigned)power.perf_base_pstate,
		(unsigned)power.power_zones[0].target,
		(unsigned)power.power_zones[0].filter_tc,
		(unsigned)power.core_leak_coef.Bits(),
		(unsigned)power.sram_leak_coef.Bits(),
		(unsigned)power.power_sample_period);

	// the lab Mac's ID registers, as Linux logged them
	GpuId id = {};
	id.id_version = 0x4021100;
	id.id_unk08 = 0x40a04;
	id.id_counts_1 = 0x30808;
	id.id_counts_2 = 0x40404;
	id.id_unk18 = 0x1320300;
	id.id_clusters = 0x101311;
	id.core_mask_0 = 0xbf;
	id.core_mask_1 = 0;
	status = decode_gpu_id(id, error, sizeof(error));
	CHECK(status == B_OK, "GPU ID: %s", error);
	CHECK(id.num_cores == 8 && id.total_active_cores == 7
		&& id.gpu_rev_id == 4 && id.num_gps == 4, "GPU ID decoded wrong");

	GpuId other = id;
	other.id_version = 0x5021100;
	CHECK(decode_gpu_id(other, error, sizeof(error)) != B_OK,
		"a G14 was taken");
	other = id;
	other.core_mask_0 = 0x1bf;
	CHECK(decode_gpu_id(other, error, sizeof(error)) != B_OK,
		"a core mask beyond 8 cores was taken");

	// the "uat-ttbs" region of the tree
	uint64 ttbs = 0;
	int reserved = fdt_path_offset(fdt, "/reserved-memory");
	int child;
	fdt_for_each_subnode(child, fdt, reserved) {
		const char* name = fdt_get_name(fdt, child, NULL);
		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, child, "reg",
			&length);
		if (name != NULL && strncmp(name, "uat-ttbs", 8) == 0 && reg != NULL
			&& length >= 8) {
			ttbs = ((uint64)fdt32_to_cpu(reg[0]) << 32)
				| fdt32_to_cpu(reg[1]);
		}
	}
	CHECK(ttbs == 0xbfffb8000ULL, "uat-ttbs at %#llx",
		(unsigned long long)ttbs);

	HwDataA* a = (HwDataA*)calloc(1, sizeof(HwDataA));
	HwDataB* b = (HwDataB*)calloc(1, sizeof(HwDataB));
	Globals* g = (Globals*)calloc(1, sizeof(Globals));
	build_hwdata_a(*a, power, id);
	build_hwdata_b(*b, power, id, ttbs);
	build_globals(*g, power);

	CHECK(a->base_pstate_scaled == 300 && a->max_pstate_scaled == 600,
		"P-states scaled");
	CHECK(b->max_pstate == 6 && b->frequencies[6] == 1278
		&& b->voltages[6][0] == 915, "HwDataB P-states");
	CHECK(b->rel_boost_freqs[4] == 36 && b->rel_boost_freqs[6] == 100,
		"boost frequencies %u %u", (unsigned)b->rel_boost_freqs[4],
		(unsigned)b->rel_boost_freqs[6]);
	CHECK(g->idle_off_delay_ms == 2 && g->max_power == 19215
		&& g->fault_control == 0xb,
		"Globals");

	CHECK(write_file(directory, "hwdata_a.bin", a, sizeof(*a)), "write");
	CHECK(write_file(directory, "hwdata_b.bin", b, sizeof(*b)), "write");
	CHECK(write_file(directory, "globals.bin", g, sizeof(*g)), "write");
	printf("blobs: HwDataA %zu, HwDataB %zu, Globals %zu bytes in %s\n",
		sizeof(*a), sizeof(*b), sizeof(*g), directory);
	free(a);
	free(b);
	free(g);
	free(fdt);
	printf("blobs: %s\n", sFailures ? "FAILED" : "passed");
	return sFailures ? 1 : 0;
}


//	#pragma mark - UAT


class FakeMemory : public UatMemory {
public:
	FakeMemory(uint64 base, uint32 pages)
		:
		fBase(base),
		fPages(pages),
		fNext(0),
		fMemory(pages * AGX_UAT_PAGE_SIZE / 8, 0)
	{
	}

	uint64* TablePage(phys_addr_t physical) override
	{
		if ((physical & AGX_UAT_PAGE_MASK) != 0 || physical < fBase
			|| physical >= fBase + fPages * AGX_UAT_PAGE_SIZE)
			return NULL;
		return &fMemory[(physical - fBase) / 8];
	}

	status_t AllocateTable(phys_addr_t* _physical) override
	{
		for (uint32 i = 0; i < fPages; i++) {
			uint32 page = (fNext + i) % fPages;
			if (fUsed.count(page) == 0 && page >= kReserved) {
				fUsed[page] = true;
				fNext = page + 1;
				*_physical = fBase + page * AGX_UAT_PAGE_SIZE;
				memset(TablePage(*_physical), 0, AGX_UAT_PAGE_SIZE);
				return B_OK;
			}
		}
		return B_NO_MEMORY;
	}

	void FreeTable(phys_addr_t physical) override
	{
		fUsed.erase((physical - fBase) / AGX_UAT_PAGE_SIZE);
	}

	bool OwnsTable(phys_addr_t physical) override
	{
		return fUsed.count((physical - fBase) / AGX_UAT_PAGE_SIZE) != 0;
	}

	size_t Used() const { return fUsed.size(); }

	bool Save(const char* directory, const char* name)
	{
		return write_file(directory, name, fMemory.data(),
			fMemory.size() * 8);
	}

	// pages 0 and 1 are "the boot loader's": the kernel TTB and an
	// existing table of the firmware below it
	static const uint32 kReserved = 2;

private:
	uint64					fBase;
	uint32					fPages;
	uint32					fNext;
	std::vector<uint64>		fMemory;
	std::map<uint32, bool>	fUsed;
};


static int
test_uat(const char* directory)
{
	const uint64 base = 0x900000000ULL;
	FakeMemory memory(base, 64);

	// The kernel half: its TTB is the boot loader's (page 0), and the
	// firmware's own mappings sit in top entry 0 (a table at page 1) and
	// must survive everything.
	uint64* ttb = memory.TablePage(base);
	ttb[0] = (base + AGX_UAT_PAGE_SIZE) | AGX_PTE_TYPE_TABLE;
	const uint64 firmwareEntry = ttb[0];
	{
		UatPageTable kernel(memory, base, false, AGX_IOVA_KERN_BASE,
			AGX_IOVA_KERN_TOP, 40);

		const uint64 shared = 0xffffffa800000000ULL;
		const uint64 mmio = 0xffffffaf00000000ULL;
		CHECK(kernel.Map(shared, 0x810000000ULL, 0x10000,
			AGX_PROT_FW_SHARED_RW) == B_OK, "map shared");
		CHECK(kernel.Map(mmio, 0x204d00000ULL, 0x1c000, AGX_PROT_FW_MMIO_RW)
			== B_OK, "map MMIO");
		CHECK(kernel.Map(0xffffffa000000000ULL, 0x820000000ULL, 0x4000,
			AGX_PROT_FW_PRIV_RW) == B_OK, "map private");
		// three leaf tables and one middle table
		CHECK(kernel.AllocatedTables() == 4, "%u tables",
			(unsigned)kernel.AllocatedTables());

		uint64 pte = kernel.Lookup(shared + 0x4000);
		CHECK(UatPageTable::OutputAddress(pte, 40) == 0x810004000ULL,
			"lookup %#llx", (unsigned long long)pte);
		CHECK((pte & AGX_PTE_NON_GLOBAL) == 0, "kernel page not global");
		CHECK((pte & AGX_PTE_PROT_BITS) == (AGX_PROT_FW_SHARED_RW
			& AGX_PTE_PROT_BITS), "protection");

		// refusals, with nothing changed
		CHECK(kernel.Map(shared + 0x1000, 0x830000000ULL, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_BAD_VALUE, "unaligned address");
		CHECK(kernel.Map(shared + 0x40000, 0x830001000ULL, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_BAD_VALUE, "unaligned memory");
		CHECK(kernel.Map(shared + 0x40000, 0x830000000ULL, 0x2000,
			AGX_PROT_FW_SHARED_RW) == B_BAD_VALUE, "unaligned size");
		CHECK(kernel.Map(shared + 0xc000, 0x830000000ULL, 0x8000,
			AGX_PROT_FW_SHARED_RW) == B_BUSY, "overlap");
		CHECK(kernel.Lookup(shared + 0x10000) == 0, "overlap left a page");
		CHECK(kernel.Map(0xffffff8000000000ULL, 0x830000000ULL, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_BAD_VALUE, "outside the range");
		CHECK(kernel.Map(shared + 0x40000, 1ULL << 40, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_BAD_VALUE, "beyond 40 bits");

		// reprotect, unmap
		CHECK(kernel.Reprotect(0xffffffa000000000ULL, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_OK, "reprotect");
		CHECK((kernel.Lookup(0xffffffa000000000ULL) & AGX_PTE_PROT_BITS)
			== (AGX_PROT_FW_SHARED_RW & AGX_PTE_PROT_BITS), "reprotected");
		CHECK(kernel.Reprotect(0xffffffa000004000ULL, 0x4000,
			AGX_PROT_FW_SHARED_RW) == B_ENTRY_NOT_FOUND,
			"reprotect of nothing");
		CHECK(kernel.Unmap(0xffffffa000000000ULL, 0x4000) == B_OK, "unmap");
		CHECK(kernel.Lookup(0xffffffa000000000ULL) == 0, "unmapped");
		kernel.FreeEmptyTables();
		CHECK(kernel.AllocatedTables() == 3, "%u tables after freeing",
			(unsigned)kernel.AllocatedTables());

		CHECK(memory.Save(directory, "uat-kernel.bin"), "save");
		FILE* expected = fopen((std::string(directory)
			+ "/uat-kernel.expected").c_str(), "w");
		fprintf(expected, "ttb %#llx base %#llx\n", (unsigned long long)base,
			(unsigned long long)base);
		fprintf(expected, "%#llx %#llx %#x fw:RW gpu:--\n",
			(unsigned long long)shared, 0x810000000ULL, 0x10000);
		fprintf(expected, "%#llx %#llx %#x fw:RW gpu:--\n",
			(unsigned long long)mmio, 0x204d00000ULL, 0x1c000);
		fclose(expected);

		CHECK(kernel.Unmap(shared, 0x10000) == B_OK, "unmap");
		CHECK(kernel.Unmap(mmio, 0x1c000) == B_OK, "unmap");
		kernel.FreeEmptyTables();
		CHECK(kernel.AllocatedTables() == 0, "%u tables left",
			(unsigned)kernel.AllocatedTables());
	}
	CHECK(ttb[0] == firmwareEntry, "the firmware's entry changed");
	CHECK(memory.Used() == 0, "%zu table pages leaked", memory.Used());

	// a lower half of our own: non-global pages, and the GPU's
	// protections
	{
		phys_addr_t lowerTTB;
		CHECK(memory.AllocateTable(&lowerTTB) == B_OK, "TTB");
		UatPageTable lower(memory, lowerTTB, true, AGX_UAT_PAGE_SIZE,
			1ULL << 39, 40);
		CHECK(lower.Map(0x2000000000ULL, 0x840000000ULL, 0x4000,
			AGX_PROT_GPU_SHARED_RW) == B_OK, "map lower");
		uint64 pte = lower.Lookup(0x2000000000ULL);
		CHECK((pte & AGX_PTE_NON_GLOBAL) != 0, "user page global");
		CHECK(lower.Map(0, 0x840000000ULL, 0x4000, AGX_PROT_GPU_SHARED_RW)
			== B_BAD_VALUE, "page 0 mapped");
		CHECK(memory.Save(directory, "uat-lower.bin"), "save");
		FILE* expected = fopen((std::string(directory)
			+ "/uat-lower.expected").c_str(), "w");
		fprintf(expected, "ttb %#llx base %#llx\n",
			(unsigned long long)lowerTTB, (unsigned long long)base);
		fprintf(expected, "%#llx %#llx %#x fw:-- gpu:RW\n", 0x2000000000ULL,
			0x840000000ULL, 0x4000);
		fclose(expected);
		lower.Unmap(0x2000000000ULL, 0x4000);
		// the tables below the first 64 GiB are ours too (a user VM's
		// buffers start at 4 GiB): freed with the rest
		CHECK(lower.Map(0x100000000ULL, 0x840000000ULL, 0x8000,
			AGX_PROT_GPU_SHARED_RO) == B_OK, "map at 4 GiB");
		lower.Unmap(0x100000000ULL, 0x8000);
		lower.FreeEmptyTables();
		CHECK(lower.AllocatedTables() == 0, "%u tables of the lower half "
			"left", (unsigned)lower.AllocatedTables());
	}
	CHECK(memory.Used() == 0, "%zu table pages leaked by the lower half",
		memory.Used());

	printf("uat: %s\n", sFailures ? "FAILED" : "passed");
	return sFailures ? 1 : 0;
}


int
main(int argc, char** argv)
{
	if (argc >= 2 && strcmp(argv[1], "float") == 0)
		return test_float();
	if (argc >= 4 && strcmp(argv[1], "blobs") == 0)
		return test_blobs(argv[2], argv[3]);
	if (argc >= 3 && strcmp(argv[1], "uat") == 0)
		return test_uat(argv[2]);
	fprintf(stderr, "usage: agx_test float | blobs <dtb> <directory> | uat "
		"<directory>\n");
	return 2;
}
