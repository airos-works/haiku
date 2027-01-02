/*
 * Distributed under the terms of the MIT License.
 */

// A userlandfs volume with one read-only file backed by a raw device.
// The completion callback sleeps deliberately. Another read on the same
// disk must complete during the sleep. Unmount must drain the callbacks.
#include <fcntl.h>
#include <OS.h>
#include <string.h>
#include <unistd.h>
#include <fs_interface.h>
#include <fs_cache.h>
#include <io_requests.h>

static fs_volume_ops sVolumeOps;
static fs_vnode_ops sNodeOps;
static int sFD = -1;
static void* sCache;
static const off_t kSize = 1024 * 1024;
static int sRoot, sFile;
static int32 sFinished;
static int32 sStarted;


static status_t
get_vecs(void*, io_request*, off_t offset, size_t size, file_io_vec* vecs,
	size_t* count)
{
	vecs[0].offset = offset;
	vecs[0].length = size;
	*count = 1;
	return B_OK;
}


static status_t
finished(void*, io_request*, status_t status, bool partial, size_t bytes)
{
	snooze(500000);
	atomic_add(&sFinished, 1);
	return status;
}


static status_t
run_io(fs_volume*, fs_vnode*, void*, io_request* request)
{
	if (io_request_is_write(request))
		return B_READ_ONLY_DEVICE;
	atomic_add(&sStarted, 1);
	return do_iterative_fd_io(sFD, request, get_vecs, finished, NULL);
}


static status_t
read_file(fs_volume*, fs_vnode*, void*, off_t pos, void* buffer, size_t* length)
{
	return file_cache_read(sCache, pos, buffer, length);
}


static status_t
open_file(fs_volume*, fs_vnode*, int mode, void** cookie)
{
	*cookie = NULL;
	return (mode & O_RWMASK) == O_RDONLY ? B_OK : B_READ_ONLY_DEVICE;
}


static status_t
get_node(fs_volume*, ino_t id, fs_vnode* node, int* type, uint32* flags, bool)
{
	if (id != 2)
		return B_ENTRY_NOT_FOUND;
	node->ops = &sNodeOps;
	node->private_node = &sFile;
	*type = S_IFREG;
	*flags = 0;
	return B_OK;
}


static status_t
lookup(fs_volume* volume, fs_vnode*, const char* name, ino_t* id)
{
	if (strcmp(name, "data") != 0)
		return B_ENTRY_NOT_FOUND;
	*id = 2;
	status_t status = get_vnode(volume, 2, NULL);
	if (status != B_OK)
		return status;
	if (sCache == NULL)
		sCache = file_cache_create(volume->id, 2, kSize);
	if (sCache == NULL) {
		put_vnode(volume, 2);
		return B_NO_MEMORY;
	}
	return B_OK;
}


static status_t
put_node(fs_volume*, fs_vnode* node, bool)
{
	if (node->private_node == &sFile) {
		file_cache_delete(sCache);
		sCache = NULL;
	}
	return B_OK;
}


static status_t
read_stat(fs_volume* volume, fs_vnode* node, struct stat* st)
{
	bool root = node->private_node == &sRoot;
	memset(st, 0, sizeof(*st));
	st->st_dev = volume->id;
	st->st_ino = root ? 1 : 2;
	st->st_mode = root ? S_IFDIR | 0555 : S_IFREG | 0444;
	st->st_size = root ? 0 : kSize;
	st->st_nlink = 1;
	st->st_blksize = 4096;
	return B_OK;
}


static status_t
unmount_volume(fs_volume*)
{
	close(sFD);
	sFD = -1;
	debug_printf("iterative_io_testfs: started %d finished %d\n",
		(int)atomic_get(&sStarted), (int)atomic_get(&sFinished));
	return B_OK;
}


static status_t
mount_volume(fs_volume* volume, const char*, uint32, const char* args, ino_t* root)
{
	if (sFD >= 0)
		return B_BUSY;
	if (args == NULL || args[0] == 0)
		return B_BAD_VALUE;
	sFD = open(args, O_RDONLY);
	if (sFD < 0)
		return B_FILE_ERROR;
	sStarted = sFinished = 0;
	volume->ops = &sVolumeOps;
	sVolumeOps.get_vnode = get_node;
	sVolumeOps.unmount = unmount_volume;
	sNodeOps.lookup = lookup;
	sNodeOps.put_vnode = put_node;
	sNodeOps.read_stat = read_stat;
	sNodeOps.open = open_file;
	sNodeOps.read = read_file;
	sNodeOps.io = run_io;
	*root = 1;
	status_t status = publish_vnode(volume, 1, &sRoot, &sNodeOps, S_IFDIR, 0);
	if (status != B_OK) {
		close(sFD);
		sFD = -1;
	}
	return status;
}


static file_system_module_info sModule;
static struct Setup {
	Setup()
	{
		sModule.info.name = "file_systems/iterative_io_testfs/v1";
		sModule.mount = mount_volume;
	}
} sSetup;

module_info* modules[] = { &sModule.info, NULL };
