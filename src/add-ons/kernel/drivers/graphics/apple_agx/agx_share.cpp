/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Buffers, sync objects and sync files as file descriptors (ABI 3,
 * apple_agx_haiku.h; airos-works/haiku#290): Linux' PRIME, syncobj file
 * descriptors and sync files, for Vulkan's external memory, semaphore and
 * fence file descriptors and for buffers shared between processes and
 * between OpenGL and Vulkan.
 *
 * Haiku has no anonymous files, but a driver can make a file descriptor of
 * its own: alloc_fd() with the driver's fd_ops, which the kernel publishes
 * into the caller's table (new_fd_user()) and passes on like any other
 * (dup(), fork(), SCM_RIGHTS), holding the driver's module while it lives
 * (mali_csf's sync file descriptors were the first). Importing one looks
 * the number up in the caller's own table (get_fd()) and takes it only if
 * its fd_ops are this driver's: the descriptor is the capability, as on
 * Linux, so no other team can name a buffer it was not given, and there is
 * no secret to guess or leak.
 *
 * Locking: the objects are the driver's, under its lock; the descriptor
 * tables have their own. They never nest here: a descriptor is made under
 * the lock and published after it, and an imported one is looked up before
 * it and let go of after it (its last put_fd() frees the object, which
 * takes the lock).
 */


#include "agx_driver.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <KernelExport.h>
#include <Select.h>
#include <kernel.h>
#include <team.h>
#include <thread.h>
#include <fs/fd.h>
#include <util/AutoLock.h>

#include <graphics/apple_agx/drm.h>


#define TRACE_ALWAYS(x...)	dprintf("apple_agx: " x)


namespace agx {


//	#pragma mark - the descriptors' hooks


static inline AgxObjectFd*
object_of(file_descriptor* descriptor)
{
	return (AgxObjectFd*)descriptor->cookie;
}


static status_t
object_close(file_descriptor* descriptor)
{
	return B_OK;
}


static void
object_free(file_descriptor* descriptor)
{
	AgxObjectFd* object = object_of(descriptor);
	object->agx->ObjectFdFree(object);
}


static status_t
object_ioctl(file_descriptor* descriptor, ulong op, void* buffer,
	size_t length)
{
	AgxObjectFd* object = object_of(descriptor);
	return object->agx->ObjectFdControl(object, op, buffer, length);
}


static off_t
object_seek(file_descriptor* descriptor, off_t pos, int seekType)
{
	AgxObjectFd* object = object_of(descriptor);
	return object->agx->ObjectFdSeek(object, pos, seekType);
}


static status_t
object_select(file_descriptor* descriptor, uint8 event, selectsync* sync)
{
	AgxObjectFd* object = object_of(descriptor);
	return object->agx->ObjectFdSelect(object, event, sync);
}


static status_t
object_deselect(file_descriptor* descriptor, uint8 event, selectsync* sync)
{
	AgxObjectFd* object = object_of(descriptor);
	return object->agx->ObjectFdDeselect(object, event, sync);
}


static status_t
object_read_stat(file_descriptor* descriptor, struct stat* stat)
{
	AgxObjectFd* object = object_of(descriptor);
	return object->agx->ObjectFdStat(object, stat);
}


static fd_ops sObjectOps = {
	object_close,
	object_free,
	NULL,	// read
	NULL,	// write
	NULL,	// readv
	NULL,	// writev
	object_seek,
	object_ioctl,
	NULL,	// set_flags
	object_select,
	object_deselect,
	NULL,	// read_dir
	NULL,	// rewind_dir
	object_read_stat,
	NULL,	// write_stat
	NULL,	// select_events
	NULL,	// deselect_events
};


/*!	The object behind file descriptor \a fd of the calling team, if it is
	one of this driver's of \a kind: referenced until the destructor (which
	must run without the driver's lock, so declare it before the locker).
*/
class ObjectReference {
public:
	ObjectReference()
		: fDescriptor(NULL)
	{
	}

	~ObjectReference()
	{
		if (fDescriptor != NULL)
			put_fd(fDescriptor);
	}

	status_t SetTo(int fd, uint32 kind)
	{
		if (fd < 0)
			return EBADF;
		fDescriptor = get_fd(get_current_io_context(false), fd);
		if (fDescriptor == NULL)
			return EBADF;
		if (fDescriptor->ops != &sObjectOps
			|| object_of(fDescriptor)->kind != kind)
			return EINVAL;
		return B_OK;
	}

	AgxObjectFd* Object() const
	{
		return object_of(fDescriptor);
	}

private:
	file_descriptor*	fDescriptor;
};


static inline bool
user_range(const void* address, size_t size)
{
	return address != NULL && IS_USER_ADDRESS(address)
		&& IS_USER_ADDRESS((const uint8*)address + size - 1);
}


//	#pragma mark - objects


//!	Under the lock.
AgxObjectFd*
AppleAGX::_NewObject(uint32 kind)
{
	AgxObjectFd* object = (AgxObjectFd*)calloc(1, sizeof(AgxObjectFd));
	if (object == NULL)
		return NULL;
	object->agx = this;
	object->kind = kind;
	fObjectFds++;
	return object;
}


//!	Without the lock: what the object holds let go of, the object freed.
void
AppleAGX::_PutObject(AgxObjectFd* object)
{
	MutexLocker locker(fLock);
	if (object->watched) {
		AgxObjectFd** link = &fWatched;
		while (*link != NULL && *link != object)
			link = &(*link)->next_watched;
		if (*link == object)
			*link = object->next_watched;
		object->watched = false;
	}
	while (AgxSelector* selector = object->selectors) {
		object->selectors = selector->next;
		free(selector);
	}
	if (object->bo != NULL)
		_ReleaseBo(NULL, object->bo);
	syncobj_put(object->syncobj);
	fence_put(object->fence);
	fObjectFds--;
	locker.Unlock();
	free(object);
}


void
AppleAGX::ObjectFdFree(AgxObjectFd* object)
{
	_PutObject(object);
}


/*!	Without the lock: \a object (made by _NewObject(), owned by the call
	from now on) as a new file descriptor of the calling team, its number
	written to \a userFd (in user memory) before anyone can see it, and
	returned in \a _fd. \a flags: O_CLOEXEC or 0.
*/
status_t
AppleAGX::_PublishObject(AgxObjectFd* object, int flags, int32* userFd,
	int32& _fd)
{
	if (!user_range(userFd, sizeof(int32))) {
		_PutObject(object);
		return EFAULT;
	}
	file_descriptor* descriptor = alloc_fd();
	if (descriptor == NULL) {
		_PutObject(object);
		return ENOMEM;
	}
	// the driver's code stays while the descriptor lives (the device
	// module is in the driver's image)
	status_t status = fd_hold_module(descriptor, APPLE_AGX_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		put_fd(descriptor);
		_PutObject(object);
		return status;
	}
	descriptor->ops = &sObjectOps;
	descriptor->cookie = object;
	descriptor->open_mode = O_RDWR | (flags & O_CLOEXEC);
	int fd = new_fd_user(get_current_io_context(false), descriptor,
		flags & O_CLOEXEC, (int*)userFd);
	if (fd < 0) {
		// frees the object (object_free())
		put_fd(descriptor);
		return fd;
	}
	_fd = fd;
	return B_OK;
}


/*!	A buffer that leaves its file: from now on every file's reference waits
	for that file's jobs (agx_sync.h, buffer_release()), this one's too,
	whose jobs submitted until now may use it.
*/
status_t
AppleAGX::_ShareBo(AgxFile* file, AgxBo* bo)
{
	if (bo->shared)
		return B_OK;
	bo->shared = true;
	bo->id = ++fNextBoId;
	fSharedBos++;
	// a reference let go of the way a shared one is
	bo->refs++;
	_ReleaseBo(file, bo);
	return B_OK;
}


uint32
AppleAGX::_FindBoHandle(AgxFile* file, AgxBo* bo)
{
	for (uint32 i = 0; i < file->bo_count; i++) {
		if (file->bos[i] == bo)
			return i + 1;
	}
	return 0;
}


//	#pragma mark - the device's requests


/*!	DRM_IOCTL_PRIME_HANDLE_TO_FD, _FD_TO_HANDLE, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD,
	_FD_TO_HANDLE: \a data is the request's structure in the kernel (copied
	back by the caller), \a user the caller's.
*/
status_t
AppleAGX::_ObjectRequest(AgxFile* file, uint32 nr, void* data, void* user)
{
	{
		MutexLocker locker(fLock);
		if (fState != STATE_INITIALIZED && fState != STATE_CRASHED)
			return ENODEV;
	}

	switch (nr) {
		case APPLE_AGX_HAIKU_NR_PRIME_HANDLE_TO_FD:
		{
			drm_prime_handle& args = *(drm_prime_handle*)data;
			if ((args.flags & ~(uint32)(O_CLOEXEC | O_ACCMODE)) != 0)
				return EINVAL;
			AgxObjectFd* object;
			{
				MutexLocker locker(fLock);
				AgxBo* bo = lookup_handle(file->bos, file->bo_count,
					args.handle);
				if (bo == NULL)
					return ENOENT;
				// asahi.rs: private buffers stay in their VM
				if (bo->frame_buffer || bo->memory == NULL
					|| (bo->flags & DRM_ASAHI_GEM_VM_PRIVATE) != 0)
					return EINVAL;
				object = _NewObject(AGX_OBJECT_BUFFER);
				if (object == NULL)
					return ENOMEM;
				_ShareBo(file, bo);
				bo->refs++;
				object->bo = bo;
			}
			int32 fd;
			status_t status = _PublishObject(object, args.flags & O_CLOEXEC,
				(int32*)((uint8*)user + offsetof(drm_prime_handle, fd)), fd);
			if (status != B_OK)
				return status;
			args.fd = fd;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_PRIME_FD_TO_HANDLE:
		{
			drm_prime_handle& args = *(drm_prime_handle*)data;
			ObjectReference reference;
			status_t status = reference.SetTo(args.fd, AGX_OBJECT_BUFFER);
			if (status != B_OK)
				return status;
			MutexLocker locker(fLock);
			AgxBo* bo = reference.Object()->bo;
			// the handle the file has for it already, as Linux
			uint32 handle = _FindBoHandle(file, bo);
			if (handle == 0) {
				handle = add_handle(file->bos, file->bo_count, bo);
				if (handle == 0)
					return ENOMEM;
				bo->refs++;
			}
			args.handle = handle;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_HANDLE_TO_FD:
		{
			drm_syncobj_handle& args = *(drm_syncobj_handle*)data;
			bool syncFile = (args.flags
				& DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE) != 0;
			bool timeline = (args.flags
				& DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_TIMELINE) != 0;
			if ((args.flags & ~(uint32)(
					DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE
					| DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_TIMELINE)) != 0
				|| (timeline && !syncFile) || args.pad != 0)
				return EINVAL;
			AgxObjectFd* object;
			{
				MutexLocker locker(fLock);
				AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
					file->syncobj_count, args.handle);
				if (syncobj == NULL)
					return ENOENT;
				if (syncFile) {
					// its fence now (drm_syncobj_export_sync_file())
					AgxFence* fence;
					status_t status = syncobj_fence(syncobj,
						timeline ? args.point : 0, &fence);
					if (status != B_OK)
						return status;
					object = _NewObject(AGX_OBJECT_SYNC_FILE);
					if (object == NULL) {
						fence_put(fence);
						return ENOMEM;
					}
					object->fence = fence;
				} else {
					object = _NewObject(AGX_OBJECT_SYNCOBJ);
					if (object == NULL)
						return ENOMEM;
					object->syncobj = syncobj_get(syncobj);
				}
			}
			int32 fd;
			// Linux' are close-on-exec always
			status_t status = _PublishObject(object, O_CLOEXEC,
				(int32*)((uint8*)user + offsetof(drm_syncobj_handle, fd)), fd);
			if (status != B_OK)
				return status;
			args.fd = fd;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_FD_TO_HANDLE:
		{
			drm_syncobj_handle& args = *(drm_syncobj_handle*)data;
			bool syncFile = (args.flags
				& DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE) != 0;
			bool timeline = (args.flags
				& DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_TIMELINE) != 0;
			if ((args.flags & ~(uint32)(
					DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE
					| DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_TIMELINE)) != 0
				|| (timeline && !syncFile) || args.pad != 0)
				return EINVAL;
			ObjectReference reference;
			status_t status = reference.SetTo(args.fd,
				syncFile ? AGX_OBJECT_SYNC_FILE : AGX_OBJECT_SYNCOBJ);
			if (status != B_OK)
				return status;
			MutexLocker locker(fLock);
			AgxObjectFd* object = reference.Object();
			if (syncFile) {
				// into the file's sync object args.handle
				// (drm_syncobj_import_sync_file_fence())
				AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
					file->syncobj_count, args.handle);
				if (syncobj == NULL)
					return ENOENT;
				if (timeline)
					status = syncobj_add_point(syncobj, args.point,
						object->fence);
				else
					syncobj_replace(syncobj, object->fence);
				fChanged.NotifyAll();
				return status;
			}
			uint32 handle = add_handle(file->syncobjs, file->syncobj_count,
				object->syncobj);
			if (handle == 0)
				return ENOMEM;
			syncobj_get(object->syncobj);
			args.handle = handle;
			return B_OK;
		}
	}
	return EINVAL;
}


//	#pragma mark - the descriptors' requests


status_t
AppleAGX::ObjectFdControl(AgxObjectFd* object, uint32 op, void* buffer,
	size_t length)
{
	uint32 group = APPLE_AGX_HAIKU_IOC_GROUP(op);
	uint32 nr = APPLE_AGX_HAIKU_IOC_NR(op);
	if (object->kind == AGX_OBJECT_SYNC_FILE
		&& group == APPLE_AGX_HAIKU_SYNC_FILE_GROUP)
		return _SyncFileRequest(object, nr, buffer, length);
	if (object->kind == AGX_OBJECT_BUFFER
		&& group == APPLE_AGX_HAIKU_DMA_BUF_GROUP)
		return _BufferFdRequest(object, nr, buffer, length);
	return B_DEV_INVALID_IOCTL;
}


//!	SYNC_IOC_MERGE, SYNC_IOC_FILE_INFO (sync_file.h)
status_t
AppleAGX::_SyncFileRequest(AgxObjectFd* object, uint32 nr, void* user,
	size_t length)
{
	switch (nr) {
		case APPLE_AGX_HAIKU_SYNC_MERGE:
		{
			apple_agx_haiku_sync_merge args;
			if (!user_range(user, sizeof(args))
				|| user_memcpy(&args, user, sizeof(args)) != B_OK)
				return EFAULT;
			if (args.flags != 0 || args.pad != 0)
				return EINVAL;
			ObjectReference other;
			status_t status = other.SetTo(args.fd2, AGX_OBJECT_SYNC_FILE);
			if (status != B_OK)
				return status;
			AgxObjectFd* merged;
			{
				MutexLocker locker(fLock);
				AgxFence* fences[2] = { object->fence, other.Object()->fence };
				AgxFence* fence;
				status = fence_merge(fences, 2, &fence);
				if (status != B_OK)
					return status;
				merged = _NewObject(AGX_OBJECT_SYNC_FILE);
				if (merged == NULL) {
					fence_put(fence);
					return ENOMEM;
				}
				merged->fence = fence;
			}
			int32 fd;
			return _PublishObject(merged, O_CLOEXEC, (int32*)((uint8*)user
				+ offsetof(apple_agx_haiku_sync_merge, fence)), fd);
		}

		case APPLE_AGX_HAIKU_SYNC_FILE_INFO:
		{
			apple_agx_haiku_sync_file_info info;
			if (!user_range(user, sizeof(info))
				|| user_memcpy(&info, user, sizeof(info)) != B_OK)
				return EFAULT;
			if (info.flags != 0 || info.pad != 0)
				return EINVAL;
			apple_agx_haiku_sync_fence_info fences[16];
			uint32 count;
			{
				MutexLocker locker(fLock);
				AgxFence* fence = object->fence;
				bool done = fence_done(fence);
				status_t error = fence_error(fence);
				info.status = !done ? 0 : error != B_OK ? error : 1;
				count = fence_count(fence);
				if (info.num_fences != 0) {
					if (info.num_fences < count)
						return EINVAL;
					if (count > B_COUNT_OF(fences))
						return E2BIG;
					for (uint32 i = 0; i < count; i++) {
						AgxFence* leaf = fence != NULL
							&& fence->child_count > 0
								? fence->children[i] : fence;
						apple_agx_haiku_sync_fence_info& entry = fences[i];
						memset(&entry, 0, sizeof(entry));
						strlcpy(entry.obj_name, "apple_agx",
							sizeof(entry.obj_name));
						strlcpy(entry.driver_name, "apple_agx",
							sizeof(entry.driver_name));
						entry.status = !fence_done(leaf) ? 0
							: fence_error(leaf) != B_OK ? fence_error(leaf)
							: 1;
					}
				}
			}
			if (info.num_fences != 0) {
				void* list = (void*)(addr_t)info.sync_fence_info;
				size_t size = count * sizeof(fences[0]);
				if (!user_range(list, size)
					|| user_memcpy(list, fences, size) != B_OK)
					return EFAULT;
			}
			strlcpy(info.name, "apple_agx", sizeof(info.name));
			info.num_fences = count;
			return user_memcpy(user, &info, sizeof(info)) == B_OK
				? B_OK : EFAULT;
		}
	}
	return B_DEV_INVALID_IOCTL;
}


/*!	DMA_BUF_IOCTL_EXPORT_SYNC_FILE, DMA_BUF_IOCTL_IMPORT_SYNC_FILE: the
	buffer's reservation (implicit sync); DMA_BUF_IOCTL_SYNC and
	DMA_BUF_SET_NAME do nothing (dma-buf.h).
*/
status_t
AppleAGX::_BufferFdRequest(AgxObjectFd* object, uint32 nr, void* user,
	size_t length)
{
	switch (nr) {
		case APPLE_AGX_HAIKU_DMA_BUF_SYNC:
		case APPLE_AGX_HAIKU_DMA_BUF_SET_NAME:
			// the GPU is coherent with the CPU's caches
			return B_OK;

		case APPLE_AGX_HAIKU_DMA_BUF_EXPORT_SYNC_FILE:
		case APPLE_AGX_HAIKU_DMA_BUF_IMPORT_SYNC_FILE:
		{
			apple_agx_haiku_dma_buf_sync_file args;
			if (!user_range(user, sizeof(args))
				|| user_memcpy(&args, user, sizeof(args)) != B_OK)
				return EFAULT;
			const uint32 kReadWrite = APPLE_AGX_HAIKU_DMA_BUF_SYNC_READ
				| APPLE_AGX_HAIKU_DMA_BUF_SYNC_WRITE;
			if (args.flags == 0 || (args.flags & ~kReadWrite) != 0)
				return EINVAL;
			bool write = (args.flags & APPLE_AGX_HAIKU_DMA_BUF_SYNC_WRITE) != 0;

			if (nr == APPLE_AGX_HAIKU_DMA_BUF_IMPORT_SYNC_FILE) {
				ObjectReference syncFile;
				status_t status = syncFile.SetTo(args.fd,
					AGX_OBJECT_SYNC_FILE);
				if (status != B_OK)
					return status;
				MutexLocker locker(fLock);
				return resv_add(object->bo->resv, syncFile.Object()->fence,
					write);
			}

			AgxObjectFd* exported;
			{
				MutexLocker locker(fLock);
				AgxFence* fence;
				status_t status = resv_fence(object->bo->resv, write, &fence);
				if (status != B_OK)
					return status;
				exported = _NewObject(AGX_OBJECT_SYNC_FILE);
				if (exported == NULL) {
					fence_put(fence);
					return ENOMEM;
				}
				exported->fence = fence;
			}
			int32 fd;
			return _PublishObject(exported, O_CLOEXEC, (int32*)((uint8*)user
				+ offsetof(apple_agx_haiku_dma_buf_sync_file, fd)), fd);
		}
	}
	return B_DEV_INVALID_IOCTL;
}


//!	dma_buf_llseek(): SEEK_END gives the size, SEEK_SET 0, nothing else.
off_t
AppleAGX::ObjectFdSeek(AgxObjectFd* object, off_t pos, int seekType)
{
	if (object->kind != AGX_OBJECT_BUFFER)
		return ESPIPE;
	if (pos != 0)
		return EINVAL;
	if (seekType == SEEK_END)
		return object->bo->size;
	if (seekType == SEEK_SET)
		return 0;
	return EINVAL;
}


status_t
AppleAGX::ObjectFdStat(AgxObjectFd* object, struct stat* stat)
{
	memset(stat, 0, sizeof(*stat));
	stat->st_mode = S_IFCHR | S_IRUSR | S_IWUSR;
	stat->st_nlink = 1;
	stat->st_blksize = B_PAGE_SIZE;
	MutexLocker locker(fLock);
	switch (object->kind) {
		case AGX_OBJECT_BUFFER:
			// the buffer's, the same for all its descriptors
			stat->st_ino = object->bo->id;
			stat->st_size = object->bo->size;
			break;
		default:
			stat->st_ino = (ino_t)(addr_t)object;
			break;
	}
	return B_OK;
}


//	#pragma mark - select(), poll()


//!	Under the lock.
bool
AppleAGX::_ObjectReady(AgxObjectFd* object, uint8 event)
{
	switch (object->kind) {
		case AGX_OBJECT_SYNC_FILE:
			return fence_done(object->fence);
		case AGX_OBJECT_BUFFER:
			// reading waits for writers, writing for everyone
			return resv_idle(object->bo->resv, event == B_SELECT_WRITE);
	}
	return true;
}


/*!	A sync file is readable once signaled (sync_file_poll()), a buffer
	readable when no writer is pending and writable when nothing is
	(dma_buf_poll()); a sync object's descriptor is always ready, as on
	Linux, where it has no poll().
*/
status_t
AppleAGX::ObjectFdSelect(AgxObjectFd* object, uint8 event, selectsync* sync)
{
	bool supported;
	switch (object->kind) {
		case AGX_OBJECT_SYNC_FILE:
			supported = event == B_SELECT_READ;
			break;
		default:
			supported = event == B_SELECT_READ || event == B_SELECT_WRITE;
			break;
	}
	if (!supported)
		return B_BAD_VALUE;

	MutexLocker locker(fLock);
	if (_ObjectReady(object, event)) {
		notify_select_event(sync, event);
		return B_OK;
	}
	AgxSelector* selector = (AgxSelector*)malloc(sizeof(AgxSelector));
	if (selector == NULL)
		return B_NO_MEMORY;
	selector->sync = sync;
	selector->event = event;
	selector->next = object->selectors;
	object->selectors = selector;
	if (!object->watched) {
		object->watched = true;
		object->next_watched = fWatched;
		fWatched = object;
	}
	return B_OK;
}


status_t
AppleAGX::ObjectFdDeselect(AgxObjectFd* object, uint8 event,
	selectsync* sync)
{
	MutexLocker locker(fLock);
	AgxSelector** link = &object->selectors;
	while (*link != NULL) {
		AgxSelector* selector = *link;
		if (selector->sync == sync && selector->event == event) {
			*link = selector->next;
			free(selector);
			break;
		}
		link = &selector->next;
	}
	if (object->selectors == NULL && object->watched) {
		AgxObjectFd** watched = &fWatched;
		while (*watched != NULL && *watched != object)
			watched = &(*watched)->next_watched;
		if (*watched == object)
			*watched = object->next_watched;
		object->watched = false;
	}
	return B_OK;
}


//!	Under the lock: the selectors whose objects are ready now are notified.
void
AppleAGX::_NotifySelectors()
{
	AgxObjectFd** link = &fWatched;
	while (*link != NULL) {
		AgxObjectFd* object = *link;
		AgxSelector** selectorLink = &object->selectors;
		while (*selectorLink != NULL) {
			AgxSelector* selector = *selectorLink;
			if (_ObjectReady(object, selector->event)) {
				notify_select_event(selector->sync, selector->event);
				*selectorLink = selector->next;
				free(selector);
			} else
				selectorLink = &selector->next;
		}
		if (object->selectors == NULL) {
			*link = object->next_watched;
			object->watched = false;
		} else
			link = &object->next_watched;
	}
}


//!	Under the lock: fences were signaled.
void
AppleAGX::_SignalChanged()
{
	fChanged.NotifyAll();
	if (fWatched != NULL)
		_NotifySelectors();
}


}	// namespace agx
