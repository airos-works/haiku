/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * vkshare: Vulkan images, semaphores and fences between two processes
 * (airos-works/haiku#290: VK_KHR_external_memory_fd, _semaphore_fd,
 * _fence_fd, VK_EXT_external_memory_dma_buf, VK_EXT_image_drm_format_
 * modifier on honeykrisp and apple_agx).
 *
 * The parent forks a child before either makes a Vulkan device; per round:
 *   parent  an exported image: many clears, then a pattern copied in,
 *           signaling an exported semaphore (OPAQUE_FD); sends the memory's
 *           and the semaphore's descriptors (SCM_RIGHTS)
 *   child   imports both, copies the image out after waiting for the
 *           semaphore, its fence exported as a sync file at once (the
 *           parent poll()s it: a sync file of GPU work); checks the
 *           pattern; writes its own pattern in and signals a semaphore it
 *           exports as a sync file (SYNC_FD)
 *   parent  waits for the child's fence (imported as SYNC_FD), copies the
 *           image out after the child's semaphore, checks the child's
 *           pattern
 * in three kinds: OPTIMAL and LINEAR tiling with OPAQUE_FD memory, and a
 * DRM format modifier (the driver's choice of linear and tiled) with
 * DMA_BUF memory imported with the explicit modifier and row pitch.
 * Afterwards the driver's counts (buffers, sync objects, object
 * descriptors, shared buffers) are what they were before.
 *
 *   vkshare [rounds]     (default 30; each round does all three kinds)
 */


#include "vkshare_util.h"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>

#ifdef __HAIKU__
#include <OS.h>
#else
#include <time.h>
static int64_t
system_time(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000ll + t.tv_nsec / 1000;
}
#endif


enum {
	KIND_OPTIMAL,
	KIND_LINEAR,
	KIND_MODIFIER,
	KIND_COUNT
};

static const char* const kKindNames[] = { "optimal/opaque-fd",
	"linear/opaque-fd", "modifier/dma-buf" };

struct message {
	uint32_t seed;
	uint32_t kind;
	uint64_t size;
	uint32_t type;
	uint32_t ok;
	uint64_t modifier;
	uint64_t row_pitch;
	uint32_t wrong;
	uint32_t pad;
};

#define CLEARS 64


static int
send_message(int socket, const struct message* m, const int* fds, int count)
{
	char control[CMSG_SPACE(4 * sizeof(int))];
	memset(control, 0, sizeof(control));
	struct iovec vec = { (void*)m, sizeof(*m) };
	struct msghdr message;
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vec;
	message.msg_iovlen = 1;
	if (count > 0) {
		message.msg_control = control;
		message.msg_controllen = CMSG_SPACE(count * sizeof(int));
		struct cmsghdr* header = CMSG_FIRSTHDR(&message);
		header->cmsg_level = SOL_SOCKET;
		header->cmsg_type = SCM_RIGHTS;
		header->cmsg_len = CMSG_LEN(count * sizeof(int));
		memcpy(CMSG_DATA(header), fds, count * sizeof(int));
	}
	return sendmsg(socket, &message, 0) == sizeof(*m) ? 0 : -1;
}


static int
receive_message(int socket, struct message* m, int* fds, int count)
{
	char control[CMSG_SPACE(4 * sizeof(int))];
	struct iovec vec = { m, sizeof(*m) };
	struct msghdr message;
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vec;
	message.msg_iovlen = 1;
	message.msg_control = control;
	message.msg_controllen = sizeof(control);
	if (recvmsg(socket, &message, MSG_WAITALL) != sizeof(*m))
		return -1;
	int received = 0;
	struct cmsghdr* header = CMSG_FIRSTHDR(&message);
	if (header != NULL && header->cmsg_type == SCM_RIGHTS) {
		received = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		memcpy(fds, CMSG_DATA(header),
			(received < count ? received : count) * sizeof(int));
	}
	return received == count ? 0 : -1;
}


static VkImageTiling
tiling_of(uint32_t kind)
{
	return kind == KIND_OPTIMAL ? VK_IMAGE_TILING_OPTIMAL
		: kind == KIND_LINEAR ? VK_IMAGE_TILING_LINEAR
		: VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
}


static VkExternalMemoryHandleTypeFlagBits
handle_of(uint32_t kind)
{
	return kind == KIND_MODIFIER
		? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
		: VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
}


//	#pragma mark - the child


static int
child(int socket)
{
	struct vk vk;
	if (!vk_init(&vk))
		return 2;
	struct host_buffer buffer;
	host_buffer_create(&vk, SHARE_WIDTH * SHARE_HEIGHT * 4, &buffer);

	while (true) {
		struct message m;
		int fds[2];
		if (receive_message(socket, &m, fds, 2) != 0)
			break;
		if (m.kind == KIND_COUNT)
			break;

		struct shared_image image;
		shared_image_create(&vk, tiling_of(m.kind), handle_of(m.kind),
			m.modifier, m.row_pitch, fds[0], m.size, m.type, &image);
		VkSemaphore ready = semaphore_create(&vk, 0);
		semaphore_import(&vk, ready,
			VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT, fds[1]);

		// the parent's pattern out, after its semaphore
		VkExportFenceCreateInfo exportFence
			= { VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO };
		exportFence.handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
		VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
			&exportFence };
		VkFence fence;
		VK(vkCreateFence(vk.device, &fenceInfo, NULL, &fence));
		VkCommandBuffer commands = commands_begin(&vk);
		image_barrier(commands, image.image, VK_IMAGE_LAYOUT_GENERAL,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			VK_QUEUE_FAMILY_EXTERNAL, vk.family);
		record_download(commands, image.image, buffer.buffer);
		submit(&vk, commands, ready, VK_NULL_HANDLE, fence);

		VkFenceGetFdInfoKHR getFence
			= { VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR };
		getFence.fence = fence;
		getFence.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
		int fenceFd = -1;
		VK(vk.GetFenceFd(vk.device, &getFence, &fenceFd));
		// (the export reset the fence: the sync file is what is waited for)
		int mine = dup(fenceFd);
		struct message reply = m;
		send_message(socket, &reply, &fenceFd, 1);
		close(fenceFd);
		struct pollfd p = { mine, POLLIN, 0 };
		bool signaled = poll(&p, 1, 10000) == 1 && (p.revents & POLLIN) != 0;
		close(mine);

		reply.wrong = signaled ? check_pattern(buffer.data, m.seed)
			: SHARE_WIDTH * SHARE_HEIGHT;

		// its own pattern in, signaling a semaphore exported as a sync file
		uint32_t* pixels = buffer.data;
		fill_pattern(pixels, m.seed + 1);
		VkSemaphore done = semaphore_create(&vk,
			VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
		VkCommandBuffer upload = commands_begin(&vk);
		image_barrier(upload, image.image,
			VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
			VK_QUEUE_FAMILY_IGNORED);
		record_upload(upload, image.image, buffer.buffer, CLEARS);
		image_barrier(upload, image.image,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
			vk.family, VK_QUEUE_FAMILY_EXTERNAL);
		submit(&vk, upload, VK_NULL_HANDLE, done, VK_NULL_HANDLE);
		int doneFd = semaphore_fd(&vk, done,
			VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
		reply.ok = reply.wrong == 0;
		send_message(socket, &reply, &doneFd, 1);
		close(doneFd);

		VK(vkQueueWaitIdle(vk.queue));
		vkFreeCommandBuffers(vk.device, vk.pool, 1, &commands);
		vkFreeCommandBuffers(vk.device, vk.pool, 1, &upload);
		vkDestroyFence(vk.device, fence, NULL);
		vkDestroySemaphore(vk.device, ready, NULL);
		vkDestroySemaphore(vk.device, done, NULL);
		shared_image_destroy(&vk, &image);
	}

	host_buffer_destroy(&vk, &buffer);
	vk_fini(&vk);
	return 0;
}


//	#pragma mark - the parent


static void
round_of(struct vk* vk, int socket, uint32_t kind, uint32_t seed,
	struct host_buffer* buffer, int64_t* pollWaited)
{
	struct shared_image image;
	shared_image_create(vk, tiling_of(kind), handle_of(kind),
		DRM_FORMAT_MOD_NONE_VALUE, 0, -1, 0, 0, &image);
	VkSemaphore ready = semaphore_create(vk,
		VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT);

	fill_pattern(buffer->data, seed);
	VkCommandBuffer commands = commands_begin(vk);
	image_barrier(commands, image.image, VK_IMAGE_LAYOUT_UNDEFINED,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
		VK_QUEUE_FAMILY_IGNORED);
	record_upload(commands, image.image, buffer->buffer, CLEARS);
	image_barrier(commands, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_LAYOUT_GENERAL, vk->family, VK_QUEUE_FAMILY_EXTERNAL);
	submit(vk, commands, VK_NULL_HANDLE, ready, VK_NULL_HANDLE);

	struct message m;
	memset(&m, 0, sizeof(m));
	m.seed = seed;
	m.kind = kind;
	m.size = image.size;
	m.type = image.type;
	m.modifier = image.modifier;
	m.row_pitch = image.row_pitch;
	int fds[2] = { memory_fd(vk, image.memory, handle_of(kind)),
		semaphore_fd(vk, ready, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT) };
	CHECK(send_message(socket, &m, fds, 2) == 0);
	close(fds[0]);
	close(fds[1]);

	// the child's fence: a sync file of its copy (pending while the
	// parent's clears run), poll()ed, then imported as a fence
	struct message reply;
	int fenceFd = -1;
	CHECK(receive_message(socket, &reply, &fenceFd, 1) == 0);
	int64_t start = system_time();
	struct pollfd p = { fenceFd, POLLIN, 0 };
	CHECK(poll(&p, 1, 10000) == 1 && (p.revents & POLLIN) != 0);
	*pollWaited += system_time() - start;
	VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence childFence;
	VK(vkCreateFence(vk->device, &fenceInfo, NULL, &childFence));
	VkImportFenceFdInfoKHR importFence
		= { VK_STRUCTURE_TYPE_IMPORT_FENCE_FD_INFO_KHR };
	importFence.fence = childFence;
	importFence.flags = VK_FENCE_IMPORT_TEMPORARY_BIT;
	importFence.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
	importFence.fd = fenceFd;
	VK(vk->ImportFenceFd(vk->device, &importFence));
	CHECK(vkWaitForFences(vk->device, 1, &childFence, VK_TRUE,
		10000000000ull) == VK_SUCCESS);

	// the child's pattern, after its semaphore (a sync file)
	int doneFd = -1;
	CHECK(receive_message(socket, &reply, &doneFd, 1) == 0);
	if (reply.wrong != 0) {
		fprintf(stderr, "  %s, seed %u: the child saw %u wrong pixels\n",
			kKindNames[kind], seed, reply.wrong);
	}
	CHECK(reply.ok == 1 && reply.wrong == 0);
	VkSemaphore done = semaphore_create(vk, 0);
	semaphore_import(vk, done, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
		doneFd);
	memset(buffer->data, 0, buffer->size);
	VkFence fence;
	VK(vkCreateFence(vk->device, &fenceInfo, NULL, &fence));
	VkCommandBuffer download = commands_begin(vk);
	image_barrier(download, image.image, VK_IMAGE_LAYOUT_GENERAL,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL,
		vk->family);
	record_download(download, image.image, buffer->buffer);
	submit(vk, download, done, VK_NULL_HANDLE, fence);
	VK(vkWaitForFences(vk->device, 1, &fence, VK_TRUE, UINT64_MAX));
	uint32_t wrong = check_pattern(buffer->data, seed + 1);
	if (wrong != 0) {
		fprintf(stderr, "  %s, seed %u: %u pixels of the child's wrong\n",
			kKindNames[kind], seed, wrong);
	}
	CHECK(wrong == 0);

	VK(vkQueueWaitIdle(vk->queue));
	vkFreeCommandBuffers(vk->device, vk->pool, 1, &commands);
	vkFreeCommandBuffers(vk->device, vk->pool, 1, &download);
	vkDestroyFence(vk->device, fence, NULL);
	vkDestroyFence(vk->device, childFence, NULL);
	vkDestroySemaphore(vk->device, ready, NULL);
	vkDestroySemaphore(vk->device, done, NULL);
	shared_image_destroy(vk, &image);
}


int
main(int argc, char** argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 30;
	struct driver_counts before = driver_counts();

	int sockets[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
		perror("socketpair");
		return 2;
	}
	pid_t pid = fork();
	if (pid == 0) {
		close(sockets[0]);
		alarm(300);
		_exit(child(sockets[1]));
	}
	close(sockets[1]);
	alarm(300);

	struct vk vk;
	if (!vk_init(&vk)) {
		struct message end = { .kind = KIND_COUNT };
		send_message(sockets[0], &end, NULL, 0);
		waitpid(pid, NULL, 0);
		return 2;
	}
	struct host_buffer buffer;
	host_buffer_create(&vk, SHARE_WIDTH * SHARE_HEIGHT * 4, &buffer);

	int64_t start = system_time();
	int64_t pollWaited[KIND_COUNT] = { 0 };
	for (int r = 0; r < rounds && sFailures == 0; r++) {
		for (uint32_t kind = 0; kind < KIND_COUNT; kind++) {
			if (kind == KIND_MODIFIER && !vk.modifiers)
				continue;
			round_of(&vk, sockets[0], kind, (uint32_t)(r * 16 + kind * 4 + 1),
				&buffer, &pollWaited[kind]);
		}
	}
	int64_t elapsed = system_time() - start;

	struct message end;
	memset(&end, 0, sizeof(end));
	end.kind = KIND_COUNT;
	int fds[2] = { -1, -1 };
	send_message(sockets[0], &end, fds, 0);
	int status = 0;
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status)
		&& WEXITSTATUS(status) == 0);
	close(sockets[0]);
	host_buffer_destroy(&vk, &buffer);
	vk_fini(&vk);

	struct driver_counts after = driver_counts();
	CHECK(same_driver_counts(before, after));

	printf("vkshare: %d rounds of %d kinds, %.2f ms a round; the child's "
		"fence poll() waited %.0f/%.0f/%.0f us a round\n", rounds,
		vk.modifiers ? 3 : 2, elapsed / 1000.0 / (rounds > 0 ? rounds : 1),
		(double)pollWaited[0] / rounds, (double)pollWaited[1] / rounds,
		(double)pollWaited[2] / rounds);
	printf("vkshare: %s\n", sFailures == 0 ? "all passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
