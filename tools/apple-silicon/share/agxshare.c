/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * agxshare: apple_agx's object file descriptors (ABI 3, airos-works/haiku
 * #290) through its ioctls alone, without Mesa and without GPU work:
 *
 *   buffers    PRIME export and import between two opens and two teams
 *              (SCM_RIGHTS), the memory seen by both, lseek()/fstat(), the
 *              same handle for a second import, the buffer alive while only
 *              a descriptor holds it, refusals (VM-private, frame buffer)
 *   security   numbers that are not the caller's, descriptors of other
 *              kinds, the device's own descriptor, a team that was never
 *              given the descriptor
 *   syncobjs   a sync object shared by two opens (signal, wait, reset)
 *   syncfiles  sync files: poll(), SYNC_IOC_FILE_INFO, SYNC_IOC_MERGE,
 *              import into a sync object; dma-buf EXPORT/IMPORT_SYNC_FILE
 *   death      a team that dies holding exports and imports leaves nothing
 *   churn      N export/import/close rounds (default 20000)
 *
 *   agxshare [test ...]       (default: all of them but churn, then churn)
 *   agxshare stats            the driver's counts (after other tests)
 *
 * After every test the driver's counts (APPLE_AGX_HAIKU_NR_STATS) must be
 * back where they were: buffers, sync objects, object descriptors, shared
 * buffers. Exit status 0: all passed.
 */


#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>

#include <graphics/apple_agx/drm.h>
#include <graphics/apple_agx/asahi_drm.h>
#include <graphics/apple_agx/apple_agx_haiku.h>


static int sFailures;

#define CHECK(x) \
	do { \
		if (!(x)) { \
			fprintf(stderr, "  %s:%d: FAILED: %s (errno %s)\n", __FILE__, \
				__LINE__, #x, strerror(errno)); \
			sFailures++; \
		} \
	} while (false)


static int
agx(int fd, unsigned nr, void* arg, size_t size)
{
	return ioctl(fd, APPLE_AGX_HAIKU_OP(nr), arg, size) < 0 ? errno : 0;
}

#define AGX_ASAHI(nr)	(0x40 + (nr))

// the requests as Mesa's Haiku build encodes them (BSD's ioccom)
#define LINUX_IOC(dir, type, nr, size) \
	((unsigned long)(dir) | ((unsigned long)((size) & 0x1fff) << 16) \
		| ((type) << 8) | (nr))
#define IOC_IN		0x80000000UL
#define IOC_OUT		0x40000000UL
#define DMA_BUF_EXPORT_SYNC_FILE	LINUX_IOC(IOC_IN | IOC_OUT, 'b', 2, 8)
#define DMA_BUF_IMPORT_SYNC_FILE	LINUX_IOC(IOC_IN, 'b', 3, 8)
#define SYNC_MERGE		LINUX_IOC(IOC_IN | IOC_OUT, '>', 3, 48)
#define SYNC_FILE_INFO	LINUX_IOC(IOC_IN | IOC_OUT, '>', 4, 56)


static int
open_device(void)
{
	int fd = open(APPLE_AGX_HAIKU_DEVICE_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "agxshare: %s: %s\n", APPLE_AGX_HAIKU_DEVICE_PATH,
			strerror(errno));
		exit(2);
	}
	return fd;
}


static struct apple_agx_haiku_stats
stats(int fd)
{
	struct apple_agx_haiku_stats s;
	memset(&s, 0, sizeof(s));
	agx(fd, APPLE_AGX_HAIKU_NR_STATS, &s, sizeof(s));
	return s;
}


static bool
same_counts(const struct apple_agx_haiku_stats* a,
	const struct apple_agx_haiku_stats* b)
{
	if (a->buffers == b->buffers && a->syncobjs == b->syncobjs
		&& a->object_fds == b->object_fds
		&& a->shared_buffers == b->shared_buffers && a->files == b->files)
		return true;
	fprintf(stderr, "  counts: buffers %u -> %u, syncobjs %u -> %u, object "
		"fds %u -> %u, shared buffers %u -> %u, files %u -> %u\n", a->buffers,
		b->buffers, a->syncobjs, b->syncobjs, a->object_fds, b->object_fds,
		a->shared_buffers, b->shared_buffers, a->files, b->files);
	return false;
}


static uint32_t
gem_create(int fd, uint64_t size, uint32_t flags, uint32_t vm)
{
	struct drm_asahi_gem_create args;
	memset(&args, 0, sizeof(args));
	args.size = size;
	args.flags = flags;
	args.vm_id = vm;
	if (agx(fd, AGX_ASAHI(DRM_ASAHI_GEM_CREATE), &args, sizeof(args)) != 0)
		return 0;
	return args.handle;
}


static void
gem_close(int fd, uint32_t handle)
{
	struct drm_gem_close args = { handle, 0 };
	CHECK(agx(fd, APPLE_AGX_HAIKU_NR_GEM_CLOSE, &args, sizeof(args)) == 0);
}


static void*
map_bo(int fd, uint32_t handle, area_id* _area)
{
	struct apple_agx_haiku_map_bo args;
	memset(&args, 0, sizeof(args));
	args.handle = handle;
	if (agx(fd, APPLE_AGX_HAIKU_NR_MAP_BO, &args, sizeof(args)) != 0)
		return NULL;
	*_area = args.area;
	return (void*)(uintptr_t)args.address;
}


static int
prime_export(int fd, uint32_t handle, int* _error)
{
	struct drm_prime_handle args = { handle, O_CLOEXEC | O_RDWR, -1 };
	int error = agx(fd, APPLE_AGX_HAIKU_NR_PRIME_HANDLE_TO_FD, &args,
		sizeof(args));
	if (_error != NULL)
		*_error = error;
	return error == 0 ? args.fd : -1;
}


static uint32_t
prime_import(int fd, int primeFd, int* _error)
{
	struct drm_prime_handle args = { 0, 0, primeFd };
	int error = agx(fd, APPLE_AGX_HAIKU_NR_PRIME_FD_TO_HANDLE, &args,
		sizeof(args));
	if (_error != NULL)
		*_error = error;
	return error == 0 ? args.handle : 0;
}


static uint32_t
syncobj_create(int fd, bool signaled)
{
	struct drm_syncobj_create args = { 0,
		signaled ? DRM_SYNCOBJ_CREATE_SIGNALED : 0 };
	if (agx(fd, APPLE_AGX_HAIKU_NR_SYNCOBJ_CREATE, &args, sizeof(args)) != 0)
		return 0;
	return args.handle;
}


static void
syncobj_destroy(int fd, uint32_t handle)
{
	struct drm_syncobj_destroy args = { handle, 0 };
	CHECK(agx(fd, APPLE_AGX_HAIKU_NR_SYNCOBJ_DESTROY, &args, sizeof(args))
		== 0);
}


//! Mesa's drm_syncobj_handle has 16 bytes (no "point"): sent as Mesa does
static int
syncobj_to_fd(int fd, uint32_t handle, uint32_t flags, int* _fd)
{
	struct drm_syncobj_handle args;
	memset(&args, 0, sizeof(args));
	args.handle = handle;
	args.flags = flags;
	args.fd = -1;
	int error = agx(fd, APPLE_AGX_HAIKU_NR_SYNCOBJ_HANDLE_TO_FD, &args, 16);
	*_fd = args.fd;
	return error;
}


static int
syncobj_from_fd(int fd, int objectFd, uint32_t flags, uint32_t* _handle)
{
	struct drm_syncobj_handle args;
	memset(&args, 0, sizeof(args));
	args.handle = *_handle;
	args.flags = flags;
	args.fd = objectFd;
	int error = agx(fd, APPLE_AGX_HAIKU_NR_SYNCOBJ_FD_TO_HANDLE, &args, 16);
	*_handle = args.handle;
	return error;
}


static int
syncobj_wait(int fd, uint32_t handle, int64_t relativeNs)
{
	struct drm_syncobj_wait args;
	memset(&args, 0, sizeof(args));
	args.handles = (uint64_t)(uintptr_t)&handle;
	args.count_handles = 1;
	args.timeout_nsec = system_time() * 1000 + relativeNs;
	return agx(fd, APPLE_AGX_HAIKU_NR_SYNCOBJ_WAIT, &args, sizeof(args));
}


static int
syncobj_array(int fd, unsigned nr, uint32_t handle)
{
	struct drm_syncobj_array args;
	memset(&args, 0, sizeof(args));
	args.handles = (uint64_t)(uintptr_t)&handle;
	args.count_handles = 1;
	return agx(fd, nr, &args, sizeof(args));
}


static bool
readable(int fd, int timeoutMs)
{
	struct pollfd p = { fd, POLLIN, 0 };
	return poll(&p, 1, timeoutMs) == 1 && (p.revents & POLLIN) != 0;
}


static void
fill(uint32_t* words, size_t count, uint32_t seed)
{
	for (size_t i = 0; i < count; i++)
		words[i] = seed * 2654435761u + (uint32_t)i;
}


static bool
matches(const uint32_t* words, size_t count, uint32_t seed)
{
	for (size_t i = 0; i < count; i++) {
		if (words[i] != seed * 2654435761u + (uint32_t)i)
			return false;
	}
	return true;
}


static int
send_fd(int socket, int fd, uint32_t value)
{
	char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));
	struct iovec vec = { &value, sizeof(value) };
	struct msghdr message;
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vec;
	message.msg_iovlen = 1;
	message.msg_control = control;
	message.msg_controllen = sizeof(control);
	struct cmsghdr* header = CMSG_FIRSTHDR(&message);
	header->cmsg_level = SOL_SOCKET;
	header->cmsg_type = SCM_RIGHTS;
	header->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(header), &fd, sizeof(int));
	return sendmsg(socket, &message, 0) == sizeof(value) ? 0 : errno;
}


static int
receive_fd(int socket, uint32_t* _value)
{
	char control[CMSG_SPACE(sizeof(int))];
	uint32_t value = 0;
	struct iovec vec = { &value, sizeof(value) };
	struct msghdr message;
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vec;
	message.msg_iovlen = 1;
	message.msg_control = control;
	message.msg_controllen = sizeof(control);
	if (recvmsg(socket, &message, 0) != sizeof(value))
		return -1;
	*_value = value;
	struct cmsghdr* header = CMSG_FIRSTHDR(&message);
	if (header == NULL || header->cmsg_type != SCM_RIGHTS)
		return -1;
	int fd;
	memcpy(&fd, CMSG_DATA(header), sizeof(int));
	return fd;
}


//	#pragma mark - tests


static const uint64_t kSize = 3 * 16384 + 100;	// rounded up to 4 pages


static void
test_buffers(void)
{
	int a = open_device();
	int b = open_device();
	uint32_t handle = gem_create(a, kSize, 0, 0);
	CHECK(handle != 0);
	area_id areaA;
	uint32_t* pixels = map_bo(a, handle, &areaA);
	CHECK(pixels != NULL);
	size_t words = 4 * 16384 / 4;
	fill(pixels, words, 1);

	int error;
	int fd = prime_export(a, handle, &error);
	CHECK(fd >= 0);
	CHECK((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK(lseek(fd, 0, SEEK_END) == 4 * 16384);
	CHECK(lseek(fd, 0, SEEK_SET) == 0);
	CHECK(lseek(fd, 1, SEEK_END) < 0);
	int fd2 = prime_export(a, handle, NULL);
	struct stat st1, st2;
	CHECK(fstat(fd, &st1) == 0 && fstat(fd2, &st2) == 0);
	CHECK(st1.st_ino == st2.st_ino && st1.st_size == 4 * 16384);
	close(fd2);

	// another open of the same team
	uint32_t imported = prime_import(b, fd, &error);
	CHECK(imported != 0);
	CHECK(prime_import(b, fd, NULL) == imported);
	// its own file's handle back for its own buffer
	CHECK(prime_import(a, fd, NULL) == handle);
	area_id areaB;
	uint32_t* seen = map_bo(b, imported, &areaB);
	CHECK(seen != NULL && matches(seen, words, 1));
	fill(seen, words, 2);
	CHECK(matches(pixels, words, 2));

	// the exporter lets go of everything; the descriptor keeps it
	delete_area(areaA);
	gem_close(a, handle);
	close(a);
	CHECK(matches(seen, words, 2));
	delete_area(areaB);
	gem_close(b, imported);
	imported = prime_import(b, fd, NULL);
	CHECK(imported != 0);
	seen = map_bo(b, imported, &areaB);
	CHECK(seen != NULL && matches(seen, words, 2));
	delete_area(areaB);
	gem_close(b, imported);
	close(fd);

	// refusals: a VM's private buffer, the frame buffer
	struct drm_asahi_params_global params;
	memset(&params, 0, sizeof(params));
	struct drm_asahi_get_params get = { 0, 0,
		(uint64_t)(uintptr_t)&params, sizeof(params) };
	CHECK(agx(b, AGX_ASAHI(DRM_ASAHI_GET_PARAMS), &get, sizeof(get)) == 0);
	struct drm_asahi_vm_create vm;
	memset(&vm, 0, sizeof(vm));
	vm.kernel_end = params.vm_end;
	vm.kernel_start = params.vm_end - (32ull << 30);
	CHECK(agx(b, AGX_ASAHI(DRM_ASAHI_VM_CREATE), &vm, sizeof(vm)) == 0);
	uint32_t private = gem_create(b, 16384, DRM_ASAHI_GEM_VM_PRIVATE,
		vm.vm_id);
	CHECK(private != 0);
	CHECK(prime_export(b, private, &error) < 0 && error == EINVAL);
	gem_close(b, private);
	struct drm_asahi_vm_destroy destroy = { vm.vm_id, 0 };
	CHECK(agx(b, AGX_ASAHI(DRM_ASAHI_VM_DESTROY), &destroy, sizeof(destroy))
		== 0);
	struct apple_agx_haiku_frame_buffer fb;
	memset(&fb, 0, sizeof(fb));
	if (agx(b, APPLE_AGX_HAIKU_NR_FRAME_BUFFER, &fb, sizeof(fb)) == 0) {
		CHECK(prime_export(b, fb.handle, &error) < 0 && error == EINVAL);
		gem_close(b, fb.handle);
	}
	CHECK(prime_export(b, 12345, &error) < 0 && error == ENOENT);
	close(b);
}


static void
child_import(int socket)
{
	uint32_t seed;
	int fd = receive_fd(socket, &seed);
	int device = open_device();
	int error;
	uint32_t handle = prime_import(device, fd, &error);
	area_id area;
	uint32_t* words = handle != 0 ? map_bo(device, handle, &area) : NULL;
	uint32_t ok = words != NULL && matches(words, 4096, seed);
	if (words != NULL)
		fill(words, 4096, seed + 1);
	// a buffer of its own, back to the parent
	uint32_t own = gem_create(device, 16384, 0, 0);
	area_id ownArea;
	uint32_t* ownWords = map_bo(device, own, &ownArea);
	fill(ownWords, 4096, seed + 2);
	int ownFd = prime_export(device, own, NULL);
	send_fd(socket, ownFd, ok);
	// waits for the parent to look, then goes (the parent counts after)
	uint32_t done;
	read(socket, &done, sizeof(done));
	_exit(ok ? 0 : 1);
}


static void
test_teams(void)
{
	int sockets[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
	int device = open_device();
	struct apple_agx_haiku_stats before = stats(device);

	pid_t child = fork();
	if (child == 0) {
		close(sockets[0]);
		close(device);
		child_import(sockets[1]);
	}
	close(sockets[1]);

	uint32_t handle = gem_create(device, 16384, 0, 0);
	area_id area;
	uint32_t* words = map_bo(device, handle, &area);
	fill(words, 4096, 7);
	int fd = prime_export(device, handle, NULL);
	CHECK(send_fd(sockets[0], fd, 7) == 0);
	close(fd);
	uint32_t ok = 0;
	int theirs = receive_fd(sockets[0], &ok);
	CHECK(ok == 1);
	CHECK(matches(words, 4096, 8));
	uint32_t imported = prime_import(device, theirs, NULL);
	area_id theirArea;
	uint32_t* theirWords = map_bo(device, imported, &theirArea);
	CHECK(theirWords != NULL && matches(theirWords, 4096, 9));
	uint32_t done = 1;
	write(sockets[0], &done, sizeof(done));
	int status;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status)
		&& WEXITSTATUS(status) == 0);
	// the child is gone: its buffer lives on here
	CHECK(matches(theirWords, 4096, 9));
	delete_area(theirArea);
	delete_area(area);
	gem_close(device, imported);
	gem_close(device, handle);
	close(theirs);
	close(sockets[0]);
	struct apple_agx_haiku_stats after = stats(device);
	CHECK(same_counts(&before, &after));
	close(device);
}


static void
test_security(void)
{
	int device = open_device();
	uint32_t handle = gem_create(device, 16384, 0, 0);
	int fd = prime_export(device, handle, NULL);
	int error;

	// a number that is not a descriptor of this team
	CHECK(prime_import(device, 999, &error) == 0 && error == EBADF);
	CHECK(prime_import(device, -1, &error) == 0 && error == EBADF);
	// a descriptor of another kind: a pipe, the device itself, a file
	int pipes[2];
	CHECK(pipe(pipes) == 0);
	CHECK(prime_import(device, pipes[0], &error) == 0 && error == EINVAL);
	CHECK(prime_import(device, device, &error) == 0 && error == EINVAL);
	int file = open("/boot/system/lib/libroot.so", O_RDONLY);
	CHECK(prime_import(device, file, &error) == 0 && error == EINVAL);
	close(file);
	close(pipes[0]);
	close(pipes[1]);
	// a sync object's or a sync file's descriptor is no buffer
	uint32_t syncobj = syncobj_create(device, true);
	int syncobjFd, syncFile;
	CHECK(syncobj_to_fd(device, syncobj, 0, &syncobjFd) == 0);
	CHECK(syncobj_to_fd(device, syncobj,
		DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE, &syncFile) == 0);
	CHECK(prime_import(device, syncobjFd, &error) == 0 && error == EINVAL);
	CHECK(prime_import(device, syncFile, &error) == 0 && error == EINVAL);
	uint32_t other = 0;
	CHECK(syncobj_from_fd(device, fd, 0, &other) == EINVAL);
	other = syncobj;
	CHECK(syncobj_from_fd(device, fd,
		DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE, &other) == EINVAL);
	close(syncobjFd);
	close(syncFile);
	syncobj_destroy(device, syncobj);

	// a team that was never given the descriptor: its number means
	// nothing there (or something else), even when the team shares the
	// device's open (fork())
	int numbers[2];
	CHECK(pipe(numbers) == 0);
	pid_t child = fork();
	if (child == 0) {
		close(numbers[0]);
		// the inherited descriptor is closed (after the device is open, so
		// that the number stays free)
		int own = open_device();
		close(fd);
		uint32_t result = 0;
		int e;
		if (prime_import(own, fd, &e) == 0 && e == EBADF)
			result |= 1;
		// the number taken by something else of this team
		int dummy = open("/dev/null", O_RDONLY);
		if (dummy != fd)
			dup2(dummy, fd);
		if (prime_import(own, fd, &e) == 0 && e == EINVAL)
			result |= 2;
		write(numbers[1], &result, sizeof(result));
		_exit(0);
	}
	close(numbers[1]);
	uint32_t result = 0;
	CHECK(read(numbers[0], &result, sizeof(result)) == sizeof(result));
	CHECK(result == 3);
	waitpid(child, NULL, 0);
	close(numbers[0]);

	close(fd);
	gem_close(device, handle);
	close(device);
}


static void
test_syncobjs(void)
{
	int a = open_device();
	int b = open_device();
	uint32_t syncobj = syncobj_create(a, false);
	int fd;
	CHECK(syncobj_to_fd(a, syncobj, 0, &fd) == 0 && fd >= 0);
	uint32_t imported = 0;
	CHECK(syncobj_from_fd(b, fd, 0, &imported) == 0 && imported != 0);
	close(fd);
	// nothing submitted: a plain wait refuses, WAIT_FOR_SUBMIT times out
	CHECK(syncobj_wait(b, imported, 1000000) == EINVAL);
	// signaled through A, seen through B
	CHECK(syncobj_array(a, APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL, syncobj) == 0);
	CHECK(syncobj_wait(b, imported, 1000000) == 0);
	CHECK(syncobj_array(b, APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET, imported) == 0);
	CHECK(syncobj_wait(a, syncobj, 1000000) == EINVAL);
	// A's handle goes, B's keeps it
	syncobj_destroy(a, syncobj);
	CHECK(syncobj_array(b, APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL, imported) == 0);
	CHECK(syncobj_wait(b, imported, 1000000) == 0);
	syncobj_destroy(b, imported);
	close(a);
	close(b);
}


static void
test_sync_files(void)
{
	int device = open_device();
	uint32_t pending = syncobj_create(device, false);
	uint32_t signaled = syncobj_create(device, true);
	int fd;
	// no fence: nothing to export
	CHECK(syncobj_to_fd(device, pending,
		DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE, &fd) == EINVAL);
	int done;
	CHECK(syncobj_to_fd(device, signaled,
		DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE, &done) == 0);
	CHECK(readable(done, 0));
	CHECK(lseek(done, 0, SEEK_END) < 0);

	struct apple_agx_haiku_sync_file_info info;
	memset(&info, 0, sizeof(info));
	CHECK(ioctl(done, SYNC_FILE_INFO, &info) == 0);
	CHECK(info.status == 1 && info.num_fences == 1);
	struct apple_agx_haiku_sync_fence_info fences[1];
	info.num_fences = 1;
	info.sync_fence_info = (uint64_t)(uintptr_t)fences;
	CHECK(ioctl(done, SYNC_FILE_INFO, &info) == 0 && fences[0].status == 1);

	struct apple_agx_haiku_sync_merge merge;
	memset(&merge, 0, sizeof(merge));
	merge.fd2 = done;
	merge.fence = -1;
	CHECK(ioctl(done, SYNC_MERGE, &merge) == 0 && merge.fence >= 0);
	CHECK(readable(merge.fence, 0));
	// a sync file into a sync object
	CHECK(syncobj_from_fd(device, merge.fence,
		DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE, &pending) == 0);
	CHECK(syncobj_wait(device, pending, 1000000) == 0);
	close(merge.fence);
	int pipes[2];
	CHECK(pipe(pipes) == 0);
	merge.fd2 = pipes[0];	// no sync file
	CHECK(ioctl(done, SYNC_MERGE, &merge) < 0 && errno == EINVAL);
	close(pipes[0]);
	close(pipes[1]);

	// a buffer's reservation: nothing pending, a signaled writer added
	uint32_t handle = gem_create(device, 16384, 0, 0);
	int buffer = prime_export(device, handle, NULL);
	struct apple_agx_haiku_dma_buf_sync_file sync = {
		APPLE_AGX_HAIKU_DMA_BUF_SYNC_WRITE, done };
	CHECK(ioctl(buffer, DMA_BUF_IMPORT_SYNC_FILE, &sync) == 0);
	sync.flags = APPLE_AGX_HAIKU_DMA_BUF_SYNC_READ
		| APPLE_AGX_HAIKU_DMA_BUF_SYNC_WRITE;
	sync.fd = -1;
	CHECK(ioctl(buffer, DMA_BUF_EXPORT_SYNC_FILE, &sync) == 0 && sync.fd >= 0);
	CHECK(readable(sync.fd, 0));
	close(sync.fd);
	sync.flags = 0;
	CHECK(ioctl(buffer, DMA_BUF_EXPORT_SYNC_FILE, &sync) < 0
		&& errno == EINVAL);
	struct pollfd p = { buffer, POLLIN | POLLOUT, 0 };
	CHECK(poll(&p, 1, 0) == 1 && (p.revents & (POLLIN | POLLOUT))
		== (POLLIN | POLLOUT));
	// a buffer's requests on a sync file and the other way round
	CHECK(ioctl(done, DMA_BUF_EXPORT_SYNC_FILE, &sync) < 0);
	CHECK(ioctl(buffer, SYNC_FILE_INFO, &info) < 0);

	close(buffer);
	gem_close(device, handle);
	close(done);
	syncobj_destroy(device, pending);
	syncobj_destroy(device, signaled);
	close(device);
}


static void
test_death(void)
{
	int device = open_device();
	struct apple_agx_haiku_stats before = stats(device);
	int sockets[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
	pid_t child = fork();
	if (child == 0) {
		// exports and imports everything and dies with it all open
		close(sockets[0]);
		int a = open_device();
		int b = open_device();
		for (int i = 0; i < 64; i++) {
			uint32_t handle = gem_create(a, 16384 * (1 + i % 4), 0, 0);
			int fd = prime_export(a, handle, NULL);
			prime_import(b, fd, NULL);
			if (i % 8 == 0)
				send_fd(sockets[1], fd, i);
			uint32_t syncobj = syncobj_create(a, i % 2 == 0);
			int syncobjFd;
			syncobj_to_fd(a, syncobj, 0, &syncobjFd);
			uint32_t imported = 0;
			syncobj_from_fd(b, syncobjFd, 0, &imported);
		}
		uint32_t value = 0;
		send_fd(sockets[1], 1, value);
		// killed, not exited
		kill(getpid(), SIGKILL);
		_exit(1);
	}
	close(sockets[1]);
	// the descriptors it sent outlive it here
	int received[8];
	int count = 0;
	uint32_t value;
	while (count < 8) {
		int fd = receive_fd(sockets[0], &value);
		if (fd < 0)
			break;
		received[count++] = fd;
	}
	int status;
	waitpid(child, &status, 0);
	CHECK(count == 8);
	// they still import, and their memory is there
	for (int i = 0; i < count; i++) {
		uint32_t handle = prime_import(device, received[i], NULL);
		CHECK(handle != 0);
		area_id area;
		CHECK(map_bo(device, handle, &area) != NULL);
		delete_area(area);
		gem_close(device, handle);
		close(received[i]);
	}
	// the last fd of the child (stdout, not ours) closed too
	int last = receive_fd(sockets[0], &value);
	if (last >= 0)
		close(last);
	close(sockets[0]);
	struct apple_agx_haiku_stats after = stats(device);
	CHECK(same_counts(&before, &after));
	close(device);
}


static void
test_churn(int rounds)
{
	int a = open_device();
	int b = open_device();
	struct apple_agx_haiku_stats before = stats(a);
	bigtime_t start = system_time();
	for (int i = 0; i < rounds; i++) {
		uint32_t handle = gem_create(a, 16384, 0, 0);
		int fd = prime_export(a, handle, NULL);
		uint32_t imported = prime_import(b, fd, NULL);
		if (handle == 0 || fd < 0 || imported == 0) {
			CHECK(false);
			break;
		}
		if (i % 2 == 0) {
			gem_close(a, handle);
			close(fd);
			gem_close(b, imported);
		} else {
			close(fd);
			gem_close(b, imported);
			gem_close(a, handle);
		}
		uint32_t syncobj = syncobj_create(a, true);
		int syncFile;
		syncobj_to_fd(a, syncobj, DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
			&syncFile);
		uint32_t target = syncobj_create(b, false);
		syncobj_from_fd(b, syncFile, DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
			&target);
		close(syncFile);
		syncobj_destroy(a, syncobj);
		syncobj_destroy(b, target);
	}
	bigtime_t elapsed = system_time() - start;
	printf("  %d rounds, %.1f us each\n", rounds,
		(double)elapsed / (rounds > 0 ? rounds : 1));
	struct apple_agx_haiku_stats after = stats(a);
	CHECK(same_counts(&before, &after));
	close(a);
	close(b);
}


typedef void (*test_function)(void);

static const struct {
	const char* name;
	test_function function;
} kTests[] = {
	{ "buffers", test_buffers },
	{ "teams", test_teams },
	{ "security", test_security },
	{ "syncobjs", test_syncobjs },
	{ "syncfiles", test_sync_files },
	{ "death", test_death },
};


static int
run(const char* name, test_function function, int rounds)
{
	int device = open_device();
	struct apple_agx_haiku_stats before = stats(device);
	int failures = sFailures;
	printf("%s\n", name);
	if (function != NULL)
		function();
	else
		test_churn(rounds);
	struct apple_agx_haiku_stats after = stats(device);
	CHECK(same_counts(&before, &after));
	close(device);
	printf("%s: %s\n", name, sFailures == failures ? "passed" : "FAILED");
	return sFailures == failures ? 0 : 1;
}


int
main(int argc, char** argv)
{
	// (no output twice from the children fork() makes)
	setvbuf(stdout, NULL, _IOLBF, 0);
	int device = open_device();
	if (argc > 1 && strcmp(argv[1], "stats") == 0) {
		struct apple_agx_haiku_stats s = stats(device);
		printf("files %u buffers %u (%llu bytes) syncobjs %u object fds %u "
			"shared buffers %u deferred %llu bytes jobs in flight %u\n",
			s.files, s.buffers, (unsigned long long)s.buffer_bytes,
			s.syncobjs, s.object_fds, s.shared_buffers,
			(unsigned long long)s.deferred_bytes, s.jobs_in_flight);
		return 0;
	}
	struct drm_get_cap cap = { DRM_CAP_PRIME, 0 };
	if (agx(device, APPLE_AGX_HAIKU_NR_GET_CAP, &cap, sizeof(cap)) != 0
		|| cap.value != (DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT)) {
		fprintf(stderr, "agxshare: apple_agx has no PRIME (ABI 3)\n");
		return 2;
	}
	close(device);

	int rounds = 20000;
	const char* env = getenv("AGXSHARE_ROUNDS");
	if (env != NULL)
		rounds = atoi(env);

	int failed = 0;
	for (size_t i = 0; i < sizeof(kTests) / sizeof(kTests[0]); i++) {
		bool wanted = argc < 2;
		for (int a = 1; a < argc; a++)
			wanted |= strcmp(argv[a], kTests[i].name) == 0;
		if (wanted)
			failed += run(kTests[i].name, kTests[i].function, 0);
	}
	bool churn = argc < 2;
	for (int a = 1; a < argc; a++)
		churn |= strcmp(argv[a], "churn") == 0;
	if (churn)
		failed += run("churn", NULL, rounds);
	printf("agxshare: %s\n", failed == 0 ? "all passed" : "FAILED");
	return failed == 0 ? 0 : 1;
}
