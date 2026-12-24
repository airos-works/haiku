/*
 * Distributed under the terms of the MIT License.
 */


// Runs the kernel's DMAResource and IORequest code against a disk and a
// physical memory that are arrays: random requests under the restrictions of
// several real controllers. Checks for every operation that it keeps to the
// restrictions and does not end inside a physical block without need, for every
// request that exactly its bytes were transferred, and
// that no DMA or bounce buffer gets lost, in particular when TranslateNext()
// has to give up: a resource that loses a DMA buffer with every "busy" stops
// its disk for good after a while.


#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// the kernel's, not the one of <stdio.h>
#define dprintf kernel_dprintf
extern "C" void kernel_dprintf(const char* format, ...);

#include <device_manager.h>

#include <kernel.h>
#include <condition_variable.h>
#include <lock.h>
#include <thread.h>
#include <vm/vm.h>
#include <vm/VMAddressSpace.h>

static Thread* current_thread();
#define thread_get_current_thread()	current_thread()
	// the inline function reads a register only the kernel has

#include "dma_resources.cpp"
#undef TRACE
#include "IORequest.cpp"


#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s (%s)\n", __LINE__, #condition, sWhat); \
		exit(1); \
	} \
} while (0)


static const size_t kPoolPages = 3072;
static const size_t kBufferPages = 1024;
	// what requests transfer from and to; the rest is for bounce buffers
static const off_t kDiskSize = 16 * 1024 * 1024;
static const phys_addr_t kPhysicalBase = 0x40000000;
static const phys_addr_t kFarPhysicalBase = 0x200000000LL;

static uint8* sPool;
static phys_addr_t sPhysicalPages[kPoolPages];
static size_t sNextBouncePage;
static uint8* sDisk;
static uint8* sExpectedDisk;
static char sWhat[256];

static int32 sLocks;
static int32 sFailMemoryMap;
static bool sFailCopy;


static uint8*
physical_to_virtual(phys_addr_t address)
{
	phys_addr_t page = address & ~(phys_addr_t)(B_PAGE_SIZE - 1);
	for (size_t i = 0; i < kPoolPages; i++) {
		if (sPhysicalPages[i] == page)
			return sPool + i * B_PAGE_SIZE + (address - page);
	}
	CHECK(!"physical address of ours");
	return NULL;
}


// #pragma mark - the kernel's side


device_manager_info gDeviceManagerModule;
VMAddressSpace* VMAddressSpace::sKernelAddressSpace;


extern "C" {


int32 kernel_debug_level_1;


void
panic(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fprintf(stderr, "\npanic (%s)\n", sWhat);
	exit(1);
}


void dprintf(const char* format, ...) {}
void kprintf(const char* format, ...) {}
void ktrace_printf(const char* format, ...) {}
bool set_debug_variable(const char* name, uint64 value) { return true; }


void mutex_init(mutex* lock, const char* name) {}
void mutex_destroy(mutex* lock) { sLocks--; }
	// both destructors lock first


status_t
mutex_lock(mutex* lock)
{
	sLocks++;
	return B_OK;
}


void
mutex_unlock(mutex* lock)
{
	sLocks--;
}


area_id
create_area_etc(team_id team, const char* name, size_t size, uint32 lock,
	uint32 protection, uint32 flags, uint32 guardSize,
	const virtual_address_restrictions* virtualRestrictions,
	const physical_address_restrictions* physicalRestrictions, void** _address)
{
	const size_t pages = size / B_PAGE_SIZE;
	CHECK(size % B_PAGE_SIZE == 0 && sNextBouncePage + pages <= kPoolPages);
	*_address = sPool + sNextBouncePage * B_PAGE_SIZE;
	sNextBouncePage += pages;
	return 1;
}


status_t delete_area(area_id area) { return B_OK; }


status_t
get_memory_map_etc(team_id team, const void* address, size_t size,
	physical_entry* table, uint32* _count)
{
	if (sFailMemoryMap > 0 && --sFailMemoryMap == 0) {
		*_count = 0;
		return B_BAD_ADDRESS;
	}

	const size_t offset = (uint8*)address - sPool;
	size_t page = offset / B_PAGE_SIZE;
	CHECK(offset + size <= kPoolPages * B_PAGE_SIZE);
	table[0].address = sPhysicalPages[page] + offset % B_PAGE_SIZE;
	table[0].size = B_PAGE_SIZE - offset % B_PAGE_SIZE;
	while (table[0].size < size
		&& sPhysicalPages[page + 1] == sPhysicalPages[page] + B_PAGE_SIZE) {
		table[0].size += B_PAGE_SIZE;
		page++;
	}
	table[0].size = min_c(table[0].size, size);
	*_count = 1;
	return B_OK;
}


int32
get_memory_map(const void* address, size_t size, physical_entry* table,
	int32 count)
{
	uint32 entries = count;
	return get_memory_map_etc(1, address, size, table, &entries);
}


status_t
lock_memory_etc(team_id team, void* address, size_t size, uint32 flags)
{
	return B_OK;
}


status_t
unlock_memory_etc(team_id team, void* address, size_t size, uint32 flags)
{
	return B_OK;
}


team_id team_get_current_team_id() { return 1; }


status_t
user_memcpy(void* to, const void* from, size_t size)
{
	if (sFailCopy)
		return B_BAD_ADDRESS;
	memcpy(to, from, size);
	return B_OK;
}


status_t
vm_memcpy_from_physical(void* to, phys_addr_t from, size_t length, bool user)
{
	while (length > 0) {
		size_t size = min_c(length, B_PAGE_SIZE - from % B_PAGE_SIZE);
		memcpy(to, physical_to_virtual(from), size);
		to = (uint8*)to + size;
		from += size;
		length -= size;
	}
	return B_OK;
}


status_t
vm_memcpy_to_physical(phys_addr_t to, const void* from, size_t length,
	bool user)
{
	while (length > 0) {
		size_t size = min_c(length, B_PAGE_SIZE - to % B_PAGE_SIZE);
		memcpy(physical_to_virtual(to), from, size);
		from = (const uint8*)from + size;
		to += size;
		length -= size;
	}
	return B_OK;
}


status_t
vm_memset_physical(phys_addr_t address, int value, phys_size_t length)
{
	return B_ERROR;
}


status_t
vm_get_physical_page(phys_addr_t address, addr_t* _virtual, void** _handle)
{
	return B_ERROR;
}


status_t vm_put_physical_page(addr_t address, void* handle) { return B_ERROR; }


area_id
vm_map_physical_memory_vecs(team_id team, const char* name, void** _address,
	uint32 addressSpec, addr_t* _size, uint32 protection, generic_io_vec* vecs,
	uint32 vecCount)
{
	return B_ERROR;
}


void* memalign_etc(size_t alignment, size_t size, uint32 flags)
	{ return malloc(size); }
void free_etc(void* address, uint32 flags) { free(address); }


}	// extern "C"


void ConditionVariable::Init(const void* object, const char* type) {}
void ConditionVariable::Add(ConditionVariableEntry* entry) {}
int32 ConditionVariable::_Notify(bool all, status_t result) { return 0; }
ConditionVariableEntry::ConditionVariableEntry() {}
ConditionVariableEntry::~ConditionVariableEntry() {}
status_t ConditionVariableEntry::Wait(uint32 flags, bigtime_t timeout)
	{ return B_ERROR; }


/*!	Only what IORequest looks at is set: there is no constructor of these to
	use here.
*/
static Thread*
current_thread()
{
	static uint64 threadBuffer[sizeof(Thread) / sizeof(uint64) + 1];
	static uint64 teamBuffer[sizeof(Team) / sizeof(uint64) + 1];
	Thread* thread = (Thread*)threadBuffer;
	thread->team = (Team*)teamBuffer;
	thread->team->id = 1;
	thread->id = 1;
	return thread;
}


// #pragma mark - the test


struct Controller {
	const char*			name;
	dma_restrictions	restrictions;
	generic_size_t		blockSize;
	uint32				bounceBuffers;
};

static const Controller kControllers[] = {
	{"AHCI", {0, 0, 2, 0, 512 * 1024, 168, 4 << 20, 0}, 512, 8},
	{"AHCI, 4K blocks", {0, 0, 2, 0, 512 * 1024, 168, 4 << 20, 0}, 4096, 8},
	{"AHCI, short table", {0, 0, 2, 0, 255 * 512, 32, 4 << 20, 0}, 512, 8},
	{"IDE", {0, 0xffffffff, 2, 65536, 255 * 512, 16, 65536, 0}, 512, 8},
	{"USB", {0, 0xffffffff, 4, 0, 1 << 20, 256, 65536, 0}, 512, 1},
	{"optical", {0, 0, 2, 0, 255 * 2048, 32, 4 << 20, 0}, 2048, 4},
};


static off_t
random_below(off_t limit)
{
	return (off_t)(((uint64)random() << 31 | random()) % limit);
}


/*!	What the hardware does. Checks the operation first. */
static void
run_operation(const Controller& controller, IOOperation& operation)
{
	const dma_restrictions& restrictions = controller.restrictions;
	const DMABuffer* buffer = operation.Buffer();
	const phys_addr_t highAddress = restrictions.high_address != 0
		? restrictions.high_address : ~(phys_addr_t)0;

	CHECK(operation.Offset() % controller.blockSize == 0);
	CHECK(operation.Length() % controller.blockSize == 0);
	CHECK(operation.Length() > 0);
	CHECK(operation.Length() <= restrictions.max_transfer_size);
	CHECK(buffer->VecCount() <= restrictions.max_segment_count);

	off_t offset = operation.Offset();
	const generic_io_vec* vecs = operation.Vecs();
	for (uint32 i = 0; i < operation.VecCount(); i++) {
		CHECK(vecs[i].length > 0);
		CHECK(vecs[i].length <= restrictions.max_segment_size);
		CHECK(vecs[i].base % restrictions.alignment == 0);
		CHECK(vecs[i].length % restrictions.alignment == 0);
		CHECK(vecs[i].base + vecs[i].length - 1 <= highAddress);
		if (restrictions.boundary != 0) {
			CHECK(vecs[i].base / restrictions.boundary
				== (vecs[i].base + vecs[i].length - 1)
					/ restrictions.boundary);
		}
		CHECK(offset + (off_t)vecs[i].length <= kDiskSize);

		if (operation.IsWrite()) {
			vm_memcpy_from_physical(sDisk + offset, vecs[i].base,
				vecs[i].length, false);
		} else {
			vm_memcpy_to_physical(vecs[i].base, sDisk + offset,
				vecs[i].length, false);
		}
		offset += vecs[i].length;
	}
	CHECK(offset == operation.Offset() + (off_t)operation.Length());
	operation.SetStatus(B_OK, operation.Length());
}


static void
check_buffers(DMAResource& resource)
{
	uint32 buffers, bounceBuffers;
	resource.GetFreeBufferCounts(buffers, bounceBuffers);
	CHECK(buffers == resource.BufferCount());
	CHECK(bounceBuffers == resource.BounceBufferCount());
	CHECK(sLocks == 0);
}


static void
finish_operation(DMAResource& resource, IORequest& request,
	IOOperation& operation)
{
	request.OperationFinished(&operation);
	resource.RecycleBuffer(operation.Buffer());
}


/*!	Makes a random request of whole pages (what the page writer, read-ahead
	and the block cache do), whole sectors, or any bytes.
*/
static void
random_range(off_t& offset, size_t& length, size_t& bufferOffset)
{
	static const size_t kUnits[] = {4096, 4096, 512, 1};
	size_t unit = kUnits[random_below(4)];
	size_t maxLength = random_below(4) == 0 ? 3 << 20 : 64 * 1024;
	length = (1 + random_below(maxLength / unit)) * unit;
	offset = random_below((kDiskSize - length) / unit + 1) * unit;
	bufferOffset = random_below((kBufferPages * B_PAGE_SIZE - length) / unit
		+ 1) * unit;
}


static uint32
test_requests(const Controller& controller, DMAResource& resource, int count)
{
	uint32 operations = 0;

	for (int i = 0; i < count; i++) {
		off_t offset;
		size_t length, bufferOffset;
		random_range(offset, length, bufferOffset);
		const bool isWrite = random_below(2) == 0;
		uint8* data = sPool + bufferOffset;

		snprintf(sWhat, sizeof(sWhat), "%s, request %d: %s %lld + %zu",
			controller.name, i, isWrite ? "write" : "read",
			(long long)offset, length);

		for (size_t j = 0; j < length; j++)
			data[j] = (uint8)(j * 7 + i);
		if (isWrite)
			memcpy(sExpectedDisk + offset, data, length);

		IORequest request;
		CHECK(request.Init(offset, (addr_t)data, length, isWrite, 0) == B_OK);
		CHECK(request.Buffer()->LockMemory(request.TeamID(), isWrite) == B_OK);

		off_t next = offset;
		while (request.RemainingBytes() > 0) {
			IOOperation operation;
			size_t maxLength = random_below(3) == 0
				? (1 + random_below(1024)) * controller.blockSize : 0;
			CHECK(resource.TranslateNext(&request, &operation, maxLength)
				== B_OK);
			CHECK(operation.OriginalOffset() == next);
			CHECK(operation.OriginalLength() > 0);
			next += operation.OriginalLength();
			if (next < offset + (off_t)length) {
				// split between physical blocks
				CHECK(next % 4096 == 0 || operation.Length() < 4096);
			}
			do {
				run_operation(controller, operation);
			} while (!operation.Finish());
			finish_operation(resource, request, operation);
			operations++;
		}
		CHECK(next == offset + (off_t)length);
		CHECK(request.Status() == B_OK);
		CHECK(request.TransferredBytes() == length);
		request.Buffer()->UnlockMemory(request.TeamID(), isWrite);

		if (isWrite) {
			// with a block before and after, which must not have changed
			off_t start = max_c(offset - 4096, 0);
			off_t end = min_c(offset + (off_t)length + 4096, kDiskSize);
			CHECK(memcmp(sDisk + start, sExpectedDisk + start, end - start)
				== 0);
		} else
			CHECK(memcmp(data, sExpectedDisk + offset, length) == 0);
		check_buffers(resource);
	}

	return operations;
}


/*!	Uses up the bounce buffers, and then goes on trying, as the I/O scheduler
	does while operations are in flight: it must not cost any buffers.
*/
static void
test_busy(const Controller& controller, DMAResource& resource)
{
	snprintf(sWhat, sizeof(sWhat), "%s, busy", controller.name);

	IOOperation operations[8];
	IORequest requests[8];
	uint32 count = 0;
	status_t status = B_OK;
	for (uint32 i = 0; i < 8; i++) {
		// an odd address always needs the bounce buffer
		CHECK(requests[i].Init(0, (addr_t)sPool + 1, 4096, false, 0) == B_OK);
		requests[i].Buffer()->LockMemory(1, false);
	}
	while (count < 8) {
		status = resource.TranslateNext(&requests[count], &operations[count],
			0);
		if (status != B_OK)
			break;
		count++;
	}
	if (count < 8) {
		CHECK(status == B_BUSY);
		CHECK(count == resource.BounceBufferCount());
	}

	IORequest request;
	CHECK(request.Init(0, (addr_t)sPool + 1, 4096, false, 0) == B_OK);
	request.Buffer()->LockMemory(1, false);
	if (count == resource.BounceBufferCount()) {
		for (uint32 i = 0; i < 4 * resource.BufferCount(); i++) {
			IOOperation operation;
			CHECK(resource.TranslateNext(&request, &operation, 0) == B_BUSY);
		}
		uint32 buffers, bounceBuffers;
		resource.GetFreeBufferCounts(buffers, bounceBuffers);
		CHECK(buffers == resource.BufferCount() - count);
	}

	for (uint32 i = 0; i < count; i++) {
		run_operation(controller, operations[i]);
		CHECK(operations[i].Finish());
		finish_operation(resource, requests[i], operations[i]);
	}
	for (uint32 i = 0; i < 8; i++)
		requests[i].Buffer()->UnlockMemory(1, false);

	IOOperation operation;
	CHECK(resource.TranslateNext(&request, &operation, 0) == B_OK);
	run_operation(controller, operation);
	CHECK(operation.Finish());
	finish_operation(resource, request, operation);
	request.Buffer()->UnlockMemory(1, false);
	check_buffers(resource);
}


static void
test_failures(const Controller& controller, DMAResource& resource)
{
	for (uint32 i = 0; i < 2 * resource.BufferCount(); i++) {
		const bool failCopy = i % 2 == 0;
		snprintf(sWhat, sizeof(sWhat), "%s, failing %s", controller.name,
			failCopy ? "copy" : "translation");

		IORequest request;
		CHECK(request.Init(0, (addr_t)sPool + 1, 16384, true, 0) == B_OK);
		request.Buffer()->LockMemory(1, true);
		sFailCopy = failCopy;
		sFailMemoryMap = failCopy ? 0 : 2;

		IOOperation operation;
		CHECK(resource.TranslateNext(&request, &operation, 0) < B_OK);
		operation.SetParent(NULL);
		sFailCopy = false;
		sFailMemoryMap = 0;

		CHECK(request.RemainingBytes() == 16384);
		check_buffers(resource);

		// and how the I/O scheduler gives up on it
		request.Abort(B_BAD_ADDRESS);
		CHECK(request.IsFinished() && request.Status() == B_BAD_ADDRESS);
		CHECK(request.IsPartialTransfer() && request.TransferredBytes() == 0);
		request.Buffer()->UnlockMemory(1, true);
	}
}


int
main(int argc, char** argv)
{
	const int requests = argc > 1 ? atoi(argv[1]) : 300;
	srandom(argc > 2 ? atoi(argv[2]) : 1);
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(120);
		// a request that makes no progress must not hang the test

	sPool = (uint8*)memalign(B_PAGE_SIZE, kPoolPages * B_PAGE_SIZE);
	sDisk = (uint8*)malloc(kDiskSize);
	sExpectedDisk = (uint8*)malloc(kDiskSize);
	CHECK(sPool != NULL && sDisk != NULL && sExpectedDisk != NULL);
	for (off_t i = 0; i < kDiskSize; i++)
		sDisk[i] = sExpectedDisk[i] = (uint8)(i ^ i >> 9 ^ i >> 17);

	// Physical memory in pieces: two pages of three are contiguous, and a few
	// runs are larger or above 4 GiB.
	phys_addr_t physical = kPhysicalBase;
	for (size_t i = 0; i < kPoolPages; i++) {
		if (i >= kBufferPages) {
			// bounce buffers are contiguous
			sPhysicalPages[i] = kPhysicalBase * 2 + i * B_PAGE_SIZE;
			continue;
		}
		if (i % 3 == 2 && i / 100 % 3 != 1)
			physical += B_PAGE_SIZE;
		sPhysicalPages[i] = physical + (i / 200 % 2 == 1
			? kFarPhysicalBase : 0);
		physical += B_PAGE_SIZE;
	}

	for (size_t i = 0; i < B_COUNT_OF(kControllers); i++) {
		const Controller& controller = kControllers[i];
		snprintf(sWhat, sizeof(sWhat), "%s", controller.name);
		sNextBouncePage = kBufferPages;

		DMAResource resource;
		CHECK(resource.Init(controller.restrictions, controller.blockSize, 32,
			controller.bounceBuffers) == B_OK);
		uint32 operations = test_requests(controller, resource, requests);
		test_busy(controller, resource);
		test_failures(controller, resource);
		printf("dma_translate_test: %s: %d requests in %" B_PRIu32
			" operations, no buffer lost\n", controller.name, requests,
			operations);
	}

	puts("dma_translate_test: passed");
	return 0;
}
