/*
 * Distributed under the terms of the MIT License.
 */


/*! A disk that keeps the first operation outstanding. Opening
	/dev/misc/io_scheduler_refill must let a later read finish first, but
	eventually stop admitting new work until the old operation completes.
	Install this test driver under drivers/dev/misc on a test system.
*/


#include <Drivers.h>
#include <KernelExport.h>
#include <device_manager.h>

#include "dma_resources.h"
#include "IORequest.h"
#include "IOSchedulerSimple.h"


int32 api_version = B_CUR_DRIVER_API_VERSION;
static const char* sDevices[] = { "misc/io_scheduler_refill", NULL };


struct TestDisk {
	IOSchedulerSimple* scheduler;
	IOOperation* held;
	sem_id started;

	static status_t Submit(void* cookie, IOOperation* operation)
	{
		TestDisk* disk = (TestDisk*)cookie;
		if (operation->Offset() == 0) {
			disk->held = operation;
			release_sem(disk->started);
		} else {
			disk->scheduler->OperationCompleted(operation, B_OK,
				operation->Length());
		}
		return B_OK;
	}

	status_t Run(bool write)
	{
		// The driver never transfers data. Use a physical vector so there
		// is no user address space to lock.
		IORequest first;
		status_t status = first.Init(0, B_PAGE_SIZE, 512, write,
			B_PHYSICAL_IO_REQUEST);
		if (status != B_OK)
			return status;
		status = scheduler->ScheduleRequest(&first);
		if (status != B_OK)
			return status;
		acquire_sem(started);

		for (int i = 0; i < 128; i++) {
			IORequest next;
			status = next.Init((i + 1) * 512, B_PAGE_SIZE, 512, false,
				B_PHYSICAL_IO_REQUEST);
			if (status != B_OK)
				break;
			status = scheduler->ScheduleRequest(&next);
			if (status != B_OK)
				break;
			status = next.Wait(B_RELATIVE_TIMEOUT, 500000);
			if (status == B_TIMED_OUT) {
				scheduler->OperationCompleted(held, B_OK, held->Length());
				status = first.Wait();
				status_t nextStatus = next.Wait();
				dprintf("io_scheduler_refill: %d reads passed the first %s\n",
					i, write ? "write" : "read");
				return status == B_OK && nextStatus == B_OK
					&& (write ? i == 0 : i > 1) ? B_OK : B_ERROR;
			}
			if (status != B_OK)
				break;
		}

		scheduler->OperationCompleted(held, B_OK, held->Length());
		first.Wait();
		return B_ERROR;
	}
};


static status_t
test_open(const char* name, uint32 flags, void** cookie)
{
	dma_restrictions restrictions = {};
	restrictions.max_segment_size = B_PAGE_SIZE;
	DMAResource resource;
	status_t status = resource.Init(restrictions, 512, 4, 1);
	if (status != B_OK)
		return status;
	IOSchedulerSimple scheduler(&resource);
	status = scheduler.Init("refill test");
	if (status != B_OK)
		return status;
	TestDisk disk = { &scheduler, NULL, create_sem(0, "first read started") };
	if (disk.started < 0)
		return disk.started;
	scheduler.SetCallback(TestDisk::Submit, &disk);
	status = disk.Run(false);
	if (status == B_OK)
		status = disk.Run(true);
	delete_sem(disk.started);
	*cookie = NULL;
	return status;
}


static status_t
test_close(void* cookie)
{
	return B_OK;
}


static status_t
test_read(void* cookie, off_t offset, void* buffer, size_t* length)
{
	*length = 0;
	return B_OK;
}


static device_hooks sHooks = {
	test_open, test_close, test_close, NULL, test_read
};


status_t init_hardware() { return B_OK; }
status_t init_driver() { return B_OK; }
void uninit_driver() {}
const char** publish_devices() { return sDevices; }
device_hooks* find_device(const char* name) { return &sHooks; }
