/*
 * Copyright 2009-2011, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2018, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


//! Operations on file descriptors


#include <fd.h>

#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include <OS.h>
#include <module.h>

#include <AutoDeleter.h>
#include <AutoDeleterDrivers.h>
#include <BytePointer.h>
#include <StackOrHeapArray.h>

#include <syscalls.h>
#include <syscall_restart.h>
#include <slab/Slab.h>
#include <util/AutoLock.h>
#include <util/iovec_support.h>
#include <util/ThreadAutoLock.h>
#include <vfs.h>
#include <wait_for_objects.h>

#include "vfs_tracing.h"


//#define TRACE_FD
#ifdef TRACE_FD
#	define TRACE(x) dprintf x
#else
#	define TRACE(x)
#endif


static const size_t kMaxReadDirBufferSize = B_PAGE_SIZE * 2;

extern object_cache* sFileDescriptorCache;


static struct file_descriptor* get_fd_locked(const struct io_context* context,
	int fd);
static struct file_descriptor* remove_fd_locked(struct io_context* context, int fd);
static void deselect_select_infos(file_descriptor* descriptor,
	select_info* infos, bool putSyncObjects);


//	#pragma mark - General fd routines


#ifdef DEBUG
void dump_fd(int fd, struct file_descriptor* descriptor);

void
dump_fd(int fd,struct file_descriptor* descriptor)
{
	dprintf("fd[%d] = %p: ref_count = %" B_PRId32 ", ops "
		"= %p, u.vnode = %p, u.mount = %p, cookie = %p, open_mode = %" B_PRIx32
		", pos = %" B_PRId64 "\n",
		fd, descriptor, descriptor->ref_count,
		descriptor->ops, descriptor->u.vnode, descriptor->u.mount,
		descriptor->cookie, descriptor->open_mode, descriptor->pos);
}
#endif


/*! Allocates and initializes a new file_descriptor.
*/
struct file_descriptor*
alloc_fd(void)
{
	file_descriptor* descriptor
		= (file_descriptor*)object_cache_alloc(sFileDescriptorCache, 0);
	if (descriptor == NULL)
		return NULL;

	descriptor->u.vnode = NULL;
	descriptor->cookie = NULL;
	descriptor->ref_count = 1;
	descriptor->open_count = 0;
	descriptor->open_mode = 0;
	descriptor->pos = -1;
	descriptor->ops = NULL;
	descriptor->module = NULL;

	return descriptor;
}


bool
fd_close_on_exec(const struct io_context* context, int fd)
{
	ASSERT_READ_LOCKED_RW_LOCK(&context->lock);

	return CHECK_BIT(context->fds_close_on_exec[fd / 8], fd & 7) ? true : false;
}


void
fd_set_close_on_exec(struct io_context* context, int fd, bool closeFD)
{
	ASSERT_WRITE_LOCKED_RW_LOCK(&context->lock);

	if (closeFD)
		context->fds_close_on_exec[fd / 8] |= (1 << (fd & 7));
	else
		context->fds_close_on_exec[fd / 8] &= ~(1 << (fd & 7));
}


bool
fd_close_on_fork(const struct io_context* context, int fd)
{
	ASSERT_READ_LOCKED_RW_LOCK(&context->lock);

	return CHECK_BIT(context->fds_close_on_fork[fd / 8], fd & 7) ? true : false;
}


void
fd_set_close_on_fork(struct io_context* context, int fd, bool closeFD)
{
	ASSERT_WRITE_LOCKED_RW_LOCK(&context->lock);

	if (closeFD)
		context->fds_close_on_fork[fd / 8] |= (1 << (fd & 7));
	else
		context->fds_close_on_fork[fd / 8] &= ~(1 << (fd & 7));
}


/*!	Searches a free slot in the FD table of the provided I/O context, and
	inserts the specified descriptor into it.
*/
static int
new_fd_internal(struct io_context* context, struct file_descriptor* descriptor,
	int firstIndex, int flags, int* userFD, bool duplicate = false)
{
	WriteLocker locker(context->lock);
	if (firstIndex < 0 || (uint32)firstIndex >= context->table_size)
		return B_BAD_VALUE;

	// A nonzero minimum (F_DUPFD) may skip holes. Advance the hint only
	// if we searched the whole potentially free prefix and publish the FD.
	uint32 slot = max_c((uint32)firstIndex, context->first_free_hint);
	while (slot < context->table_size && context->fds[slot] != NULL)
		slot++;
	if (slot >= context->table_size)
		return B_NO_MORE_FDS;

	int fd = slot;
	if (userFD != NULL && user_memcpy(userFD, &fd, sizeof(fd)) != B_OK)
		return B_BAD_ADDRESS;

	if (duplicate) {
		// The descriptor was looked up without holding the context lock, so
		// it may have been closed since: its close hook has run once its
		// open count dropped to 0, and it must not be opened again.
		int32 openCount;
		do {
			openCount = atomic_get(&descriptor->open_count);
			if (openCount <= 0)
				return B_FILE_ERROR;
		} while (atomic_test_and_set(&descriptor->open_count, openCount + 1,
			openCount) != openCount);
	} else
		atomic_add(&descriptor->open_count, 1);

	TFD(NewFD(context, fd, descriptor));

	context->fds[fd] = descriptor;
	if ((uint32)firstIndex <= context->first_free_hint)
		context->first_free_hint = slot + 1;
	context->num_used_fds++;
	fd_set_close_on_exec(context, fd, (flags & O_CLOEXEC) != 0);
	fd_set_close_on_fork(context, fd, (flags & O_CLOFORK) != 0);

	return fd;
}


int
new_fd_etc(struct io_context* context, struct file_descriptor* descriptor,
	int firstIndex)
{
	return new_fd_internal(context, descriptor, firstIndex, 0, NULL);
}


/*!	Like new_fd_etc(), for an open descriptor that is to be duplicated
	(dup(), fcntl(F_DUPFD)): fails with \c B_FILE_ERROR if the descriptor has
	been closed since it was looked up.
*/
int
dup_fd_etc(struct io_context* context, struct file_descriptor* descriptor,
	int firstIndex)
{
	return dup_fd_flags(context, descriptor, firstIndex, 0);
}


int
dup_fd_flags(struct io_context* context, struct file_descriptor* descriptor,
	int firstIndex, int flags)
{
	return new_fd_internal(context, descriptor, firstIndex, flags, NULL, true);
}


int
new_fd(struct io_context* context, struct file_descriptor* descriptor)
{
	return new_fd_etc(context, descriptor, 0);
}


int
new_fd_flags(struct io_context* context, struct file_descriptor* descriptor,
	int flags)
{
	if ((flags & ~(O_CLOEXEC | O_CLOFORK)) != 0)
		return B_BAD_VALUE;
	return new_fd_internal(context, descriptor, 0, flags, NULL);
}


int
new_fd_user(struct io_context* context, struct file_descriptor* descriptor,
	int flags, int* userFD)
{
	if (userFD == NULL || (flags & ~(O_CLOEXEC | O_CLOFORK)) != 0)
		return B_BAD_VALUE;
	return new_fd_internal(context, descriptor, 0, flags, userFD);
}


status_t
fd_hold_module(struct file_descriptor* descriptor, const char* name)
{
	if (descriptor->module != NULL || descriptor->open_count != 0 || name == NULL)
		return B_BAD_VALUE;
	module_info* module;
	status_t status = get_module(name, &module);
	if (status == B_OK)
		descriptor->module = module;
	return status;
}


/*!	Reduces the descriptor's reference counter, and frees all resources
	when it's no longer used.
*/
void
put_fd(struct file_descriptor* descriptor)
{
	int32 previous = atomic_add(&descriptor->ref_count, -1);

	TFD(PutFD(descriptor));

	TRACE(("put_fd(descriptor = %p [ref = %" B_PRId32 ", cookie = %p])\n",
		descriptor, descriptor->ref_count, descriptor->cookie));

	// free the descriptor if we don't need it anymore
	if (previous == 1) {
		module_info* module = descriptor->module;
		// free the underlying object
		if (descriptor->ops != NULL && descriptor->ops->fd_free != NULL)
			descriptor->ops->fd_free(descriptor);

		object_cache_free(sFileDescriptorCache, descriptor, 0);
		if (module != NULL)
			put_module(module->name);
	} else if ((descriptor->open_mode & O_DISCONNECTED) != 0
			&& previous - 1 == descriptor->open_count
			&& descriptor->ops != NULL) {
		// the descriptor has been disconnected - it cannot
		// be accessed anymore, let's close it (no one is
		// currently accessing this descriptor)

		if (descriptor->ops->fd_close)
			descriptor->ops->fd_close(descriptor);
		if (descriptor->ops->fd_free)
			descriptor->ops->fd_free(descriptor);

		// prevent this descriptor from being closed/freed again
		descriptor->ops = NULL;
		descriptor->u.vnode = NULL;

		// the file descriptor is kept intact, so that it's not
		// reused until someone explicitly closes it
	}
}


/*!	Decrements the open counter of the file descriptor and invokes
	its close hook when appropriate.
*/
void
close_fd(struct io_context* context, struct file_descriptor* descriptor)
{
	// POSIX advisory locks need to be released when any file descriptor closes
	if (fd_is_file(descriptor))
		vfs_release_posix_lock(context, descriptor);

	if (atomic_add(&descriptor->open_count, -1) == 1) {
		vfs_unlock_vnode_if_locked(descriptor);

		if (descriptor->ops != NULL && descriptor->ops->fd_close != NULL)
			descriptor->ops->fd_close(descriptor);
	}
}


status_t
close_fd_index(struct io_context* context, int fd)
{
	WriteLocker locker(context->lock);
	struct file_descriptor* descriptor = remove_fd_locked(context, fd);
	locker.Unlock();

	if (descriptor == NULL)
		return B_FILE_ERROR;

	close_fd(context, descriptor);
	put_fd(descriptor);
		// the reference associated with the slot

	return B_OK;
}


/*!	This descriptor's underlying object will be closed and freed as soon as
	possible (in one of the next calls to put_fd() - get_fd() will no longer
	succeed on this descriptor).
	This is useful if the underlying object is gone, for instance when a
	(mounted) volume got removed unexpectedly.
*/
void
disconnect_fd(struct file_descriptor* descriptor)
{
	descriptor->open_mode |= O_DISCONNECTED;
}


void
inc_fd_ref_count(struct file_descriptor* descriptor)
{
	atomic_add(&descriptor->ref_count, 1);
}


void
inc_fd_open_count(struct file_descriptor* descriptor)
{
	atomic_add(&descriptor->open_count, 1);
}


static struct file_descriptor*
get_fd_locked(const struct io_context* context, int fd)
{
	if (fd < 0 || (uint32)fd >= context->table_size)
		return NULL;

	struct file_descriptor* descriptor = context->fds[fd];

	if (descriptor != NULL) {
		// disconnected descriptors cannot be accessed anymore
		if (descriptor->open_mode & O_DISCONNECTED)
			return NULL;

		TFD(GetFD(context, fd, descriptor));
		inc_fd_ref_count(descriptor);
	}

	return descriptor;
}


struct file_descriptor*
get_fd(const struct io_context* context, int fd)
{
	ReadLocker locker(context->lock);
	return get_fd_locked(context, fd);
}


struct file_descriptor*
get_open_fd(const struct io_context* context, int fd)
{
	ReadLocker locker(context->lock);

	file_descriptor* descriptor = get_fd_locked(context, fd);
	if (descriptor == NULL)
		return NULL;

	atomic_add(&descriptor->open_count, 1);

	return descriptor;
}


/*!	Removes the file descriptor from the specified slot.
*/
static struct file_descriptor*
remove_fd_locked(struct io_context* context, int fd)
{
	struct file_descriptor* descriptor = NULL;

	ASSERT_WRITE_LOCKED_RW_LOCK(&context->lock);
	if ((uint32)fd < context->table_size)
		descriptor = context->fds[fd];

	select_info* selectInfos = NULL;

	if (descriptor != NULL)	{
		// fd is valid
		TFD(RemoveFD(context, fd, descriptor));

		context->fds[fd] = NULL;
		if ((uint32)fd < context->first_free_hint)
			context->first_free_hint = fd;
		fd_set_close_on_exec(context, fd, false);
		fd_set_close_on_fork(context, fd, false);
		context->num_used_fds--;

		selectInfos = context->select_infos[fd];
		context->select_infos[fd] = NULL;
	}

	if (selectInfos != NULL)
		deselect_select_infos(descriptor, selectInfos, true);

	return descriptor;
}


static int
dup_fd(int fd, bool kernel)
{
	struct io_context* context = get_current_io_context(kernel);
	struct file_descriptor* descriptor;
	int status;

	TRACE(("dup_fd: fd = %d\n", fd));

	// Try to get the fd structure
	descriptor = get_fd(context, fd);
	if (descriptor == NULL)
		return B_FILE_ERROR;

	// now put the fd in place
	status = dup_fd_etc(context, descriptor, 0);
	if (status < 0)
		put_fd(descriptor);

	return status;
}


/*!	POSIX says this should be the same as:
		close(newfd);
		fcntl(oldfd, F_DUPFD, newfd);

	We do dup2() directly to be thread-safe.
*/
static int
dup2_fd(int oldfd, int newfd, int flags, bool kernel)
{
	struct file_descriptor* evicted = NULL;
	struct io_context* context;

	TRACE(("dup2_fd: ofd = %d, nfd = %d\n", oldfd, newfd));

	// quick check
	if (oldfd < 0 || newfd < 0)
		return B_FILE_ERROR;
	if ((flags & ~(O_CLOEXEC | O_CLOFORK)) != 0)
		return B_BAD_VALUE;

	// Get current I/O context and lock it
	context = get_current_io_context(kernel);
	WriteLocker locker(context->lock);

	// Check if the fds are valid (mutex must be locked because
	// the table size could be changed)
	if ((uint32)oldfd >= context->table_size
		|| (uint32)newfd >= context->table_size
		|| context->fds[oldfd] == NULL
		|| (context->fds[oldfd]->open_mode & O_DISCONNECTED) != 0) {
		return B_FILE_ERROR;
	}

	// Check for identity, note that it cannot be made above
	// because we always want to return an error on invalid
	// handles
	if (oldfd != newfd) {
		// Now do the work
		TFD(Dup2FD(context, oldfd, newfd));

		evicted = context->fds[newfd];
		select_info* selectInfos = context->select_infos[newfd];
		context->select_infos[newfd] = NULL;
		atomic_add(&context->fds[oldfd]->ref_count, 1);
		atomic_add(&context->fds[oldfd]->open_count, 1);
		context->fds[newfd] = context->fds[oldfd];

		if (evicted == NULL)
			context->num_used_fds++;

		deselect_select_infos(evicted, selectInfos, true);
	}

	fd_set_close_on_exec(context, newfd, (flags & O_CLOEXEC) != 0);
	fd_set_close_on_fork(context, newfd, (flags & O_CLOFORK) != 0);

	locker.Unlock();

	// Say bye bye to the evicted fd
	if (evicted) {
		close_fd(context, evicted);
		put_fd(evicted);
	}

	return newfd;
}


/*!	Duplicates an FD from another team to this/the kernel team.
	\param fromTeam The team which owns the FD.
	\param fd The FD to duplicate.
	\param kernel If \c true, the new FD will be created in the kernel team,
			the current userland team otherwise.
	\return The newly created FD or an error code, if something went wrong.
*/
int
dup_foreign_fd(team_id fromTeam, int fd, bool kernel)
{
	// get the I/O context for the team in question
	Team* team = Team::Get(fromTeam);
	if (team == NULL)
		return B_BAD_TEAM_ID;
	BReference<Team> teamReference(team, true);

	// gone already when the team is being deleted
	TeamLocker teamLocker(team);
	io_context* fromContext = team->io_context;
	if (fromContext == NULL)
		return B_BAD_TEAM_ID;
	vfs_get_io_context(fromContext);
	teamLocker.Unlock();
	CObjectDeleter<io_context, void, vfs_put_io_context> contextPutter(
		fromContext);

	// get the file descriptor
	file_descriptor* descriptor = get_fd(fromContext, fd);
	if (descriptor == NULL)
		return B_FILE_ERROR;
	FileDescriptorPutter descriptorPutter(descriptor);

	// create a new FD in the target I/O context
	int result = dup_fd_etc(get_current_io_context(kernel), descriptor, 0);
	if (result >= 0) {
		// the descriptor reference belongs to the slot, now
		descriptorPutter.Detach();
	}

	return result;
}


static status_t
fd_ioctl(bool kernelFD, int fd, uint32 op, void* buffer, size_t length)
{
	FileDescriptorPutter descriptor(get_fd(get_current_io_context(kernelFD), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	// Special case: translate FIONBIO into fcntl(F_SETFL).
	if (op == FIONBIO) {
		if (buffer == NULL)
			return B_BAD_VALUE;

		int value;
		if (is_called_via_syscall()) {
			if (!IS_USER_ADDRESS(buffer)
				|| user_memcpy(&value, buffer, sizeof(int)) != B_OK) {
				return B_BAD_ADDRESS;
			}
		} else
			value = *(int*)buffer;

		size_t argument = descriptor->open_mode & ~O_NONBLOCK;
		argument |= (value ? O_NONBLOCK : 0);

		return (kernelFD ? _kern_fcntl : _user_fcntl)(fd, F_SETFL, argument);
	}

	status_t status;
	if (descriptor->ops->fd_ioctl)
		status = descriptor->ops->fd_ioctl(descriptor.Get(), op, buffer, length);
	else
		status = B_DEV_INVALID_IOCTL;

	if (status == B_DEV_INVALID_IOCTL)
		status = ENOTTY;

	return status;
}


/*!	Selects \a events (SELECT_FLAG()s, B_EVENT_INVALID excluded) of the
	descriptor for \a info, and returns the ones the descriptor's hooks took.
	The fd_ops::fd_select_events hook takes them all at once where it is
	implemented and does not decline; otherwise fd_select is called per event.
*/
static uint16
select_fd_events(file_descriptor* descriptor, uint16 events,
	select_info* info)
{
	// Events 1 to 15, as the per-event loop below has always taken them.
	events &= SELECT_FLAG(16) - 1;

	uint16 selected = 0;
	if (descriptor->ops->fd_select_events != NULL
		&& descriptor->ops->fd_select_events(descriptor, events,
			(selectsync*)info, &selected) != B_UNSUPPORTED) {
		return selected & events;
	}

	for (uint16 event = 1; event < 16; event++) {
		if ((events & SELECT_FLAG(event)) != 0
			&& descriptor->ops->fd_select(descriptor, event,
				(selectsync*)info) == B_OK) {
			selected |= SELECT_FLAG(event);
		}
	}

	return selected;
}


/*!	Deselects \a events that select_fd_events() selected for \a info. */
static void
deselect_fd_events(file_descriptor* descriptor, uint16 events,
	select_info* info)
{
	if (events == 0)
		return;

	if (descriptor->ops->fd_deselect_events != NULL
		&& descriptor->ops->fd_deselect_events(descriptor, events,
			(selectsync*)info) != B_UNSUPPORTED) {
		return;
	}

	if (descriptor->ops->fd_deselect == NULL)
		return;

	for (uint16 event = 1; event < 16; event++) {
		if ((events & SELECT_FLAG(event)) != 0) {
			descriptor->ops->fd_deselect(descriptor, event,
				(selectsync*)info);
		}
	}
}


static void
deselect_select_infos(file_descriptor* descriptor, select_info* infos,
	bool putSyncObjects)
{
	TRACE(("deselect_select_infos(%p, %p)\n", descriptor, infos));

	select_info* info = infos;
	while (info != NULL) {
		select_sync* sync = info->sync;

		// deselect the selected events
		deselect_fd_events(descriptor,
			info->selected_events & ~B_EVENT_INVALID, info);

		select_info* next = info->next;
		notify_select_events(info, B_EVENT_INVALID);
		info = next;

		if (putSyncObjects)
			put_select_sync(sync);
	}
}


status_t
select_fd(int32 fd, struct select_info* info, bool kernel)
{
	TRACE(("select_fd(fd = %" B_PRId32 ", info = %p (%p), 0x%x)\n", fd, info,
		info->sync, info->selected_events));

	FileDescriptorPutter descriptor;
		// define before the context locker, so it will be destroyed after it

	io_context* context = get_current_io_context(kernel);
	ReadLocker readLocker(context->lock);

	descriptor.SetTo(get_fd_locked(context, fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	uint16 eventsToSelect = info->selected_events & ~B_EVENT_INVALID;

	if (descriptor->ops->fd_select == NULL) {
		// if the I/O subsystem doesn't support select(), we will
		// immediately notify the select call
		eventsToSelect &= ~SELECT_OUTPUT_ONLY_FLAGS;
		if (eventsToSelect != 0)
			notify_select_events(info, eventsToSelect);

		info->selected_events = 0;
		return B_UNSUPPORTED;
	}

	// We need the FD to stay open while we're doing this, so no select()/
	// deselect() will be called on it after it is closed.
	atomic_add(&descriptor->open_count, 1);

	readLocker.Unlock();

	// select any events asked for
	uint16 selectedEvents = select_fd_events(descriptor.Get(),
		eventsToSelect, info);
	info->selected_events = selectedEvents
		| (info->selected_events & B_EVENT_INVALID);

	// Add the info to the IO context. Even if nothing has been selected -- we
	// always support B_EVENT_INVALID.
	// The table is only read-locked: remove_fd_locked() and dup2_fd(), which take
	// the lists away, write-lock it, and select_infos_lock orders the
	// selecting threads among themselves. A write lock here, once per
	// descriptor and call, queued every read(), write() and get_fd() of the
	// team's other threads behind each poll() (#227).
	readLocker.Lock();
	if ((uint32)fd >= context->table_size || context->fds[fd] != descriptor.Get()) {
		readLocker.Unlock();

		// Someone close()d the index in the meantime. deselect() all
		// events. The info is on no list, nobody else sees it.
		info->next = NULL;
		deselect_select_infos(descriptor.Get(), info, false);

		// Release our open reference of the descriptor.
		close_fd(context, descriptor.Get());
		return B_FILE_ERROR;
	}

	// The FD index hasn't changed, so we add the select info to the table.

	// As long as the info is in the list, we keep a reference to the sync
	// object.
	acquire_select_sync(info->sync);

	InterruptsSpinLocker listLocker(context->select_infos_lock);
	info->next = context->select_infos[fd];
	context->select_infos[fd] = info;
	listLocker.Unlock();

	// Finally release our open reference. It is safe just to decrement,
	// since as long as the descriptor is associated with the slot,
	// someone else still has it open.
	atomic_add(&descriptor->open_count, -1);

	return B_OK;
}


status_t
deselect_fd(int32 fd, struct select_info* info, bool kernel)
{
	TRACE(("deselect_fd(fd = %" B_PRId32 ", info = %p (%p), 0x%x)\n", fd, info,
		info->sync, info->selected_events));

	FileDescriptorPutter descriptor;
		// define before the context locker, so it will be destroyed after it

	io_context* context = get_current_io_context(kernel);
	ReadLocker locker(context->lock);
		// see select_fd()

	descriptor.SetTo(get_fd_locked(context, fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	// remove the info from the IO context

	InterruptsSpinLocker listLocker(context->select_infos_lock);
	select_info** infoLocation = &context->select_infos[fd];
	while (*infoLocation != NULL && *infoLocation != info)
		infoLocation = &(*infoLocation)->next;

	// If not found, someone else beat us to it.
	if (*infoLocation != info)
		return B_OK;

	*infoLocation = info->next;

	listLocker.Unlock();
	locker.Unlock();

	// deselect the selected events
	deselect_fd_events(descriptor.Get(),
		info->selected_events & ~B_EVENT_INVALID, info);

	put_select_sync(info->sync);

	return B_OK;
}


/*!	This function checks if the specified fd is valid in the current
	context. It can be used for a quick check; the fd is not locked
	so it could become invalid immediately after this check.
*/
bool
fd_is_valid(int fd, bool kernel)
{
	struct file_descriptor* descriptor
		= get_fd(get_current_io_context(kernel), fd);
	if (descriptor == NULL)
		return false;

	put_fd(descriptor);
	return true;
}


static ssize_t
common_vector_io(int fd, off_t pos, const iovec* vecs, size_t count, bool write, bool kernel)
{
	if (pos < -1)
		return B_BAD_VALUE;

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(kernel), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	if (write ? (descriptor->open_mode & O_RWMASK) == O_RDONLY
			: (descriptor->open_mode & O_RWMASK) == O_WRONLY) {
		return B_FILE_ERROR;
	}

	bool movePosition = false;
	if (pos == -1 && descriptor->pos != -1) {
		pos = descriptor->pos;
		movePosition = true;
	}

	if (write ? descriptor->ops->fd_write == NULL
			: descriptor->ops->fd_read == NULL) {
		return B_BAD_VALUE;
	}

	if (!movePosition && count > 1 && (write ? descriptor->ops->fd_writev != NULL
			: descriptor->ops->fd_readv != NULL)) {
		ssize_t result;
		if (write) {
			result = descriptor->ops->fd_writev(descriptor.Get(), pos,
				vecs, count);
			if (result > 0) {
				status_t status = vfs_sync_after_write(descriptor.Get());
				if (status != B_OK)
					return status;
			}
		} else {
			result = descriptor->ops->fd_readv(descriptor.Get(), pos,
				vecs, count);
		}
		if (result != B_UNSUPPORTED)
			return result;
		// If not supported, just fall back to the loop.
	}

	status_t status = B_OK;
	ssize_t bytesTransferred = 0;
	for (size_t i = 0; i < count; i++) {
		if (vecs[i].iov_base == NULL)
			continue;

		size_t length = vecs[i].iov_len;
		if (write) {
			status = descriptor->ops->fd_write(descriptor.Get(), pos,
				vecs[i].iov_base, &length);
		} else {
			status = descriptor->ops->fd_read(descriptor.Get(), pos,
				vecs[i].iov_base, &length);
		}

		if (status != B_OK) {
			if (bytesTransferred == 0)
				return status;
			break;
		}

		if ((uint64)bytesTransferred + length > SSIZE_MAX)
			bytesTransferred = SSIZE_MAX;
		else
			bytesTransferred += (ssize_t)length;

		if (pos != -1)
			pos += length;

		if (length < vecs[i].iov_len)
			break;
	}

	if (movePosition) {
		descriptor->pos = write && (descriptor->open_mode & O_APPEND) != 0
			? descriptor->ops->fd_seek(descriptor.Get(), 0, SEEK_END) : pos;
	}

	if (write && bytesTransferred > 0) {
		status = vfs_sync_after_write(descriptor.Get());
		if (status != B_OK)
			return status;
	}

	return bytesTransferred;
}


static ssize_t
common_user_io(int fd, off_t pos, void* buffer, size_t length, bool write)
{
	if (pos < -1)
		return B_BAD_VALUE;

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(false), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	if (write ? (descriptor->open_mode & O_RWMASK) == O_RDONLY
			: (descriptor->open_mode & O_RWMASK) == O_WRONLY) {
		return B_FILE_ERROR;
	}

	bool movePosition = false;
	if (pos == -1 && descriptor->pos != -1) {
		pos = descriptor->pos;
		movePosition = true;
	}

	if (write ? descriptor->ops->fd_write == NULL
			: descriptor->ops->fd_read == NULL) {
		return B_BAD_VALUE;
	}

	if (length == 0)
		return 0;

	if (!is_user_address_range(buffer, length))
		return B_BAD_ADDRESS;

	SyscallRestartWrapper<status_t> status;

	if (write)
		status = descriptor->ops->fd_write(descriptor.Get(), pos, buffer, &length);
	else
		status = descriptor->ops->fd_read(descriptor.Get(), pos, buffer, &length);

	if (status != B_OK)
		return status;

	if (movePosition) {
		descriptor->pos = write && (descriptor->open_mode & O_APPEND) != 0
			? descriptor->ops->fd_seek(descriptor.Get(), 0, SEEK_END) : pos + length;
	}

	if (write && length > 0) {
		status = vfs_sync_after_write(descriptor.Get());
		if (status != B_OK)
			return status;
	}

	return length <= SSIZE_MAX ? (ssize_t)length : SSIZE_MAX;
}


static ssize_t
common_user_vector_io(int fd, off_t pos, const iovec* userVecs, size_t count,
	bool write)
{
	if (count > IOV_MAX)
		return B_BAD_VALUE;

	BStackOrHeapArray<iovec, 16> vecs(count);
	if (!vecs.IsValid())
		return B_NO_MEMORY;

	status_t error = get_iovecs_from_user(userVecs, count, vecs, true);
	if (error != B_OK)
		return error;

	SyscallRestartWrapper<ssize_t> result;
	result = common_vector_io(fd, pos, vecs, count, write, false);

	return result;
}


static status_t
common_close(int fd, bool kernel)
{
	return close_fd_index(get_current_io_context(kernel), fd);
}


// Skip holes under one lock. Only drop it to run close hooks, which may
// reenter the VFS. Check the table size again after each such interval.
static void
close_fds(io_context* context, uint32 first, uint32 last, bool onExec)
{
	WriteLocker locker(context->lock);
	for (uint32 fd = first; fd <= last && fd < context->table_size; fd++) {
		if (onExec && context->fds_close_on_exec[fd / 8] == 0) {
			fd |= 7;
			continue;
		}
		if (context->fds[fd] == NULL || (onExec && !fd_close_on_exec(context, fd)))
			continue;

		file_descriptor* descriptor = remove_fd_locked(context, fd);
		locker.Unlock();
		close_fd(context, descriptor);
		put_fd(descriptor);
		locker.Lock();
	}
}


void
vfs_exec_io_context(io_context* context)
{
	close_fds(context, 0, UINT32_MAX, true);
}


static status_t
common_close_range(u_int minFd, u_int maxFd, int flags, bool kernel)
{
	if (maxFd < minFd)
		return B_BAD_VALUE;
	struct io_context* context = get_current_io_context(kernel);
	if ((flags & CLOSE_RANGE_CLOEXEC) == 0) {
		close_fds(context, minFd, maxFd, false);
	} else {
		WriteLocker locker(context->lock);
		// the table may have been resized: take its size under the lock
		maxFd = min_c(maxFd, context->table_size - 1);
		for (u_int fd = minFd; fd <= maxFd; fd++) {
			if (context->fds[fd] != NULL)
				fd_set_close_on_exec(context, fd, true);
		}
	}
	return B_OK;
}


status_t
user_fd_kernel_ioctl(int fd, uint32 op, void* buffer, size_t length)
{
	TRACE(("user_fd_kernel_ioctl: fd %d\n", fd));

	return fd_ioctl(false, fd, op, buffer, length);
}


//	#pragma mark - User syscalls


ssize_t
_user_read(int fd, off_t pos, void* buffer, size_t length)
{
	return common_user_io(fd, pos, buffer, length, false);
}


ssize_t
_user_readv(int fd, off_t pos, const iovec* userVecs, size_t count)
{
	return common_user_vector_io(fd, pos, userVecs, count, false);
}


ssize_t
_user_write(int fd, off_t pos, const void* buffer, size_t length)
{
	return common_user_io(fd, pos, (void*)buffer, length, true);
}


ssize_t
_user_writev(int fd, off_t pos, const iovec* userVecs, size_t count)
{
	return common_user_vector_io(fd, pos, userVecs, count, true);
}


off_t
_user_seek(int fd, off_t pos, int seekType)
{
	syscall_64_bit_return_value();

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(false), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	TRACE(("user_seek(descriptor = %p)\n", descriptor));

	if (descriptor->ops->fd_seek)
		pos = descriptor->ops->fd_seek(descriptor.Get(), pos, seekType);
	else
		pos = ESPIPE;

	return pos;
}


status_t
_user_ioctl(int fd, uint32 op, void* buffer, size_t length)
{
	TRACE(("user_ioctl: fd %d\n", fd));

	// "buffer" is not always a pointer depending on "op", so we cannot
	// check that it is a userland buffer here. Instead we check that
	// it is at least not within the bounds of kernel memory; as in
	// the cases where it is a numeric constant it is usually a low one.
	if (IS_KERNEL_ADDRESS(buffer))
		return B_BAD_ADDRESS;

	SyscallRestartWrapper<status_t> status;

	return status = fd_ioctl(false, fd, op, buffer, length);
}


ssize_t
_user_read_dir(int fd, struct dirent* userBuffer, size_t bufferSize,
	uint32 maxCount)
{
	TRACE(("user_read_dir(fd = %d, userBuffer = %p, bufferSize = %ld, count = "
		"%" B_PRIu32 ")\n", fd, userBuffer, bufferSize, maxCount));

	if (maxCount == 0)
		return 0;

	if (userBuffer == NULL || !IS_USER_ADDRESS(userBuffer))
		return B_BAD_ADDRESS;

	// get I/O context and FD
	io_context* ioContext = get_current_io_context(false);
	FileDescriptorPutter descriptor(get_fd(ioContext, fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	if (descriptor->ops->fd_read_dir == NULL)
		return B_UNSUPPORTED;

	// restrict buffer size and allocate a heap buffer
	if (bufferSize > kMaxReadDirBufferSize)
		bufferSize = kMaxReadDirBufferSize;
	struct dirent* buffer = (struct dirent*)malloc(bufferSize);
	if (buffer == NULL)
		return B_NO_MEMORY;
	MemoryDeleter bufferDeleter(buffer);

	// read the directory
	uint32 count = maxCount;
	status_t status = descriptor->ops->fd_read_dir(ioContext, descriptor.Get(),
		buffer, bufferSize, &count);
	if (status != B_OK)
		return status;

	ASSERT(count <= maxCount);

	// copy the buffer back -- determine the total buffer size first
	size_t sizeToCopy = 0;
	BytePointer<struct dirent> entry = buffer;
	for (uint32 i = 0; i < count; i++) {
		size_t length = entry->d_reclen;
		sizeToCopy += length;
		entry += length;
	}

	ASSERT(sizeToCopy <= bufferSize);

	if (user_memcpy(userBuffer, buffer, sizeToCopy) != B_OK)
		return B_BAD_ADDRESS;

	return count;
}


status_t
_user_rewind_dir(int fd)
{
	TRACE(("user_rewind_dir(fd = %d)\n", fd));

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(false), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	status_t status;
	if (descriptor->ops->fd_rewind_dir)
		status = descriptor->ops->fd_rewind_dir(descriptor.Get());
	else
		status = B_UNSUPPORTED;

	return status;
}


status_t
_user_close(int fd)
{
	return common_close(fd, false);
}


status_t
_user_close_range(u_int minFd, u_int maxFd, int flags)
{
	if ((flags & ~(CLOSE_RANGE_CLOEXEC)) != 0)
		return B_BAD_VALUE;
	return common_close_range(minFd, maxFd, flags, false);
}


int
_user_dup(int fd)
{
	return dup_fd(fd, false);
}


int
_user_dup2(int ofd, int nfd, int flags)
{
	return dup2_fd(ofd, nfd, flags, false);
}


//	#pragma mark - Kernel calls


ssize_t
_kern_read(int fd, off_t pos, void* buffer, size_t length)
{
	if (pos < -1)
		return B_BAD_VALUE;

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(true), fd));

	if (!descriptor.IsSet())
		return B_FILE_ERROR;
	if ((descriptor->open_mode & O_RWMASK) == O_WRONLY)
		return B_FILE_ERROR;

	bool movePosition = false;
	if (pos == -1 && descriptor->pos != -1) {
		pos = descriptor->pos;
		movePosition = true;
	}

	SyscallFlagUnsetter _;

	if (descriptor->ops->fd_read == NULL)
		return B_BAD_VALUE;

	ssize_t bytesRead = descriptor->ops->fd_read(descriptor.Get(), pos, buffer,
		&length);
	if (bytesRead >= B_OK) {
		if (length > SSIZE_MAX)
			bytesRead = SSIZE_MAX;
		else
			bytesRead = (ssize_t)length;

		if (movePosition)
			descriptor->pos = pos + length;
	}

	return bytesRead;
}


ssize_t
_kern_write(int fd, off_t pos, const void* buffer, size_t length)
{
	if (pos < -1)
		return B_BAD_VALUE;

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(true), fd));

	if (!descriptor.IsSet())
		return B_FILE_ERROR;
	if ((descriptor->open_mode & O_RWMASK) == O_RDONLY)
		return B_FILE_ERROR;

	bool movePosition = false;
	if (pos == -1 && descriptor->pos != -1) {
		pos = descriptor->pos;
		movePosition = true;
	}

	if (descriptor->ops->fd_write == NULL)
		return B_BAD_VALUE;

	SyscallFlagUnsetter _;

	ssize_t bytesWritten = descriptor->ops->fd_write(descriptor.Get(), pos,
		buffer,	&length);
	if (bytesWritten >= B_OK) {
		if (length > SSIZE_MAX)
			bytesWritten = SSIZE_MAX;
		else
			bytesWritten = (ssize_t)length;

		if (movePosition)
			descriptor->pos = pos + length;

		if (length > 0) {
			status_t status = vfs_sync_after_write(descriptor.Get());
			if (status != B_OK)
				return status;
		}
	}

	return bytesWritten;
}


ssize_t
_kern_readv(int fd, off_t pos, const iovec* vecs, size_t count)
{
	SyscallFlagUnsetter _;
	return common_vector_io(fd, pos, vecs, count, false, true);
}


ssize_t
_kern_writev(int fd, off_t pos, const iovec* vecs, size_t count)
{
	SyscallFlagUnsetter _;
	return common_vector_io(fd, pos, vecs, count, true, true);
}


off_t
_kern_seek(int fd, off_t pos, int seekType)
{
	FileDescriptorPutter descriptor(get_fd(get_current_io_context(true), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	if (descriptor->ops->fd_seek)
		pos = descriptor->ops->fd_seek(descriptor.Get(), pos, seekType);
	else
		pos = ESPIPE;

	return pos;
}


status_t
_kern_ioctl(int fd, uint32 op, void* buffer, size_t length)
{
	TRACE(("kern_ioctl: fd %d\n", fd));

	SyscallFlagUnsetter _;

	return fd_ioctl(true, fd, op, buffer, length);
}


ssize_t
_kern_read_dir(int fd, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	TRACE(("sys_read_dir(fd = %d, buffer = %p, bufferSize = %ld, count = "
		"%" B_PRIu32 ")\n",fd, buffer, bufferSize, maxCount));

	struct io_context* ioContext = get_current_io_context(true);
	FileDescriptorPutter descriptor(get_fd(ioContext, fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	ssize_t retval;
	if (descriptor->ops->fd_read_dir) {
		uint32 count = maxCount;
		retval = descriptor->ops->fd_read_dir(ioContext, descriptor.Get(), buffer,
			bufferSize, &count);
		if (retval >= 0)
			retval = count;
	} else
		retval = B_UNSUPPORTED;

	return retval;
}


status_t
_kern_rewind_dir(int fd)
{
	TRACE(("sys_rewind_dir(fd = %d)\n",fd));

	FileDescriptorPutter descriptor(get_fd(get_current_io_context(true), fd));
	if (!descriptor.IsSet())
		return B_FILE_ERROR;

	status_t status;
	if (descriptor->ops->fd_rewind_dir)
		status = descriptor->ops->fd_rewind_dir(descriptor.Get());
	else
		status = B_UNSUPPORTED;

	return status;
}


status_t
_kern_close(int fd)
{
	return common_close(fd, true);
}


status_t
_kern_close_range(u_int minFd, u_int maxFd, int flags)
{
	return common_close_range(minFd, maxFd, flags, true);
}


int
_kern_dup(int fd)
{
	return dup_fd(fd, true);
}


int
_kern_dup2(int ofd, int nfd, int flags)
{
	return dup2_fd(ofd, nfd, flags, true);
}

