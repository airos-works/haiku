/*
 * Copyright 2009-2016, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Lotz <mmlr@mlotz.ch>
 */

#include <new>
#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <unistd.h>

#include <file_systems/fs_ops_support.h>

#include <util/kernel_cpp.h>
#include <util/AutoLock.h>

#include <fs_cache.h>
#include <fs_info.h>
#include <fs_interface.h>
#include <io_requests.h>

#include <AutoDeleter.h>
#include <debug.h>
#include <KernelExport.h>
#include <NodeMonitor.h>
#include <slab/Slab.h>
#include <thread.h>
#include <vfs.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/vm_priv.h>
#include <vm/VMCache.h>

#include "IORequest.h"
#include "VMAnonymousNoSwapCache.h"
#include "vnode_store.h"


//#define TRACE_OVERLAY
#ifdef TRACE_OVERLAY
#define TRACE(x...)			dprintf("write_overlay: " x)
#define TRACE_VOLUME(x...)	dprintf("write_overlay: " x)
#define TRACE_ALWAYS(x...)	dprintf("write_overlay: " x)
#else
#define TRACE(x...)			/* nothing */
#define TRACE_VOLUME(x...)	/* nothing */
#define TRACE_ALWAYS(x...)	dprintf("write_overlay: " x)
#endif


namespace write_overlay {

status_t publish_overlay_vnode(fs_volume *volume, ino_t inodeNumber,
	void *privateNode, int type);

class OverlayInode;


// Attributes and symbolic links up to this size are kept in one piece of the
// heap: a page each would be many times the size of most of them.
static const size_t kMaxSmallDataSize = 2048;
static const size_t kMinSmallDataSize = 32;

// the pages a read() or write() works on at a time
static const uint32 kMaxTransferPages = 32;


/*!	The memory of a file: it has the pages that were changed, and is the only
	place they are in. read(), write() and mappings all use them. They count
	as memory in use like those of ramfs, as there is nowhere to write them.

	For a file of the volume below, the cache that one reads it into is the
	source, as for a private mapping: pages that are not here come from there.
	But no page is in both. One that is written to moves up here instead of
	being copied (VMCache::takes_source_pages), and stays mapped where it is.
	When a file gets shorter, the VM remembers how much of the source is still
	to be seen (VMCache::source_end).

	Large attributes use one as well; that has no vnode.
*/
class OverlayCache final : public VMAnonymousNoSwapCache {
public:
			status_t			Init(OverlayInode* node, struct vnode* vnode,
									off_t size);
			void				SetSource(VMCache* source);
			void				Unset();

	virtual	void				Delete();

	virtual	status_t			Resize(off_t newSize, int priority);
	virtual	ssize_t				Discard(off_t offset, off_t size);
	virtual	status_t			Commit(off_t size, int priority);
	virtual	status_t			Fault(struct VMAddressSpace* aspace,
									off_t offset);

	virtual	status_t			AcquireUnreferencedStoreRef();
	virtual	void				AcquireStoreRef();
	virtual	void				ReleaseStoreRef();

			off_t				SourceSize() const;
			status_t			SetSize(off_t newSize);

protected:
	virtual	void				DeleteObject();

private:
	static	vm_page*			_FindBusyPage(VMCache* cache,
									page_num_t firstPage);
			void				_TrimCommitment();

			struct vnode*		fVnode;
			OverlayInode*		fNode;
};


// what RemoveEntry() may remove: unlink() and rmdir() each want their own
// kind, and an entry that is replaced has to be of the kind replacing it
enum {
	ANY_ENTRY = 0,
	DIRECTORY_ENTRY,
	NON_DIRECTORY_ENTRY
};

// Both cookies start with it: an ioctl() can come with either of them.
enum cookie_type {
	OPEN_COOKIE,
	OPEN_DIR_COOKIE
};


struct open_cookie {
	cookie_type		type;
	OverlayInode *	node;
	int				open_mode;
	void *			super_cookie;
	fs_vnode		super_vnode;
		// Whose cookie that is, ops is NULL if there is none. An attribute can
		// move to another file, or stop using the volume below, while it is
		// open.
};


struct open_dir_cookie {
	cookie_type		type;
	open_dir_cookie *	next;
	uint32			index;
	bool			attribute;
};


struct overlay_dirent {
	ino_t			inode_number;
	char *			name;
	OverlayInode *	node; // only for attributes

	void			dispose(fs_volume *volume, ino_t directoryInode)
					{
						notify_entry_removed(volume->id, directoryInode,
							name, inode_number);
						free(name);
						free(this);
					}

	void			dispose_attribute(fs_volume *volume, ino_t fileInode);
};


class OverlayVolume {
public:
							OverlayVolume(fs_volume *volume);
							~OverlayVolume();

		fs_volume *			Volume() { return fVolume; }
		fs_volume *			SuperVolume() { return fVolume->super_volume; }

		ino_t				BuildInodeNumber() { return fCurrentInodeNumber++; }

		recursive_lock			entryLock;

private:
		fs_volume *			fVolume;
		ino_t				fCurrentInodeNumber;
};


class OverlayInode {
public:
							OverlayInode(OverlayVolume *volume,
								fs_vnode *superVnode, ino_t inodeNumber,
								OverlayInode *parentDir = NULL,
								const char *name = NULL, mode_t mode = 0,
								bool attribute = false,
								type_code attributeType = 0);
							~OverlayInode();

		status_t			InitCheck();

		bool				Lock() { return recursive_lock_lock(&fLock) == B_OK; }
		void				Unlock() { recursive_lock_unlock(&fLock); }

		bool				IsVirtual() { return fIsVirtual; }
		bool				IsModified() { return fIsModified; }
		bool				HasChangedPages() const;
		bool				IsAttribute() { return fIsAttribute; }

		fs_volume *			Volume() { return fVolume->Volume(); }
		fs_volume *			SuperVolume() { return fVolume->SuperVolume(); }

		fs_vnode *			SuperVnode() { return &fSuperVnode; }

		void				SetInodeNumber(ino_t inodeNumber);
		ino_t				InodeNumber() { return fInodeNumber; }

		void				SetModified();
		void				Pin();
		status_t			Unlink();
		status_t			CreateCache();

		status_t			DetachAttribute();
		void				AcquireAttributeRef();
		void				ReleaseAttributeRef();
		void				AttributeRemoved();

		void				SetParentDir(OverlayInode *parentDir);
		status_t			CheckMoveTo(OverlayInode *directory);

		bool				IsDirectory();
		bool				IsNonEmptyDirectory();

		status_t			Lookup(const char *name, ino_t *inodeNumber,
									OverlayInode **_node = NULL);
		status_t			LookupAttribute(const char *name,
								OverlayInode **node);

		void				SetName(const char *name);
		status_t			GetName(char *buffer, size_t bufferSize);

		status_t			CheckAccess(int mode);
		status_t			ReadStat(struct stat *stat);
		status_t			WriteStat(const struct stat *stat, uint32 statMask);

		status_t			Create(const char *name, int openMode, int perms,
								void **cookie, ino_t *newInodeNumber,
								bool attribute = false,
								type_code attributeType = 0);
		status_t			Open(int openMode, void **cookie);
		status_t			Close(void *cookie);
		status_t			FreeCookie(void *cookie);
		status_t			Read(void *cookie, off_t position, void *buffer,
								size_t *length);
		status_t			Write(void *cookie, off_t position,
								const void *buffer, size_t *length);

		status_t			SynchronousIO(void *cookie, IORequest *request);

		status_t			SetFlags(void *cookie, int flags);

		status_t			CreateDir(const char *name, int perms);
		status_t			RemoveDir(const char *name);
		status_t			OpenDir(void **cookie, bool attribute = false);
		status_t			CloseDir(void *cookie);
		status_t			FreeDirCookie(void *cookie);
		status_t			ReadDir(void *cookie, struct dirent *buffer,
								size_t bufferSize, uint32 *num,
								bool attribute = false);
		status_t			RewindDir(void *cookie);

		status_t			CreateSymlink(const char *name, const char *path,
								int mode);
		status_t			ReadSymlink(char *buffer, size_t *bufferSize);

		status_t			AddEntry(overlay_dirent *entry,
								bool attribute = false,
								int replaceKind = ANY_ENTRY);
		void				RestoreEntry(overlay_dirent *entry,
								bool attribute = false);
		status_t			RemoveEntry(const char *name,
								overlay_dirent **entry, bool attribute = false,
								int kind = ANY_ENTRY);

		status_t			CreateSpecialNode(const char *name, mode_t mode,
								OverlayInode **node, ino_t *nodeID);

private:
		bool				_ReadsOriginal() const;
		status_t			_ReadOriginal(void *cookie, off_t position,
								void *buffer, size_t *length);
		status_t			_LoadOriginal(void *cookie);

		status_t			_SetDataSize(off_t newSize);
		status_t			_ResizeSmallData(size_t newSize);
		status_t			_SwitchToCache();
		void				_ClearLastPage();

		status_t			_ReadData(void *cookie, off_t position,
								uint8 *buffer, size_t *length);
		status_t			_WriteData(off_t position, const uint8 *buffer,
								size_t *length);
		status_t			_ReadPages(void *cookie, off_t position,
								uint8 *buffer, size_t *length);
		status_t			_WritePages(off_t position, const uint8 *buffer,
								size_t length);
		uint32				_LockPages(off_t position, uint32 count);
		status_t			_FillPage(vm_page *page, off_t offset);

		status_t			_PopulateStat();
		status_t			_PopulateDirents();
		status_t			_PopulateAttributeDirents();
		status_t			_CreateCommon(const char *name, int type, int perms,
								ino_t *newInodeNumber, OverlayInode **node,
								bool attribute, type_code attributeType, bool exclusive = false);

		recursive_lock		fLock;
		OverlayVolume *		fVolume;
		ino_t				fParentID;
		const char *		fName;
		fs_vnode			fSuperVnode;
		ino_t				fInodeNumber;
		OverlayCache *		fCache;
		uint8 *				fSmallData;
		size_t				fSmallDataCapacity;
		overlay_dirent **	fDirents;
		uint32				fDirentCount;
		overlay_dirent **	fAttributeDirents;
		uint32				fAttributeDirentCount;
		open_dir_cookie *	fDirCookies;
		struct stat			fStat;
		bool				fHasStat;
		bool				fHasDirents;
		bool				fHasAttributeDirents;
		bool				fIsVirtual;
		bool				fIsAttribute;
		bool				fIsModified;
		bool				fIsDataModified;
		int32				fIsPinned;
		int32				fIsUnlinked;
		int32				fAttributeRefs;
};


inline void
overlay_dirent::dispose_attribute(fs_volume *volume, ino_t fileInode)
{
	if (node != NULL) {
		node->AttributeRemoved();
		node->ReleaseAttributeRef();
	}
	notify_attribute_changed(volume->id, -1, fileInode, name, B_ATTR_REMOVED);
	free(name);
	free(this);
}


static timespec
current_time()
{
	bigtime_t now = real_time_clock_usecs();
	timespec result = { now / 1000000, (long)(now % 1000000) * 1000 };
	return result;
}


/*!	What a write() must leave for the running programs: they crash without
	memory, while there is an error for a volume that is full.
*/
static uint64
memory_kept_free()
{
	return MIN((uint64)vm_page_num_pages() * B_PAGE_SIZE / 32,
		(uint64)64 * 1024 * 1024);
}


//	#pragma mark OverlayVolume


OverlayVolume::OverlayVolume(fs_volume *volume)
	:	fVolume(volume),
		fCurrentInodeNumber((ino_t)1 << 60)
{
	recursive_lock_init(&entryLock, "overlay directory changes");
}


OverlayVolume::~OverlayVolume()
{
	recursive_lock_destroy(&entryLock);
}


//	#pragma mark OverlayCache


status_t
OverlayCache::Init(OverlayInode* node, struct vnode* vnode, off_t size)
{
	fNode = node;
	fVnode = vnode;

	// Memory is committed page by page: a file can have large holes.
	status_t status = VMAnonymousNoSwapCache::Init(true, 0, 0, 0);
	if (status != B_OK)
		return status;

	temporary = 1;
	type = CACHE_TYPE_OTHER;
	takes_source_pages = 1;
	virtual_end = size;
	return B_OK;
}


/*!	Both caches must be locked. Unlike AddConsumer(), this does not get a
	reference to the vnode of the source: it is our own vnode, that would
	never go away then.
*/
void
OverlayCache::SetSource(VMCache* newSource)
{
	source = newSource;
	source->consumers.Add(this);
	source->AcquireRefLocked();
}


/*!	The node goes away. */
void
OverlayCache::Unset()
{
	Lock();
	fNode = NULL;
	ReleaseRefAndUnlock();
}


void
OverlayCache::Delete()
{
	if (source != NULL) {
		VMCache* oldSource = source;
		oldSource->Lock();
		oldSource->consumers.Remove(this);
		source = NULL;
		oldSource->ReleaseRefAndUnlock();
	}

	VMAnonymousNoSwapCache::Delete();
}


/*!	Gives back what is committed for pages that are gone. */
void
OverlayCache::_TrimCommitment()
{
	const off_t needed = (off_t)page_count * B_PAGE_SIZE;
	if (committed_size > needed) {
		vm_unreserve_memory(committed_size - needed);
		committed_size = needed;
	}
}


status_t
OverlayCache::Resize(off_t newSize, int priority)
{
	status_t status = VMCache::Resize(newSize, priority);
	_TrimCommitment();
	return status;
}


ssize_t
OverlayCache::Discard(off_t offset, off_t size)
{
	// The pages would come back as those of the original.
	return 0;
}


status_t
OverlayCache::Commit(off_t size, int priority)
{
	AssertLocked();

	// Whoever adds a page commits the memory for it. The VM asks for all of
	// it when an area becomes writable.
	if (size < committed_size)
		_TrimCommitment();
	return B_OK;
}


status_t
OverlayCache::Fault(struct VMAddressSpace* aspace, off_t offset)
{
	// behind the end of the file
	if (offset >= virtual_end)
		return B_BAD_ADDRESS;

	return VMAnonymousNoSwapCache::Fault(aspace, offset);
}


status_t
OverlayCache::AcquireUnreferencedStoreRef()
{
	return B_NOT_SUPPORTED;
}


void
OverlayCache::AcquireStoreRef()
{
	if (fVnode != NULL)
		vfs_acquire_vnode(fVnode);
}


void
OverlayCache::ReleaseStoreRef()
{
	if (fVnode == NULL)
		return;

	// What was written through the mapping that goes away has to stay, also
	// when nobody uses the file any more. (Nobody can take the node from us:
	// we still have a reference to the vnode.)
	if (page_count > 0)
		fNode->Pin();
	vfs_put_vnode(fVnode);
}


/*!	How much of the source is to be seen. */
off_t
OverlayCache::SourceSize() const
{
	return source != NULL ? min_c(source->virtual_end, source_end) : 0;
}


/*!	Changes the size of the file. When it gets shorter, pages of the source
	that are cut off may be mapped, too. They have to go in the same moment in
	which source_end hides them: a page fault relies on finding what is mapped
	in one of the caches it has locked.
*/
status_t
OverlayCache::SetSize(off_t newSize)
{
	const off_t firstByte = PAGE_ALIGN(newSize);
	const page_num_t firstPage = firstByte >> PAGE_SHIFT;

	// Resize() waits for busy pages. That must not happen with both caches
	// locked: whoever has the page may need the other one.
	while (true) {
		Lock();
		if (newSize >= virtual_end)
			break;

		vm_page* page = _FindBusyPage(this, firstPage);
		if (page != NULL) {
			WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, false);
			continue;
		}
		if (source == NULL)
			break;

		source->Lock();
		page = _FindBusyPage(source, firstPage);
		if (page == NULL) {
			// Only the pages go, the source keeps its size: the volume below
			// still has the whole file. Those who read it, or ahead in it,
			// without the lock of the node (see OverlayInode::Read()) may be
			// about to add pages up to its end. They stay hidden.
			const off_t sourceSize = source->virtual_end;
			if (firstByte < sourceSize) {
				source->Resize(firstByte, VM_PRIORITY_USER);
				source->virtual_end = sourceSize;
			}
			break;
		}

		Unlock();
		source->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, false);
	}

	const bool sourceLocked = source != NULL && newSize < virtual_end;
	status_t status = Resize(newSize, VM_PRIORITY_USER);
	if (sourceLocked)
		source->Unlock();
	Unlock();
	return status;
}


/*!	Returns a page from \a firstPage on that VMCache::Resize() would wait for.
	The cache must be locked.
*/
vm_page*
OverlayCache::_FindBusyPage(VMCache* cache, page_num_t firstPage)
{
	VMCachePagesTree::Iterator it = cache->pages.GetIterator(firstPage, true,
		true);
	while (vm_page* page = it.Next()) {
		if (page->busy && !page->busy_io)
			return page;
	}
	return NULL;
}


void
OverlayCache::DeleteObject()
{
	static_assert(sizeof(OverlayCache) <= sizeof(VMVnodeCache),
		"cache too large");
	object_cache_delete(gVnodeCacheObjectCache, this);
}


//	#pragma mark OverlayInode


OverlayInode::OverlayInode(OverlayVolume *volume, fs_vnode *superVnode,
	ino_t inodeNumber, OverlayInode *parentDir, const char *name, mode_t mode,
	bool attribute, type_code attributeType)
	:	fVolume(volume),
		fParentID(parentDir != NULL ? parentDir->InodeNumber() : -1),
		fName(name),
		fInodeNumber(inodeNumber),
		fCache(NULL),
		fSmallData(NULL),
		fSmallDataCapacity(0),
		fDirents(NULL),
		fDirentCount(0),
		fAttributeDirents(NULL),
		fAttributeDirentCount(0),
		fDirCookies(NULL),
		fHasStat(false),
		fHasDirents(false),
		fHasAttributeDirents(false),
		fIsVirtual(superVnode == NULL),
		fIsAttribute(attribute),
		fIsModified(false),
		fIsDataModified(false),
		fIsPinned(0),
		fIsUnlinked(0),
		fAttributeRefs(1)
{
	TRACE("inode created %" B_PRIdINO "\n", fInodeNumber);

	recursive_lock_init(&fLock, "write overlay inode lock");
	if (superVnode != NULL)
		fSuperVnode = *superVnode;
	else {
		fStat.st_dev = SuperVolume()->id;
		fStat.st_ino = fInodeNumber;
		fStat.st_mode = mode;
		fStat.st_nlink = 1;
		fStat.st_uid = geteuid();
		fStat.st_gid = getegid();
		fStat.st_size = 0;
		fStat.st_rdev = 0;
		fStat.st_blksize = 1024;
		fStat.st_atim = fStat.st_mtim = fStat.st_ctim = fStat.st_crtim
			= current_time();
		fStat.st_type = attributeType;
		fHasStat = true;
	}
}


OverlayInode::~OverlayInode()
{
	TRACE("inode destroyed %" B_PRIdINO "\n", fInodeNumber);
	if (fCache != NULL)
		fCache->Unset();
	free(fSmallData);

	for (uint32 i = 0; i < fDirentCount; i++) {
		free(fDirents[i]->name);
		free(fDirents[i]);
	}
	free(fDirents);

	for (uint32 i = 0; i < fAttributeDirentCount; i++) {
		if (fAttributeDirents[i]->node != NULL)
			fAttributeDirents[i]->node->ReleaseAttributeRef();
		free(fAttributeDirents[i]->name);
		free(fAttributeDirents[i]);
	}
	free(fAttributeDirents);

	recursive_lock_destroy(&fLock);
}


status_t
OverlayInode::InitCheck()
{
	return B_OK;
}


void
OverlayInode::SetInodeNumber(ino_t inodeNumber)
{
	RecursiveLocker locker(fLock);
	fInodeNumber = inodeNumber;
}


void
OverlayInode::SetModified()
{
	fIsModified = true;
	if (!fIsAttribute)
		Pin();
}


/*!	Keeps a changed node resident while it has a directory entry: it cannot
	be had from the volume below. Also called when a mapping goes away, with
	the address space locked, so this must not lock the node. Someone who has
	that locked may be waiting for a page of that address space.
*/
void
OverlayInode::Pin()
{
	if (atomic_get(&fIsUnlinked) != 0 || atomic_get(&fIsPinned) != 0)
		return;

	// The reference comes first: Unlink() puts it as soon as the node is
	// marked. (The caller has one, so putting ours never is the last.)
	acquire_vnode(Volume(), fInodeNumber);
	if (atomic_get_and_set(&fIsPinned, 1) != 0) {
		put_vnode(Volume(), fInodeNumber);
		return;
	}

	// unlinked meanwhile, maybe before it saw that the node is pinned
	if (atomic_get(&fIsUnlinked) != 0
		&& atomic_get_and_set(&fIsPinned, 0) != 0) {
		put_vnode(Volume(), fInodeNumber);
	}
}


/*!	Whether the file has pages the volume below doesn't, for example because
	it is mapped and written to.
*/
bool
OverlayInode::HasChangedPages() const
{
	return fCache != NULL && fCache->page_count > 0;
}


status_t
OverlayInode::Unlink()
{
	RecursiveLocker locker(fLock);
	if (!IsDirectory() && fStat.st_nlink > 1) {
		if (!fIsModified)
			SetModified();
		fStat.st_nlink--;
		fName = NULL;
		return B_OK;
	}

	status_t status = remove_vnode(Volume(), fInodeNumber);
	if (status == B_OK) {
		fStat.st_nlink = 0;
		fName = NULL;
		atomic_set(&fIsUnlinked, 1);
		if (atomic_get_and_set(&fIsPinned, 0) != 0)
			put_vnode(Volume(), fInodeNumber);
	}
	return status;
}


/*!	Gives the vnode of a file the cache that keeps the changes. Must be called
	before anyone else can use the vnode: from then on all mappings use that
	cache.
*/
status_t
OverlayInode::CreateCache()
{
	RecursiveLocker locker(fLock);
	status_t status = _PopulateStat();
	if (status != B_OK || !S_ISREG(fStat.st_mode))
		return status;

	struct vnode *vnode;
	status = vfs_lookup_vnode(Volume()->id, fInodeNumber, &vnode);
	if (status != B_OK)
		return status;

	// the cache of the file system below
	VMCache *source = NULL;
	if (!fIsVirtual) {
		status = vfs_get_locked_vnode_cache(vnode, &source, true);
		if (status != B_OK)
			return status;
		if (source->virtual_end < fStat.st_size) {
			// it has not used a cache
			source->Resize(fStat.st_size, VM_PRIORITY_USER);
		}
		source->Unlock();
	}

	OverlayCache *cache = new(gVnodeCacheObjectCache, 0) OverlayCache;
	if (cache == NULL)
		status = B_NO_MEMORY;
	else {
		status = cache->Init(this, vnode, fStat.st_size);
		if (status != B_OK)
			cache->Delete();
	}
	if (status == B_OK && source != NULL) {
		cache->Lock();
		source->Lock();
		cache->SetSource(source);
		source->Unlock();
		cache->Unlock();
	}

	if (source != NULL)
		source->ReleaseRef();
	if (status != B_OK)
		return status;

	vfs_replace_vnode_cache(vnode, cache);
	fCache = cache;
	return B_OK;
}


/*!	To be called before an attribute gets another name or file: the volume below
	only knows it under the old one. Brings its data here, and makes it one of
	those that have never been there. Who has it open can go on using it.
*/
status_t
OverlayInode::DetachAttribute()
{
	RecursiveLocker locker(fLock);
	if (fIsVirtual)
		return B_OK;

	status_t status = _PopulateStat();
	if (status != B_OK)
		return status;

	if (_ReadsOriginal()) {
		open_cookie cookie;
		cookie.super_vnode = fSuperVnode;
		status = fSuperVnode.ops->open_attr(SuperVolume(), &fSuperVnode, fName,
			O_RDONLY, &cookie.super_cookie);
		if (status != B_OK)
			return status;

		status = _LoadOriginal(&cookie);

		if (fSuperVnode.ops->close_attr != NULL) {
			fSuperVnode.ops->close_attr(SuperVolume(), &fSuperVnode,
				cookie.super_cookie);
		}
		if (fSuperVnode.ops->free_attr_cookie != NULL) {
			fSuperVnode.ops->free_attr_cookie(SuperVolume(), &fSuperVnode,
				cookie.super_cookie);
		}
		if (status != B_OK)
			return status;
	}

	fIsVirtual = true;
	return B_OK;
}


/*!	An attribute is used by its directory entry, and by those who have it
	open, also after it has been removed.
*/
void
OverlayInode::AcquireAttributeRef()
{
	atomic_add(&fAttributeRefs, 1);
}


void
OverlayInode::ReleaseAttributeRef()
{
	if (atomic_add(&fAttributeRefs, -1) == 1)
		delete this;
}


void
OverlayInode::AttributeRemoved()
{
	RecursiveLocker locker(fLock);
	fName = NULL;
		// belongs to the entry
}


void
OverlayInode::SetParentDir(OverlayInode *parentDir)
{
	RecursiveLocker locker(fLock);
	fParentID = parentDir->InodeNumber();
	if (fHasDirents && fDirentCount >= 2)
		fDirents[1]->inode_number = parentDir->InodeNumber();
}


// The volume entry lock keeps the parent chain stable during a rename.
status_t
OverlayInode::CheckMoveTo(OverlayInode *directory)
{
	ino_t id = directory->InodeNumber();
	while (id != fInodeNumber) {
		OverlayInode *ancestor;
		status_t status = get_vnode(Volume(), id, (void **)&ancestor);
		if (status != B_OK)
			return status;

		ancestor->Lock();
		if (ancestor->fParentID == -1)
			status = ancestor->_PopulateDirents();
		ino_t parent = ancestor->fParentID;
		ancestor->Unlock();
		put_vnode(Volume(), id);
		if (status != B_OK || parent < 0)
			return status != B_OK ? status : B_ENTRY_NOT_FOUND;
		if (id == parent)
			return B_OK;
		id = parent;
	}
	return B_BAD_VALUE;
}


bool
OverlayInode::IsDirectory()
{
	RecursiveLocker locker(fLock);
	if (!fHasStat)
		_PopulateStat();

	return S_ISDIR(fStat.st_mode);
}


bool
OverlayInode::IsNonEmptyDirectory()
{
	RecursiveLocker locker(fLock);
	if (!fHasStat)
		_PopulateStat();

	if (!S_ISDIR(fStat.st_mode))
		return false;

	if (!fHasDirents)
		_PopulateDirents();

	return fDirentCount > 2; // accounting for "." and ".." entries
}


status_t
OverlayInode::Lookup(const char *name, ino_t *inodeNumber, OverlayInode **_node)
{
	RecursiveLocker locker(fLock);
	if (strcmp(name, "..") == 0 && fParentID != -1) {
		*inodeNumber = fParentID;
		locker.Unlock();
		return get_vnode(Volume(), *inodeNumber, (void **)_node);
	}

	if (!fHasDirents)
		_PopulateDirents();

	for (uint32 i = 0; i < fDirentCount; i++) {
		if (strcmp(fDirents[i]->name, name) == 0) {
			*inodeNumber = fDirents[i]->inode_number;
			locker.Unlock();

			return get_vnode(Volume(), *inodeNumber, (void **)_node);
		}
	}

	return B_ENTRY_NOT_FOUND;
}


/*!	The caller has to release the reference to the attribute it gets. */
status_t
OverlayInode::LookupAttribute(const char *name, OverlayInode **node)
{
	RecursiveLocker locker(fLock);
	if (!fHasAttributeDirents)
		_PopulateAttributeDirents();

	for (uint32 i = 0; i < fAttributeDirentCount; i++) {
		overlay_dirent *dirent = fAttributeDirents[i];
		if (strcmp(dirent->name, name) == 0) {
			if (dirent->node == NULL) {
				OverlayInode *newNode = new(std::nothrow) OverlayInode(fVolume,
					SuperVnode(), fInodeNumber, NULL, dirent->name, 0, true, 0);
				if (newNode == NULL)
					return B_NO_MEMORY;

				status_t result = newNode->InitCheck();
				if (result != B_OK) {
					delete newNode;
					return result;
				}

				dirent->node = newNode;
			}

			dirent->node->AcquireAttributeRef();
			*node = dirent->node;
			return B_OK;
		}
	}

	return B_ENTRY_NOT_FOUND;
}


void
OverlayInode::SetName(const char *name)
{
	RecursiveLocker locker(fLock);
	fName = name;
	if (!fIsModified)
		SetModified();
}


status_t
OverlayInode::GetName(char *buffer, size_t bufferSize)
{
	RecursiveLocker locker(fLock);
	if (fName != NULL) {
		strlcpy(buffer, fName, bufferSize);
		return B_OK;
	}

	if (fIsVirtual || fIsAttribute)
		return B_UNSUPPORTED;

	if (fSuperVnode.ops->get_vnode_name == NULL)
		return B_UNSUPPORTED;

	return fSuperVnode.ops->get_vnode_name(SuperVolume(), &fSuperVnode, buffer,
		bufferSize);
}


// The lower volume knows neither the virtual nodes nor chmod/chown changes
// made since boot. Always use the overlay's current ownership and mode.
status_t
OverlayInode::CheckAccess(int mode)
{
	RecursiveLocker locker(fLock);
	status_t status = _PopulateStat();
	if (status != B_OK)
		return status;
	return check_access_permissions(mode, fStat.st_mode, fStat.st_gid,
		fStat.st_uid);
}


status_t
OverlayInode::ReadStat(struct stat *stat)
{
	RecursiveLocker locker(fLock);
	if (!fHasStat)
		_PopulateStat();

	memcpy(stat, &fStat, sizeof(struct stat));
	stat->st_blocks = (stat->st_size + DEV_BSIZE - 1) / DEV_BSIZE;
	return B_OK;
}


status_t
OverlayInode::WriteStat(const struct stat *stat, uint32 statMask)
{
	if (fIsAttribute)
		return B_UNSUPPORTED;

	RecursiveLocker locker(fLock);
	status_t status = _PopulateStat();
	if (status != B_OK)
		return status;
	status = check_write_stat_permissions(fStat.st_gid, fStat.st_uid,
		fStat.st_mode, statMask, stat);
	if (status != B_OK)
		return status;

	bool sizeChanged = false;
	if (statMask & B_STAT_SIZE) {
		if (fStat.st_size != stat->st_size) {
			if (stat->st_size < 0 || !S_ISREG(fStat.st_mode))
				return B_BAD_VALUE;
			status = _SetDataSize(stat->st_size);
			if (status != B_OK)
				return status;
			sizeChanged = true;
		}
	}

	if (statMask & B_STAT_MODE)
		fStat.st_mode = (fStat.st_mode & ~S_IUMSK) | (stat->st_mode & S_IUMSK);
	if (statMask & B_STAT_UID)
		fStat.st_uid = stat->st_uid;
	if (statMask & B_STAT_GID)
		fStat.st_gid = stat->st_gid;

	if (statMask & B_STAT_MODIFICATION_TIME)
		fStat.st_mtim = stat->st_mtim;
	if (statMask & B_STAT_CREATION_TIME)
		fStat.st_crtim = stat->st_crtim;

	if ((sizeChanged || (statMask & (B_STAT_MODE | B_STAT_UID | B_STAT_GID)) != 0)
		&& (statMask & B_STAT_MODIFICATION_TIME) == 0) {
		fStat.st_mtim = current_time();
		statMask |= B_STAT_MODIFICATION_TIME;
	}

	if (!fIsModified)
		SetModified();

	locker.Unlock();
	notify_stat_changed(SuperVolume()->id, -1, fInodeNumber, statMask);
	return B_OK;
}


status_t
OverlayInode::Create(const char *name, int openMode, int perms, void **cookie,
	ino_t *newInodeNumber, bool attribute, type_code attributeType)
{
	OverlayInode *newNode = NULL;
	status_t result = _CreateCommon(name, attribute ? S_ATTR : S_IFREG, perms,
		newInodeNumber, &newNode, attribute, attributeType, (openMode & O_EXCL) != 0);
	if (result != B_OK)
		return result;

	result = newNode->Open(openMode, cookie);
	if (attribute)
		newNode->ReleaseAttributeRef();
	return result;
}


status_t
OverlayInode::Open(int openMode, void **_cookie)
{
	RecursiveLocker locker(fLock);
	if (!fHasStat)
		_PopulateStat();

	open_cookie *cookie = (open_cookie *)malloc(sizeof(open_cookie));
	if (cookie == NULL)
		return B_NO_MEMORY;

	cookie->type = OPEN_COOKIE;
	cookie->open_mode = openMode;
	cookie->node = this;
	cookie->super_cookie = NULL;
	cookie->super_vnode.ops = NULL;
	*_cookie = cookie;

	if (!fIsVirtual
		&& (fIsAttribute ? fSuperVnode.ops->open_attr == NULL
			: fSuperVnode.ops->open == NULL)) {
		free(cookie);
		return B_UNSUPPORTED;
	}

	if (fIsAttribute && !fIsVirtual && fName == NULL) {
		// removed after it was looked up
		free(cookie);
		return B_ENTRY_NOT_FOUND;
	}

	if ((openMode & O_TRUNC) != 0 && fStat.st_size != 0) {
		status_t status = _SetDataSize(0);
		if (status != B_OK) {
			free(cookie);
			return status;
		}

		fStat.st_mtim = current_time();
		notify_stat_changed(SuperVolume()->id, -1, fInodeNumber,
			B_STAT_SIZE | B_STAT_MODIFICATION_TIME);
	}

	if (fIsAttribute)
		AcquireAttributeRef();
	if (fIsVirtual)
		return B_OK;

	openMode &= ~(O_RDWR | O_WRONLY | O_TRUNC | O_CREAT);
	status_t result;
	if (fIsAttribute) {
		result = fSuperVnode.ops->open_attr(SuperVolume(), &fSuperVnode,
			fName, openMode, &cookie->super_cookie);
	} else {
		result = fSuperVnode.ops->open(SuperVolume(), &fSuperVnode,
			openMode, &cookie->super_cookie);
	}

	if (result != B_OK) {
		free(cookie);
		if (fIsAttribute)
			ReleaseAttributeRef();
				// (the caller has one)
		return result;
	}

	cookie->super_vnode = fSuperVnode;
	return B_OK;
}


status_t
OverlayInode::Close(void *_cookie)
{
	open_cookie *cookie = (open_cookie *)_cookie;
	fs_vnode *superVnode = &cookie->super_vnode;
	if (superVnode->ops == NULL)
		return B_OK;

	if (fIsAttribute) {
		return superVnode->ops->close_attr(SuperVolume(), superVnode,
			cookie->super_cookie);
	}

	return superVnode->ops->close(SuperVolume(), superVnode,
		cookie->super_cookie);
}


status_t
OverlayInode::FreeCookie(void *_cookie)
{
	status_t result = B_OK;
	open_cookie *cookie = (open_cookie *)_cookie;
	fs_vnode *superVnode = &cookie->super_vnode;
	if (superVnode->ops != NULL) {
		if (fIsAttribute) {
			result = superVnode->ops->free_attr_cookie(SuperVolume(),
				superVnode, cookie->super_cookie);
		} else {
			result = superVnode->ops->free_cookie(SuperVolume(),
				superVnode, cookie->super_cookie);
		}
	}

	free(cookie);
	if (fIsAttribute)
		ReleaseAttributeRef();
	return result;
}


/*!	Whether the data still is what the volume below has, and nothing of it is
	here. (A file always has its cache here, which may be empty.)
*/
bool
OverlayInode::_ReadsOriginal() const
{
	return !fIsVirtual && fCache == NULL && !fIsDataModified;
}


status_t
OverlayInode::_ReadOriginal(void *_cookie, off_t position, void *buffer,
	size_t *length)
{
	open_cookie *cookie = (open_cookie *)_cookie;
	if (cookie == NULL)
		return B_BAD_VALUE;

	if (fIsAttribute) {
		return cookie->super_vnode.ops->read_attr(SuperVolume(),
			&cookie->super_vnode, cookie->super_cookie, position, buffer,
			length);
	}
	return fSuperVnode.ops->read(SuperVolume(), &fSuperVnode,
		cookie->super_cookie, position, buffer, length);
}


status_t
OverlayInode::Read(void *_cookie, off_t position, void *buffer, size_t *length)
{
	RecursiveLocker locker(fLock);
	const size_t toRead = *length;
	*length = 0;

	status_t status = _PopulateStat();
	if (status != B_OK)
		return status;
	if (position < 0)
		return B_BAD_VALUE;
	if (position >= fStat.st_size)
		return B_OK;

	size_t bytes = (size_t)MIN(fStat.st_size - position, (off_t)toRead);

	if (_ReadsOriginal()
		|| (fCache != NULL && fCache->page_count == 0
			&& position + (off_t)bytes <= fCache->SourceSize())) {
		// Nothing has been changed, as with most files. Those who read it
		// need not wait for each other.
		locker.Unlock();
		*length = bytes;
		return _ReadOriginal(_cookie, position, buffer, length);
	}

	*length = bytes;
	return _ReadData(_cookie, position, (uint8 *)buffer, length);
}


status_t
OverlayInode::Write(void *_cookie, off_t position, const void *buffer,
	size_t *length)
{
	RecursiveLocker locker(fLock);
	const size_t toWrite = *length;
	*length = 0;

	status_t status = _PopulateStat();
	if (status != B_OK)
		return status;

	open_cookie *cookie = (open_cookie *)_cookie;
	if (cookie != NULL && (cookie->open_mode & O_APPEND) != 0)
		position = fStat.st_size;

	if (position < 0 || toWrite > (uint64)(INT64_MAX - B_PAGE_SIZE - position))
		return B_BAD_VALUE;
	if (toWrite == 0)
		return B_OK;

	if (_ReadsOriginal()) {
		status = _LoadOriginal(_cookie);
		if (status != B_OK)
			return status;
	}
	if (!fIsModified)
		SetModified();

	const off_t oldSize = fStat.st_size;
	*length = toWrite;
	status = _WriteData(position, (const uint8 *)buffer, length);
	if (*length == 0)
		return status;

	fStat.st_mtim = current_time();

	if (!fIsAttribute) {
		notify_stat_changed(SuperVolume()->id, -1, fInodeNumber,
			B_STAT_MODIFICATION_TIME
				| (fStat.st_size != oldSize ? B_STAT_SIZE : 0));
	} else if (fName != NULL) {
		notify_attribute_changed(SuperVolume()->id, -1, fInodeNumber, fName,
			B_ATTR_CHANGED);
	}

	return B_OK;
}


/*!	The first change of an attribute the volume below has brings all of it
	here: most are small.
*/
status_t
OverlayInode::_LoadOriginal(void *cookie)
{
	const off_t size = fStat.st_size;
	if (size > 0) {
		const size_t bufferSize = (size_t)MIN(size, (off_t)65536);
		void *buffer = malloc(bufferSize);
		if (buffer == NULL)
			return B_NO_MEMORY;
		MemoryDeleter bufferDeleter(buffer);

		fStat.st_size = 0;
		status_t status = B_OK;
		while (fStat.st_size < size) {
			size_t length = (size_t)MIN(size - fStat.st_size,
				(off_t)bufferSize);
			status = _ReadOriginal(cookie, fStat.st_size, buffer, &length);
			if (status == B_OK && length == 0)
				status = B_IO_ERROR;
			if (status == B_OK) {
				const size_t expected = length;
				status = _WriteData(fStat.st_size, (uint8 *)buffer, &length);
				if (status == B_OK && length < expected)
					status = B_DEVICE_FULL;
			}
			if (status != B_OK)
				break;
		}

		if (status != B_OK) {
			// back to the original
			if (fCache != NULL) {
				fCache->Unset();
				fCache = NULL;
			}
			free(fSmallData);
			fSmallData = NULL;
			fSmallDataCapacity = 0;
			fStat.st_size = size;
			return status;
		}
	}

	fIsDataModified = true;
	return B_OK;
}


/*!	Changes the size of the data. What is cut off is gone, and reads as zeros
	when the file grows again.
*/
status_t
OverlayInode::_SetDataSize(off_t newSize)
{
	if (newSize > INT64_MAX - B_PAGE_SIZE)
		return B_FILE_TOO_LARGE;

	// (size 0 is the only one the VFS sets for attributes)
	if (_ReadsOriginal() && newSize != 0)
		return B_UNSUPPORTED;

	const off_t oldSize = fStat.st_size;

	if (fCache == NULL && newSize > (off_t)kMaxSmallDataSize) {
		status_t status = _SwitchToCache();
		if (status != B_OK)
			return status;
	}

	if (fCache == NULL) {
		status_t status = _ResizeSmallData(newSize);
		if (status != B_OK)
			return status;
		if (newSize > oldSize)
			memset(fSmallData + oldSize, 0, newSize - oldSize);
	} else {
		if (newSize > oldSize)
			_ClearLastPage();
		else if (newSize % B_PAGE_SIZE != 0 && newSize < fCache->SourceSize()) {
			// The original's page behind the new end would still be seen:
			// have the page here, so that Resize() can clear its rest.
			status_t status = _WritePages(newSize, NULL, 1);
			if (status != B_OK)
				return status;
		}

		status_t status = fCache->SetSize(newSize);
		if (status != B_OK)
			return status;
	}

	fStat.st_size = newSize;
	fIsDataModified = true;
	if (!fIsModified)
		SetModified();
	return B_OK;
}


status_t
OverlayInode::_ResizeSmallData(size_t newSize)
{
	size_t capacity = kMinSmallDataSize;
	while (capacity < newSize)
		capacity *= 2;
	if (newSize == 0) {
		free(fSmallData);
		fSmallData = NULL;
		capacity = 0;
	} else if (capacity != fSmallDataCapacity) {
		uint8 *newData = (uint8 *)realloc(fSmallData, capacity);
		if (newData == NULL)
			return B_NO_MEMORY;
		fSmallData = newData;
	}

	fSmallDataCapacity = capacity;
	return B_OK;
}


/*!	The data of an attribute or symbolic link gets too large for the heap. */
status_t
OverlayInode::_SwitchToCache()
{
	OverlayCache *cache = new(gVnodeCacheObjectCache, 0) OverlayCache;
	if (cache == NULL)
		return B_NO_MEMORY;

	const size_t size = fSmallData != NULL ? fStat.st_size : 0;
	status_t status = cache->Init(NULL, NULL, size);
	if (status != B_OK) {
		cache->Delete();
		return status;
	}

	fCache = cache;
	if (size > 0) {
		status = _WritePages(0, fSmallData, size);
		if (status != B_OK) {
			fCache = NULL;
			cache->Unset();
			return status;
		}
	}

	free(fSmallData);
	fSmallData = NULL;
	fSmallDataCapacity = 0;
	return B_OK;
}


/*!	To be called before the file grows: a mapping can have left something
	behind its end, in its last page, that must not become part of it.
*/
void
OverlayInode::_ClearLastPage()
{
	const uint32 bytes = fStat.st_size % B_PAGE_SIZE;
	if (bytes == 0)
		return;

	AutoLocker<VMCache> locker(fCache);
	while (true) {
		vm_page *page = fCache->LookupPage(fStat.st_size);
		if (page == NULL)
			break;
		if (page->busy) {
			fCache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
			continue;
		}

		vm_memset_physical((phys_addr_t)page->PhysicalPageNumber()
			* B_PAGE_SIZE + bytes, 0, B_PAGE_SIZE - bytes);
		page->modified = true;
		break;
	}
}


/*!	Reads data that is here, or partly here, up to the end of the file.
	Like for the file cache, the pages it works on are busy while the data is
	copied, and that must not wait for a page: it could be one of ours, when
	the buffer is a mapping of the same file. If a page is missing, the buffer
	is locked into memory without any of our pages busy, and it goes on. That
	the node is locked meanwhile is no problem, page faults don't need it.
*/
status_t
OverlayInode::_ReadData(void *cookie, off_t position, uint8 *buffer,
	size_t *_length)
{
	const size_t length = *_length;
	*_length = 0;

	if (fCache == NULL) {
		status_t status = B_OK;
		if (IS_USER_ADDRESS(buffer))
			status = user_memcpy(buffer, fSmallData + position, length);
		else
			memcpy(buffer, fSmallData + position, length);
		if (status == B_OK)
			*_length = length;
		return status;
	}

	size_t done = 0;
	status_t status = B_OK;
	while (done < length) {
		size_t bytes = length - done;
		status = _ReadPages(cookie, position + done, buffer + done, &bytes);
		if ((status == B_BUSY || status == B_BAD_ADDRESS)
			&& IS_USER_ADDRESS(buffer)) {
			const size_t lockSize = MIN(length - done,
				kMaxTransferPages * B_PAGE_SIZE);
			status = lock_memory(buffer + done, lockSize, B_READ_DEVICE);
			if (status != B_OK) {
				if (status != B_NO_MEMORY)
					status = B_BAD_ADDRESS;
				break;
			}

			bytes = lockSize;
			status = _ReadPages(cookie, position + done, buffer + done, &bytes);
			unlock_memory(buffer + done, lockSize, B_READ_DEVICE);
		}
		if (status != B_OK)
			break;

		done += bytes;
	}

	*_length = done;
	return done > 0 ? B_OK : status;
}


/*!	Reads the next pages that are here, or up to where they begin. \a _length
	is set to how much that was.
*/
status_t
OverlayInode::_ReadPages(void *cookie, off_t position, uint8 *buffer,
	size_t *_length)
{
	size_t length = *_length;
	const page_num_t firstPage = position >> PAGE_SHIFT;
	const bool isUser = IS_USER_ADDRESS(buffer);

	vm_page *pages[kMaxTransferPages];
	uint32 count = 0;

	fCache->Lock();
	while (true) {
		VMCachePagesTree::Iterator it = fCache->pages.GetIterator(firstPage,
			true, true);
		vm_page *page = it.Next();
		if (page == NULL || page->cache_offset != firstPage) {
			// not here
			if (page != NULL) {
				length = (size_t)MIN((off_t)length,
					((off_t)page->cache_offset << PAGE_SHIFT) - position);
			}
			break;
		}

		if (page->busy) {
			fCache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
			continue;
		}

		const uint32 maxPages = MIN(kMaxTransferPages,
			(position % B_PAGE_SIZE + length + B_PAGE_SIZE - 1) / B_PAGE_SIZE);
		while (page != NULL && page->cache_offset == firstPage + count
			&& !page->busy && count < maxPages) {
			page->busy = true;
			pages[count++] = page;
			page = it.Next();
		}
		break;
	}
	const off_t sourceSize = fCache->SourceSize();
	fCache->Unlock();

	status_t status = B_OK;
	if (count == 0) {
		if (position < sourceSize) {
			length = (size_t)MIN((off_t)length, sourceSize - position);
			status = _ReadOriginal(cookie, position, buffer, &length);
			if (status == B_OK && length == 0)
				status = B_IO_ERROR;
		} else if (isUser)
			status = user_memset(buffer, 0, length);
		else
			memset(buffer, 0, length);

		*_length = length;
		return status;
	}

	thread_get_current_thread()->page_fault_waits_allowed--;

	size_t done = 0;
	uint32 pageOffset = position % B_PAGE_SIZE;
	for (uint32 i = 0; i < count; i++) {
		const size_t bytes = MIN(length - done,
				(size_t)B_PAGE_SIZE - pageOffset);
		status = vm_memcpy_from_physical(buffer + done,
			(phys_addr_t)pages[i]->PhysicalPageNumber() * B_PAGE_SIZE
				+ pageOffset, bytes, isUser);
		if (status != B_OK)
			break;
		done += bytes;
		pageOffset = 0;
	}

	thread_get_current_thread()->page_fault_waits_allowed++;

	fCache->Lock();
	for (uint32 i = 0; i < count; i++)
		fCache->MarkPageUnbusy(pages[i]);
	fCache->Unlock();

	*_length = done;
	return done > 0 ? B_OK : status;
}


/*!	Writes data that is kept here, also behind the end of the file. An error
	is returned only if nothing could be written.
*/
status_t
OverlayInode::_WriteData(off_t position, const uint8 *buffer, size_t *_length)
{
	const size_t length = *_length;
	const off_t end = position + length;
	*_length = 0;

	if (fCache == NULL && end > (off_t)kMaxSmallDataSize) {
		status_t status = _SwitchToCache();
		if (status != B_OK)
			return status;
	}

	if (fCache == NULL) {
		if (end > fStat.st_size) {
			status_t status = _ResizeSmallData(end);
			if (status != B_OK)
				return status;
			memset(fSmallData + fStat.st_size, 0, end - fStat.st_size);
		}

		status_t status = B_OK;
		if (IS_USER_ADDRESS(buffer))
			status = user_memcpy(fSmallData + position, buffer, length);
		else
			memcpy(fSmallData + position, buffer, length);
		if (status != B_OK)
			return status;

		if (end > fStat.st_size)
			fStat.st_size = end;
		*_length = length;
		return B_OK;
	}

	if (end > fStat.st_size)
		_ClearLastPage();

	size_t done = 0;
	status_t status = B_OK;
	while (done < length) {
		const off_t offset = position + done;
		const size_t bytes = MIN(length - done,
			(size_t)(kMaxTransferPages * B_PAGE_SIZE - offset % B_PAGE_SIZE));
		status = _WritePages(offset, buffer + done, bytes);
		if ((status == B_BUSY || status == B_BAD_ADDRESS)
			&& IS_USER_ADDRESS(buffer)) {
			// see _ReadData()
			status = lock_memory((void *)(buffer + done), bytes, 0);
			if (status != B_OK) {
				if (status != B_NO_MEMORY)
					status = B_BAD_ADDRESS;
				break;
			}

			status = _WritePages(offset, buffer + done, bytes);
			unlock_memory((void *)(buffer + done), bytes, 0);
		}
		if (status != B_OK)
			break;

		done += bytes;
		if (offset + (off_t)bytes > fStat.st_size)
			fStat.st_size = offset + bytes;
	}

	*_length = done;
	return done > 0 ? B_OK : status;
}


/*!	Writes at most kMaxTransferPages pages, all or nothing of the new ones.
	Without a \a buffer, the page is only made one of the changed ones. The
	size of the cache is increased where needed, but not fStat.st_size.
*/
status_t
OverlayInode::_WritePages(off_t position, const uint8 *buffer, size_t length)
{
	const off_t start = ROUNDDOWN(position, (off_t)B_PAGE_SIZE);
	const off_t end = position + length;
	const uint32 count = (ROUNDUP(end, (off_t)B_PAGE_SIZE) - start)
		/ B_PAGE_SIZE;

	// Get memory for the pages that are missing. Mostly the first look at
	// the cache tells how many.
	VMCache *source = fCache->source;
	vm_page_reservation reservation = {};
	uint32 reserved = 0;
	uint32 missing;
	while (true) {
		missing = _LockPages(start, count);
		if (missing <= reserved)
			break;

		if (source != NULL)
			source->Unlock();
		fCache->Unlock();

		const uint64 more = (uint64)(missing - reserved) * B_PAGE_SIZE;
		if (vm_available_memory() < (off_t)(more + memory_kept_free())
			|| vm_try_reserve_memory(more, VM_PRIORITY_USER, 1000000)
				!= B_OK) {
			vm_unreserve_memory((uint64)reserved * B_PAGE_SIZE);
			vm_page_unreserve_pages(&reservation);
			return B_DEVICE_FULL;
		}
		// Give back the reserved pages first: others may be waiting for
		// those, and we for theirs.
		vm_page_unreserve_pages(&reservation);
		vm_page_reserve_pages(&reservation, missing, VM_PRIORITY_USER);
		reserved = missing;
	}

	// The caches are locked, none of the pages is busy, and neither is one of
	// the source that is missing here.
	const off_t oldEnd = fCache->virtual_end;
	if (end > oldEnd)
		fCache->Resize(end, VM_PRIORITY_USER);
	fCache->committed_size += (off_t)missing * B_PAGE_SIZE;

	vm_page *pages[kMaxTransferPages];
	uint32 newPages = 0;
		// bit mask
	uint32 pagesToFill = 0;
	STATIC_ASSERT(kMaxTransferPages <= 32);

	for (uint32 i = 0; i < count; i++) {
		const off_t offset = start + (off_t)i * B_PAGE_SIZE;
		vm_page *page = fCache->LookupPage(offset);
		if (page == NULL && offset < fCache->SourceSize()) {
			page = source->LookupPage(offset);
			if (page != NULL) {
				DEBUG_PAGE_ACCESS_START(page);
				vm_page_set_state(page, page->IsMapped()
					? PAGE_STATE_ACTIVE : PAGE_STATE_WIRED);
				fCache->MovePage(page);
				DEBUG_PAGE_ACCESS_END(page);
			}
		}
		if (page == NULL) {
			const bool partial = position > offset
				|| end < offset + B_PAGE_SIZE;
			page = vm_page_allocate_page(&reservation, PAGE_STATE_WIRED
				| (partial ? VM_PAGE_ALLOC_CLEAR : 0));
			fCache->InsertPage(page, offset);
			DEBUG_PAGE_ACCESS_END(page);

			newPages |= 1U << i;
			if (partial && offset < fCache->SourceSize())
				pagesToFill |= 1U << i;
		}

		page->busy = true;
		pages[i] = page;
	}
	if (source != NULL)
		source->Unlock();
	fCache->Unlock();

	if (reserved > missing)
		vm_unreserve_memory((uint64)(reserved - missing) * B_PAGE_SIZE);
	vm_page_unreserve_pages(&reservation);

	// what the original has around the new data
	status_t status = B_OK;
	for (uint32 i = 0; i < count && status == B_OK; i++) {
		if ((pagesToFill & (1U << i)) != 0)
			status = _FillPage(pages[i], start + (off_t)i * B_PAGE_SIZE);
	}

	if (buffer != NULL && status == B_OK) {
		const bool isUser = IS_USER_ADDRESS(buffer);
		thread_get_current_thread()->page_fault_waits_allowed--;

		size_t done = 0;
		uint32 pageOffset = position - start;
		for (uint32 i = 0; i < count; i++) {
			const size_t bytes = MIN(length - done,
				(size_t)B_PAGE_SIZE - pageOffset);
			status = vm_memcpy_to_physical(
				(phys_addr_t)pages[i]->PhysicalPageNumber() * B_PAGE_SIZE
					+ pageOffset, buffer + done, bytes, isUser);
			if (status != B_OK)
				break;
			done += bytes;
			pageOffset = 0;
		}

		thread_get_current_thread()->page_fault_waits_allowed++;
	}

	fCache->Lock();
	for (uint32 i = 0; i < count; i++) {
		vm_page *page = pages[i];
		if (status != B_OK && (newPages & (1U << i)) != 0) {
			DEBUG_PAGE_ACCESS_START(page);
			fCache->NotifyPageEvents(page, PAGE_EVENT_NOT_BUSY);
			fCache->RemovePage(page);
			vm_page_free(fCache, page);
			continue;
		}

		// without it, the page could be taken for one that can be dropped
		page->modified = true;
		fCache->MarkPageUnbusy(page);
	}
	if (status != B_OK) {
		// also gives back the memory of the pages that are gone
		fCache->Resize(oldEnd, VM_PRIORITY_USER);
	}
	fCache->Unlock();

	return status;
}


/*!	Locks the cache and its source, with none of \a count pages from
	\a position on busy, neither here nor, if it is not here, in the source.
	Returns how many are not here.
*/
uint32
OverlayInode::_LockPages(off_t position, uint32 count)
{
	VMCache *source = fCache->source;
	fCache->Lock();

restart:
	uint32 missing = 0;
	const off_t sourceSize = fCache->SourceSize();
	if (source != NULL)
		source->Lock();

	for (uint32 i = 0; i < count; i++) {
		const off_t offset = position + (off_t)i * B_PAGE_SIZE;
		vm_page *page = fCache->LookupPage(offset);
		if (page != NULL) {
			if (page->busy) {
				if (source != NULL)
					source->Unlock();
				fCache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
				goto restart;
			}
			continue;
		}

		missing++;
		if (offset >= sourceSize)
			continue;

		page = source->LookupPage(offset);
		if (page != NULL && page->busy) {
			// being read
			fCache->Unlock();
			source->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, false);
			fCache->Lock();
			goto restart;
		}
	}

	return missing;
}


/*!	Reads a page of the original, as a page fault does. */
status_t
OverlayInode::_FillPage(vm_page *page, off_t offset)
{
	generic_io_vec vec;
	vec.base = (phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE;
	vec.length = B_PAGE_SIZE;
	generic_size_t bytes = B_PAGE_SIZE;
	return fCache->source->Read(offset, &vec, 1, B_PHYSICAL_IO_REQUEST,
		&bytes);
}


status_t
OverlayInode::SynchronousIO(void *cookie, IORequest *request)
{
	const size_t bufferSize = (size_t)MIN(request->Length(),
		(generic_size_t)(kMaxTransferPages * B_PAGE_SIZE));
	uint8 *buffer = (uint8 *)malloc(bufferSize);
	status_t result = buffer != NULL || bufferSize == 0 ? B_OK : B_NO_MEMORY;
	generic_size_t done = 0;

	RecursiveLocker locker(fLock);
	while (result == B_OK && done < request->Length()) {
		const off_t offset = request->Offset() + done;
		const size_t bytes = (size_t)MIN(request->Length() - done,
			(generic_size_t)bufferSize);
		size_t transferred = bytes;
		if (request->IsWrite()) {
			result = request->CopyData(offset, buffer, bytes);
			if (result == B_OK)
				result = Write(cookie, offset, buffer, &transferred);
		} else {
			result = Read(cookie, offset, buffer, &transferred);
			if (result == B_OK && transferred > 0)
				result = request->CopyData(buffer, offset, transferred);
		}
		if (result != B_OK)
			break;

		done += transferred;
		if (transferred < bytes)
			break;
	}
	locker.Unlock();
	free(buffer);

	if (result == B_OK)
		request->SetTransferredBytes(false, done);

	request->SetStatusAndNotify(result);
	return result;
}


status_t
OverlayInode::SetFlags(void *_cookie, int flags)
{
	// we can only handle O_APPEND, O_NONBLOCK is ignored.
	open_cookie *cookie = (open_cookie *)_cookie;
	cookie->open_mode = (cookie->open_mode & ~O_APPEND) | (flags & O_APPEND);
	return B_OK;
}


status_t
OverlayInode::CreateDir(const char *name, int perms)
{
	ino_t id;
	status_t status = _CreateCommon(name, S_IFDIR, perms, &id, NULL, false, 0);
	if (status == B_OK)
		put_vnode(Volume(), id);
	return status;
}


status_t
OverlayInode::RemoveDir(const char *name)
{
	return RemoveEntry(name, NULL, false, DIRECTORY_ENTRY);
}


status_t
OverlayInode::OpenDir(void **cookie, bool attribute)
{
	RecursiveLocker locker(fLock);
	status_t status = CheckAccess(R_OK);
	if (status != B_OK)
		return status;
	if (!attribute && !S_ISDIR(fStat.st_mode))
		return B_NOT_A_DIRECTORY;

	if (!attribute && !fHasDirents)
		_PopulateDirents();
	else if (attribute && !fHasAttributeDirents)
		_PopulateAttributeDirents();

	open_dir_cookie *dirCookie = (open_dir_cookie *)malloc(
		sizeof(open_dir_cookie));
	if (dirCookie == NULL)
		return B_NO_MEMORY;

	dirCookie->type = OPEN_DIR_COOKIE;
	dirCookie->index = 0;
	dirCookie->attribute = attribute;
	dirCookie->next = fDirCookies;
	fDirCookies = dirCookie;
		// so that RemoveEntry() can keep its place
	*cookie = dirCookie;
	return B_OK;
}


status_t
OverlayInode::CloseDir(void *cookie)
{
	return B_OK;
}


status_t
OverlayInode::FreeDirCookie(void *cookie)
{
	RecursiveLocker locker(fLock);
	open_dir_cookie **link = &fDirCookies;
	while (*link != NULL && *link != cookie)
		link = &(*link)->next;
	if (*link != NULL)
		*link = (*link)->next;
	locker.Unlock();

	free(cookie);
	return B_OK;
}


status_t
OverlayInode::ReadDir(void *cookie, struct dirent *buffer, size_t bufferSize,
	uint32 *num, bool attribute)
{
	RecursiveLocker locker(fLock);
	uint32 direntCount = attribute ? fAttributeDirentCount : fDirentCount;
	overlay_dirent **dirents = attribute ? fAttributeDirents : fDirents;

	open_dir_cookie *dirCookie = (open_dir_cookie *)cookie;
	if (dirCookie->index >= direntCount) {
		*num = 0;
		return B_OK;
	}

	overlay_dirent *dirent = dirents[dirCookie->index++];
	size_t nameLength = MIN(strlen(dirent->name),
		bufferSize - offsetof(struct dirent, d_name)) + 1;

	buffer->d_dev = SuperVolume()->id;
	buffer->d_pdev = 0;
	buffer->d_ino = dirent->inode_number;
	buffer->d_pino = 0;
	buffer->d_reclen = offsetof(struct dirent, d_name) + nameLength;
	strlcpy(buffer->d_name, dirent->name, nameLength);

	*num = 1;
	return B_OK;
}


status_t
OverlayInode::RewindDir(void *cookie)
{
	open_dir_cookie *dirCookie = (open_dir_cookie *)cookie;
	dirCookie->index = 0;
	return B_OK;
}


status_t
OverlayInode::CreateSymlink(const char *name, const char *path, int mode)
{
	OverlayInode *newNode = NULL;
	// TODO: find out why mode is ignored
	status_t result = _CreateCommon(name, S_IFLNK, 0777, NULL, &newNode,
		false, 0);
	if (result != B_OK)
		return result;

	size_t length = strlen(path);
	result = newNode->Write(NULL, 0, path, &length);
	put_vnode(Volume(), newNode->InodeNumber());
	return result;
}


status_t
OverlayInode::ReadSymlink(char *buffer, size_t *bufferSize)
{
	if (fIsVirtual) {
		if (!S_ISLNK(fStat.st_mode))
			return B_BAD_VALUE;

		status_t result = Read(NULL, 0, buffer, bufferSize);
		*bufferSize = fStat.st_size;
		return result;
	}

	if (fSuperVnode.ops->read_symlink == NULL)
		return B_UNSUPPORTED;

	return fSuperVnode.ops->read_symlink(SuperVolume(), &fSuperVnode, buffer,
		bufferSize);
}


/*!	A FIFO or a Unix socket is made on the overlay like any other new node.
	It was passed on to the volume below, which made it there or failed:
	that volume is read-only in a live session, and directories made on the
	overlay have no node there at all (B_UNSUPPORTED).
*/
status_t
OverlayInode::CreateSpecialNode(const char *name, mode_t mode,
	OverlayInode **_node, ino_t *nodeID)
{
	return _CreateCommon(name, mode & S_IFMT, mode, nodeID, _node, false, 0,
		true);
}


/*!	Adds \a entry, replacing one of the same name; that one has to be of
	\a replaceKind (for rename(), the kind of \a entry).
*/
status_t
OverlayInode::AddEntry(overlay_dirent *entry, bool attribute, int replaceKind)
{
	RecursiveLocker entryLocker(fVolume->entryLock);
	RecursiveLocker locker(fLock);
	if (!attribute && !fHasDirents)
		_PopulateDirents();
	else if (attribute && !fHasAttributeDirents)
		_PopulateAttributeDirents();

	// Reserve the slot before removing a destination that would be replaced.
	overlay_dirent **&entries = attribute ? fAttributeDirents : fDirents;
	uint32 &count = attribute ? fAttributeDirentCount : fDirentCount;
	overlay_dirent **newEntries = (overlay_dirent **)realloc(entries,
		sizeof(overlay_dirent *) * (count + 1));
	if (newEntries == NULL)
		return B_NO_MEMORY;
	entries = newEntries;

	status_t result = RemoveEntry(entry->name, NULL, attribute, replaceKind);
	if (result != B_OK && result != B_ENTRY_NOT_FOUND)
		return replaceKind == ANY_ENTRY ? B_FILE_EXISTS : result;

	entries[count++] = entry;

	if (!fIsModified)
		SetModified();

	return B_OK;
}


// RemoveEntry() kept the slot and the volume entry lock excludes other
// mutations while a rename is in progress.
void
OverlayInode::RestoreEntry(overlay_dirent *entry, bool attribute)
{
	RecursiveLocker locker(fLock);
	if (attribute)
		fAttributeDirents[fAttributeDirentCount++] = entry;
	else
		fDirents[fDirentCount++] = entry;
}


/*!	Removes the entry \a name. With \a _entry, it is only taken out of the
	directory and returned; otherwise it is removed for good, and it has to
	be of \a kind, as BFS checks it: unlink() of a directory fails with
	B_IS_A_DIRECTORY, rmdir() of anything else with B_NOT_A_DIRECTORY.
*/
status_t
OverlayInode::RemoveEntry(const char *name, overlay_dirent **_entry,
	bool attribute, int kind)
{
	RecursiveLocker entryLocker(fVolume->entryLock);
	if (!attribute && (strcmp(name, ".") == 0 || strcmp(name, "..") == 0))
		return B_NOT_ALLOWED;

	RecursiveLocker locker(fLock);
	status_t status = CheckAccess(attribute ? W_OK : W_OK | X_OK);
	if (status != B_OK)
		return status;
	if (!attribute && !fHasDirents)
		_PopulateDirents();
	else if (attribute && !fHasAttributeDirents)
		_PopulateAttributeDirents();

	uint32 direntCount = attribute ? fAttributeDirentCount : fDirentCount;
	overlay_dirent **dirents = attribute ? fAttributeDirents : fDirents;
	for (uint32 i = 0; i < direntCount; i++) {
		overlay_dirent *entry = dirents[i];
		if (strcmp(entry->name, name) == 0) {
			if (_entry == NULL && !attribute) {
				// check the kind, and for non-empty directories, when trying
				// to dispose the entry
				OverlayInode *node = NULL;
				status_t result = get_vnode(Volume(), entry->inode_number,
					(void **)&node);
				if (result != B_OK)
					return result;

				bool isDirectory = node->IsDirectory();
				if (kind == DIRECTORY_ENTRY && !isDirectory)
					result = B_NOT_A_DIRECTORY;
				else if (kind == NON_DIRECTORY_ENTRY && isDirectory)
					result = B_IS_A_DIRECTORY;
				else if (node->IsNonEmptyDirectory())
					result = B_DIRECTORY_NOT_EMPTY;

				if (result == B_OK)
					result = node->Unlink();
				put_vnode(Volume(), entry->inode_number);
				if (result != B_OK)
					return result;
			}

			for (uint32 j = i + 1; j < direntCount; j++)
				dirents[j - 1] = dirents[j];

			if (attribute)
				fAttributeDirentCount--;
			else
				fDirentCount--;

			// open directories go on with the entry that followed it (the
			// one they read next is at their index already, or has moved)
			for (open_dir_cookie *cookie = fDirCookies; cookie != NULL;
					cookie = cookie->next) {
				if (cookie->attribute == attribute && cookie->index > i)
					cookie->index--;
			}

			if (_entry != NULL)
				*_entry = entry;
			else if (attribute)
				entry->dispose_attribute(Volume(), fInodeNumber);
			else
				entry->dispose(Volume(), fInodeNumber);

			if (!fIsModified)
				SetModified();

			return B_OK;
		}
	}

	return B_ENTRY_NOT_FOUND;
}


status_t
OverlayInode::_PopulateStat()
{
	if (fHasStat)
		return B_OK;

	if (fIsAttribute) {
		if (fName == NULL || fSuperVnode.ops->open_attr == NULL
			|| fSuperVnode.ops->read_attr_stat == NULL)
			return B_UNSUPPORTED;

		void *cookie = NULL;
		status_t result = fSuperVnode.ops->open_attr(SuperVolume(),
			&fSuperVnode, fName, O_RDONLY, &cookie);
		if (result != B_OK)
			return result;

		result = fSuperVnode.ops->read_attr_stat(SuperVolume(), &fSuperVnode,
			cookie, &fStat);

		if (fSuperVnode.ops->close_attr != NULL)
			fSuperVnode.ops->close_attr(SuperVolume(), &fSuperVnode, cookie);

		if (fSuperVnode.ops->free_attr_cookie != NULL) {
			fSuperVnode.ops->free_attr_cookie(SuperVolume(), &fSuperVnode,
				cookie);
		}

		fHasStat = result == B_OK;
		return result;
	}

	if (fSuperVnode.ops->read_stat == NULL)
		return B_UNSUPPORTED;

	status_t result = fSuperVnode.ops->read_stat(SuperVolume(), &fSuperVnode,
		&fStat);
	fHasStat = result == B_OK;
	return result;
}


status_t
OverlayInode::_PopulateDirents()
{
	if (fHasDirents)
		return B_OK;

	fDirents = (overlay_dirent **)malloc(sizeof(overlay_dirent *) * 2);
	if (fDirents == NULL)
		return B_NO_MEMORY;

	const char *names[] = { ".", ".." };
	ino_t inodes[] = { fInodeNumber,
		fParentID };
	for (uint32 i = 0; i < 2; i++) {
		fDirents[i] = (overlay_dirent *)malloc(sizeof(overlay_dirent));
		if (fDirents[i] == NULL)
			return B_NO_MEMORY;

		fDirents[i]->inode_number = inodes[i];
		fDirents[i]->name = strdup(names[i]);
		if (fDirents[i]->name == NULL) {
			free(fDirents[i]);
			return B_NO_MEMORY;
		}

		fDirentCount++;
	}

	fHasDirents = true;
	if (fIsVirtual || fSuperVnode.ops->open_dir == NULL
		|| fSuperVnode.ops->read_dir == NULL)
		return B_OK;

	// we don't really care about errors from here on
	void *superCookie = NULL;
	status_t result = fSuperVnode.ops->open_dir(SuperVolume(),
		&fSuperVnode, &superCookie);
	if (result != B_OK)
		return B_OK;

	size_t bufferSize = offsetof(struct dirent, d_name) + B_FILE_NAME_LENGTH;
	struct dirent *buffer = (struct dirent *)malloc(bufferSize);
	if (buffer == NULL)
		goto close_dir;

	while (true) {
		uint32 num = 1;
		result = fSuperVnode.ops->read_dir(SuperVolume(),
			&fSuperVnode, superCookie, buffer, bufferSize, &num);
		if (result != B_OK || num == 0)
			break;

		overlay_dirent **newDirents = (overlay_dirent **)realloc(fDirents,
			sizeof(overlay_dirent *) * (fDirentCount + num));
		if (newDirents == NULL) {
			TRACE_ALWAYS("failed to allocate storage for dirents\n");
			break;
		}

		fDirents = newDirents;
		struct dirent *dirent = buffer;
		for (uint32 i = 0; i < num; i++) {
			if (strcmp(dirent->d_name, "..") == 0 && fParentID == -1) {
				fParentID = dirent->d_ino;
				fDirents[1]->inode_number = fParentID;
			} else if (strcmp(dirent->d_name, ".") != 0
				&& strcmp(dirent->d_name, "..") != 0) {
				overlay_dirent *entry = (overlay_dirent *)malloc(
					sizeof(overlay_dirent));
				if (entry == NULL) {
					TRACE_ALWAYS("failed to allocate storage for dirent\n");
					break;
				}

				entry->inode_number = dirent->d_ino;
				entry->name = strdup(dirent->d_name);
				if (entry->name == NULL) {
					TRACE_ALWAYS("failed to duplicate dirent entry name\n");
					free(entry);
					break;
				}

				fDirents[fDirentCount++] = entry;
			}

			dirent = (struct dirent *)((uint8 *)dirent + dirent->d_reclen);
		}
	}

	free(buffer);

close_dir:
	if (fSuperVnode.ops->close_dir != NULL)
		fSuperVnode.ops->close_dir(SuperVolume(), &fSuperVnode, superCookie);

	if (fSuperVnode.ops->free_dir_cookie != NULL) {
		fSuperVnode.ops->free_dir_cookie(SuperVolume(), &fSuperVnode,
			superCookie);
	}

	return B_OK;
}


status_t
OverlayInode::_PopulateAttributeDirents()
{
	if (fHasAttributeDirents)
		return B_OK;

	fHasAttributeDirents = true;
	if (fIsVirtual || fSuperVnode.ops->open_attr_dir == NULL
		|| fSuperVnode.ops->read_attr_dir == NULL)
		return B_OK;

	// we don't really care about errors from here on
	void *superCookie = NULL;
	status_t result = fSuperVnode.ops->open_attr_dir(SuperVolume(),
		&fSuperVnode, &superCookie);
	if (result != B_OK)
		return B_OK;

	size_t bufferSize = offsetof(struct dirent, d_name) + B_FILE_NAME_LENGTH;
	struct dirent *buffer = (struct dirent *)malloc(bufferSize);
	if (buffer == NULL)
		goto close_attr_dir;

	while (true) {
		uint32 num = 1;
		result = fSuperVnode.ops->read_attr_dir(SuperVolume(),
			&fSuperVnode, superCookie, buffer, bufferSize, &num);
		if (result != B_OK || num == 0)
			break;

		overlay_dirent **newDirents = (overlay_dirent **)realloc(
			fAttributeDirents, sizeof(overlay_dirent *)
				* (fAttributeDirentCount + num));
		if (newDirents == NULL) {
			TRACE_ALWAYS("failed to allocate storage for attribute dirents\n");
			break;
		}

		fAttributeDirents = newDirents;
		struct dirent *dirent = buffer;
		for (uint32 i = 0; i < num; i++) {
			overlay_dirent *entry = (overlay_dirent *)malloc(
				sizeof(overlay_dirent));
			if (entry == NULL) {
				TRACE_ALWAYS("failed to allocate storage for attr dirent\n");
				break;
			}

			entry->node = NULL;
			entry->inode_number = fInodeNumber;
			entry->name = strdup(dirent->d_name);
			if (entry->name == NULL) {
				TRACE_ALWAYS("failed to duplicate dirent entry name\n");
				free(entry);
				break;
			}

			fAttributeDirents[fAttributeDirentCount++] = entry;
			dirent = (struct dirent *)((uint8 *)dirent + dirent->d_reclen);
		}
	}

	free(buffer);

close_attr_dir:
	if (fSuperVnode.ops->close_attr_dir != NULL) {
		fSuperVnode.ops->close_attr_dir(SuperVolume(), &fSuperVnode,
			superCookie);
	}

	if (fSuperVnode.ops->free_attr_dir_cookie != NULL) {
		fSuperVnode.ops->free_attr_dir_cookie(SuperVolume(), &fSuperVnode,
			superCookie);
	}

	return B_OK;
}


status_t
OverlayInode::_CreateCommon(const char *name, int type, int perms,
	ino_t *newInodeNumber, OverlayInode **_node, bool attribute,
	type_code attributeType, bool exclusive)
{
	RecursiveLocker entryLocker(fVolume->entryLock);
	RecursiveLocker locker(fLock);
	status_t result = CheckAccess(attribute ? W_OK : W_OK | X_OK);
	if (result != B_OK)
		return result;

	if (!attribute && !S_ISDIR(fStat.st_mode))
		return B_NOT_A_DIRECTORY;

	locker.Unlock();

	if (!attribute && (type == S_IFDIR || type == S_IFLNK || exclusive)) {
		ino_t lookupInodeNumber;
		result = Lookup(name, &lookupInodeNumber);

		if (result == B_OK) {
			put_vnode(Volume(), lookupInodeNumber);
			return B_FILE_EXISTS;
		}
		if (result != B_ENTRY_NOT_FOUND)
			return result;
	}

	overlay_dirent *entry = (overlay_dirent *)malloc(sizeof(overlay_dirent));
	if (entry == NULL)
		return B_NO_MEMORY;

	entry->node = NULL;
	entry->name = strdup(name);
	if (entry->name == NULL) {
		free(entry);
		return B_NO_MEMORY;
	}

	if (attribute)
		entry->inode_number = fInodeNumber;
	else
		entry->inode_number = fVolume->BuildInodeNumber();

	OverlayInode *node = new(std::nothrow) OverlayInode(fVolume, NULL,
		entry->inode_number, this, entry->name, (perms & S_IUMSK) | type
			| (attribute ? S_ATTR : 0), attribute, attributeType);
	if (node == NULL) {
		free(entry->name);
		free(entry);
		return B_NO_MEMORY;
	}

	// Nobody shall find the node before it is complete.
	locker.Lock();
	result = AddEntry(entry, attribute);
	if (result != B_OK) {
		free(entry->name);
		free(entry);
		delete node;
		return result;
	}

	if (!attribute) {
		result = publish_overlay_vnode(fVolume->Volume(), entry->inode_number,
			node, type);
		if (result != B_OK) {
			RemoveEntry(entry->name, NULL);
			delete node;
			return result;
		}

		result = node->CreateCache();
		if (result != B_OK) {
			ino_t id = entry->inode_number;
			RemoveEntry(entry->name, NULL);
			put_vnode(Volume(), id);
			return result;
		}
	} else {
		node->AcquireAttributeRef();
			// for the caller
		entry->node = node;
	}

	node->SetModified();
	locker.Unlock();

	if (newInodeNumber != NULL)
		*newInodeNumber = entry->inode_number;
	if (_node != NULL)
		*_node = node;

	if (attribute) {
		notify_attribute_changed(SuperVolume()->id, -1, fInodeNumber,
			entry->name, B_ATTR_CREATED);
	} else {
		notify_entry_created(SuperVolume()->id, fInodeNumber, entry->name,
			entry->inode_number);
	}

	return B_OK;
}


//	#pragma mark - vnode ops


#define OVERLAY_CALL(op, params...) \
	TRACE("relaying op: " #op "\n"); \
	OverlayInode *node = (OverlayInode *)vnode->private_node; \
	if (node->IsVirtual()) \
		return B_UNSUPPORTED; \
	fs_vnode *superVnode = node->SuperVnode(); \
	if (superVnode->ops->op != NULL) \
		return superVnode->ops->op(volume->super_volume, superVnode, params); \
	return B_UNSUPPORTED;


/*!	Retrieves the cookie of the file system below, which must never get ours:
	BFS notes in it that checkfs is at work, and did so in ours, over the
	pointer to its own (airos-works/haiku#364).
	An iterator has none, as it only reads our own entries.
*/
static bool
get_super_cookie(void *cookie, void *&_superCookie)
{
	if (*(cookie_type *)cookie != OPEN_COOKIE)
		return false;

	_superCookie = ((open_cookie *)cookie)->super_cookie;
	return true;
}


static status_t
overlay_put_vnode(fs_volume *volume, fs_vnode *vnode, bool reenter)
{
	TRACE("put_vnode\n");
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	if (node->IsVirtual() || node->IsModified()) {
		panic("loosing virtual/modified node\n");
		delete node;
		return B_OK;
	}

	status_t result = B_OK;
	fs_vnode *superVnode = node->SuperVnode();
	if (superVnode->ops->put_vnode != NULL) {
		result = superVnode->ops->put_vnode(volume->super_volume, superVnode,
			reenter);
	}

	delete node;
	return result;
}


static status_t
overlay_remove_vnode(fs_volume *volume, fs_vnode *vnode, bool reenter)
{
	TRACE("remove_vnode\n");
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	if (node->IsVirtual()) {
		delete node;
		return B_OK;
	}

	status_t result = B_OK;
	fs_vnode *superVnode = node->SuperVnode();
	if (superVnode->ops->put_vnode != NULL) {
		result = superVnode->ops->put_vnode(volume->super_volume, superVnode,
			reenter);
	}

	delete node;
	return result;
}


static status_t
overlay_get_super_vnode(fs_volume *volume, fs_vnode *vnode,
	fs_volume *superVolume, fs_vnode *_superVnode)
{
	if (volume == superVolume) {
		*_superVnode = *vnode;
		return B_OK;
	}

	OverlayInode *node = (OverlayInode *)vnode->private_node;
	if (node->IsVirtual()) {
		*_superVnode = *vnode;
		return B_OK;
	}

	fs_vnode *superVnode = node->SuperVnode();
	if (superVnode->ops->get_super_vnode != NULL) {
		return superVnode->ops->get_super_vnode(volume->super_volume,
			superVnode, superVolume, _superVnode);
	}

	*_superVnode = *superVnode;
	return B_OK;
}


static status_t
overlay_lookup(fs_volume *volume, fs_vnode *vnode, const char *name, ino_t *id)
{
	TRACE("lookup: \"%s\"\n", name);
	OverlayInode *directory = (OverlayInode *)vnode->private_node;
	OverlayInode *node;
	status_t status = directory->Lookup(name, id, &node);
	// attribute_overlay asks for ".." on regular files. We get our entries
	// from read_dir(), bypassing the lower volume's lookup() which would
	// normally record that parent (in particular on ISO 9660).
	if (status == B_OK && strcmp(name, ".") != 0 && strcmp(name, "..") != 0
		&& !node->IsDirectory()) {
		node->SetParentDir(directory);
	}
	return status;
}


static status_t
overlay_get_vnode_name(fs_volume *volume, fs_vnode *vnode, char *buffer,
	size_t bufferSize)
{
	return ((OverlayInode *)vnode->private_node)->GetName(buffer, bufferSize);
}


static bool
overlay_can_page(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("relaying op: can_page\n");
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	if (node->IsVirtual())
		return false;

	fs_vnode *superVnode = node->SuperVnode();
	if (superVnode->ops->can_page != NULL) {
		return superVnode->ops->can_page(volume->super_volume, superVnode,
			cookie);
	}

	return false;
}


/*!	Without a cookie, it is the cache of the file system below that reads (see
	OverlayCache), and wants the original.
*/
static status_t
overlay_read_pages(fs_volume *volume, fs_vnode *vnode, void *cookie, off_t pos,
	const iovec *vecs, size_t count, size_t *numBytes)
{
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	if (cookie == NULL && !node->IsVirtual()) {
		fs_vnode *superVnode = node->SuperVnode();
		if (superVnode->ops->read_pages == NULL)
			return B_UNSUPPORTED;
		return superVnode->ops->read_pages(volume->super_volume, superVnode,
			NULL, pos, vecs, count, numBytes);
	}

	size_t bytesLeft = *numBytes;
	status_t result = B_OK;
	for (size_t i = 0; i < count && bytesLeft > 0; i++) {
		size_t length = MIN(vecs[i].iov_len, bytesLeft);
		size_t transferred = length;
		result = node->Read(cookie, pos, vecs[i].iov_base, &transferred);
		if (result != B_OK)
			break;

		bytesLeft -= transferred;
		pos += transferred;
		if (transferred < length)
			break;
	}

	*numBytes -= bytesLeft;
	return result;
}


static status_t
overlay_write_pages(fs_volume *volume, fs_vnode *vnode, void *cookie, off_t pos,
	const iovec *vecs, size_t count, size_t *numBytes)
{
	// Nothing is ever written to the volume below.
	if (cookie == NULL)
		return B_READ_ONLY_DEVICE;

	OverlayInode *node = (OverlayInode *)vnode->private_node;
	size_t bytesLeft = *numBytes;
	status_t result = B_OK;
	for (size_t i = 0; i < count && bytesLeft > 0; i++) {
		size_t length = MIN(vecs[i].iov_len, bytesLeft);
		size_t transferred = length;
		result = node->Write(cookie, pos, vecs[i].iov_base, &transferred);
		if (result != B_OK)
			break;

		bytesLeft -= transferred;
		pos += transferred;
		if (transferred < length)
			break;
	}

	*numBytes -= bytesLeft;
	return result;
}


static status_t
overlay_io(fs_volume *volume, fs_vnode *vnode, void *cookie,
	io_request *request)
{
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	const bool isWrite = io_request_is_write(request);
	if (cookie == NULL && isWrite) {
		// (see overlay_write_pages())
		request->SetStatusAndNotify(B_READ_ONLY_DEVICE);
		return B_READ_ONLY_DEVICE;
	}
	if (node->IsVirtual() || isWrite
		|| (cookie != NULL && (node->IsModified() || node->HasChangedPages()))) {
		return node->SynchronousIO(cookie, (IORequest *)request);
	}

	TRACE("relaying op: io\n");
	fs_vnode *superVnode = node->SuperVnode();
	if (superVnode->ops->io != NULL) {
		return superVnode->ops->io(volume->super_volume, superVnode,
			cookie != NULL ? ((open_cookie *)cookie)->super_cookie : NULL,
			request);
	}

	return B_UNSUPPORTED;
}


static status_t
overlay_cancel_io(fs_volume *volume, fs_vnode *vnode, void *cookie,
	io_request *request)
{
	OVERLAY_CALL(cancel_io, cookie, request)
}


static status_t
overlay_get_file_map(fs_volume *volume, fs_vnode *vnode, off_t offset,
	size_t size, struct file_io_vec *vecs, size_t *count)
{
	OVERLAY_CALL(get_file_map, offset, size, vecs, count)
}


static status_t
overlay_ioctl(fs_volume *volume, fs_vnode *vnode, void *cookie, uint32 op,
	void *buffer, size_t length)
{
	void *superCookie;
	if (!get_super_cookie(cookie, superCookie))
		return B_UNSUPPORTED;

	OVERLAY_CALL(ioctl, superCookie, op, buffer, length)
}


static status_t
overlay_set_flags(fs_volume *volume, fs_vnode *vnode, void *cookie,
	int flags)
{
	return ((OverlayInode *)vnode->private_node)->SetFlags(cookie, flags);
}


static status_t
overlay_select(fs_volume *volume, fs_vnode *vnode, void *cookie, uint8 event,
	selectsync *sync)
{
	void *superCookie;
	if (!get_super_cookie(cookie, superCookie))
		return B_UNSUPPORTED;

	OVERLAY_CALL(select, superCookie, event, sync)
}


static status_t
overlay_deselect(fs_volume *volume, fs_vnode *vnode, void *cookie, uint8 event,
	selectsync *sync)
{
	void *superCookie;
	if (!get_super_cookie(cookie, superCookie))
		return B_UNSUPPORTED;

	OVERLAY_CALL(deselect, superCookie, event, sync)
}


static status_t
overlay_fsync(fs_volume *volume, fs_vnode *vnode, bool dataOnly)
{
	return B_OK;
}


static status_t
overlay_read_symlink(fs_volume *volume, fs_vnode *vnode, char *buffer,
	size_t *bufferSize)
{
	TRACE("read_symlink\n");
	return ((OverlayInode *)vnode->private_node)->ReadSymlink(buffer,
		bufferSize);
}


static status_t
overlay_create_symlink(fs_volume *volume, fs_vnode *vnode, const char *name,
	const char *path, int mode)
{
	TRACE("create_symlink: \"%s\" -> \"%s\"\n", name, path);
	return ((OverlayInode *)vnode->private_node)->CreateSymlink(name, path,
		mode);
}


static status_t
overlay_link(fs_volume *volume, fs_vnode *vnode, const char *name,
	fs_vnode *target)
{
	return B_UNSUPPORTED;
}


static status_t
overlay_unlink(fs_volume *volume, fs_vnode *vnode, const char *name)
{
	TRACE("unlink: \"%s\"\n", name);
	return ((OverlayInode *)vnode->private_node)->RemoveEntry(name, NULL,
		false, NON_DIRECTORY_ENTRY);
}


static status_t
overlay_rename(fs_volume *volume, fs_vnode *vnode,
	const char *fromName, fs_vnode *toVnode, const char *toName)
{
	TRACE("rename: \"%s\" -> \"%s\"\n", fromName, toName);
	OverlayInode *fromNode = (OverlayInode *)vnode->private_node;
	OverlayInode *toNode = (OverlayInode *)toVnode->private_node;
	RecursiveLocker entryLocker(((OverlayVolume *)volume->private_volume)->entryLock);
	ino_t id;
	OverlayInode *node;
	status_t result = toNode->CheckAccess(W_OK | X_OK);
	if (result != B_OK)
		return result;
	result = fromNode->Lookup(fromName, &id, &node);
	if (result != B_OK)
		return result;

	bool isDirectory = node->IsDirectory();
	if (isDirectory && fromNode != toNode)
		result = node->CheckMoveTo(toNode);
	put_vnode(volume, id);
	if (result != B_OK)
		return result;

	overlay_dirent *entry = NULL;
	result = fromNode->RemoveEntry(fromName, &entry);
	if (result != B_OK)
		return result;
	int kind = isDirectory ? DIRECTORY_ENTRY : NON_DIRECTORY_ENTRY;

	char *oldName = entry->name;
	entry->name = strdup(toName);
	result = entry->name != NULL ? toNode->AddEntry(entry, false, kind) : B_NO_MEMORY;
	if (result != B_OK) {
		free(entry->name);
		entry->name = oldName;
		fromNode->RestoreEntry(entry);
		return result;
	}

	node = NULL;
	result = get_vnode(volume, entry->inode_number, (void **)&node);
	if (result == B_OK && node != NULL) {
		node->SetName(entry->name);
		node->SetParentDir(toNode);
		put_vnode(volume, entry->inode_number);
	}

	free(oldName);
	notify_entry_moved(volume->id, fromNode->InodeNumber(), fromName,
		toNode->InodeNumber(), toName, entry->inode_number);
	return B_OK;
}


static status_t
overlay_access(fs_volume *volume, fs_vnode *vnode, int mode)
{
	return ((OverlayInode *)vnode->private_node)->CheckAccess(mode);
}


static status_t
overlay_read_stat(fs_volume *volume, fs_vnode *vnode, struct stat *stat)
{
	TRACE("read_stat\n");
	return ((OverlayInode *)vnode->private_node)->ReadStat(stat);
}


static status_t
overlay_write_stat(fs_volume *volume, fs_vnode *vnode, const struct stat *stat,
	uint32 statMask)
{
	TRACE("write_stat\n");
	return ((OverlayInode *)vnode->private_node)->WriteStat(stat, statMask);
}


static status_t
overlay_create(fs_volume *volume, fs_vnode *vnode, const char *name,
	int openMode, int perms, void **cookie, ino_t *newVnodeID)
{
	TRACE("create: \"%s\"\n", name);
	return ((OverlayInode *)vnode->private_node)->Create(name, openMode,
		perms, cookie, newVnodeID);
}


static status_t
overlay_open(fs_volume *volume, fs_vnode *vnode, int openMode, void **cookie)
{
	TRACE("open\n");
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	status_t status = node->CheckAccess(open_mode_to_access(openMode));
	if (status != B_OK)
		return status;
	return node->Open(openMode, cookie);
}


static status_t
overlay_close(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("close\n");
	return ((OverlayInode *)vnode->private_node)->Close(cookie);
}


static status_t
overlay_free_cookie(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("free_cookie\n");
	return ((OverlayInode *)vnode->private_node)->FreeCookie(cookie);
}


static status_t
overlay_read(fs_volume *volume, fs_vnode *vnode, void *cookie, off_t pos,
	void *buffer, size_t *length)
{
	TRACE("read\n");
	return ((OverlayInode *)vnode->private_node)->Read(cookie, pos, buffer,
		length);
}


static status_t
overlay_write(fs_volume *volume, fs_vnode *vnode, void *cookie, off_t pos,
	const void *buffer, size_t *length)
{
	TRACE("write\n");
	return ((OverlayInode *)vnode->private_node)->Write(cookie, pos, buffer,
		length);
}


static status_t
overlay_create_dir(fs_volume *volume, fs_vnode *vnode, const char *name,
	int perms)
{
	TRACE("create_dir: \"%s\"\n", name);
	return ((OverlayInode *)vnode->private_node)->CreateDir(name, perms);
}


static status_t
overlay_remove_dir(fs_volume *volume, fs_vnode *vnode, const char *name)
{
	TRACE("remove_dir: \"%s\"\n", name);
	return ((OverlayInode *)vnode->private_node)->RemoveDir(name);
}


static status_t
overlay_open_dir(fs_volume *volume, fs_vnode *vnode, void **cookie)
{
	TRACE("open_dir\n");
	return ((OverlayInode *)vnode->private_node)->OpenDir(cookie);
}


static status_t
overlay_close_dir(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("close_dir\n");
	return ((OverlayInode *)vnode->private_node)->CloseDir(cookie);
}


static status_t
overlay_free_dir_cookie(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("free_dir_cookie\n");
	return ((OverlayInode *)vnode->private_node)->FreeDirCookie(cookie);
}


static status_t
overlay_read_dir(fs_volume *volume, fs_vnode *vnode, void *cookie,
	struct dirent *buffer, size_t bufferSize, uint32 *num)
{
	TRACE("read_dir\n");
	return ((OverlayInode *)vnode->private_node)->ReadDir(cookie, buffer,
		bufferSize, num);
}


static status_t
overlay_rewind_dir(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("rewind_dir\n");
	return ((OverlayInode *)vnode->private_node)->RewindDir(cookie);
}


static status_t
overlay_open_attr_dir(fs_volume *volume, fs_vnode *vnode, void **cookie)
{
	TRACE("open_attr_dir\n");
	return ((OverlayInode *)vnode->private_node)->OpenDir(cookie, true);
}


static status_t
overlay_close_attr_dir(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("close_attr_dir\n");
	return ((OverlayInode *)vnode->private_node)->CloseDir(cookie);
}


static status_t
overlay_free_attr_dir_cookie(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("free_attr_dir_cookie\n");
	return ((OverlayInode *)vnode->private_node)->FreeDirCookie(cookie);
}


static status_t
overlay_read_attr_dir(fs_volume *volume, fs_vnode *vnode, void *cookie,
	struct dirent *buffer, size_t bufferSize, uint32 *num)
{
	TRACE("read_attr_dir\n");
	return ((OverlayInode *)vnode->private_node)->ReadDir(cookie, buffer,
		bufferSize, num, true);
}


static status_t
overlay_rewind_attr_dir(fs_volume *volume, fs_vnode *vnode, void *cookie)
{
	TRACE("rewind_attr_dir\n");
	return ((OverlayInode *)vnode->private_node)->RewindDir(cookie);
}


static status_t
overlay_create_attr(fs_volume *volume, fs_vnode *vnode, const char *name,
	uint32 type, int openMode, void **cookie)
{
	TRACE("create_attr\n");
	return ((OverlayInode *)vnode->private_node)->Create(name, openMode, 0,
		cookie, NULL, true, type);
}


static status_t
overlay_open_attr(fs_volume *volume, fs_vnode *vnode, const char *name,
	int openMode, void **cookie)
{
	TRACE("open_attr\n");
	OverlayInode *node = NULL;
	OverlayInode *parentNode = (OverlayInode *)vnode->private_node;
	status_t result = parentNode->CheckAccess(open_mode_to_access(openMode));
	if (result != B_OK)
		return result;
	result = parentNode->LookupAttribute(name, &node);
	if (result != B_OK)
		return result;
	if (node == NULL)
		return B_ERROR;

	result = node->Open(openMode, cookie);
	node->ReleaseAttributeRef();
	if (result == B_OK && (open_mode_to_access(openMode) & W_OK) != 0) {
		// The attribute belongs to the file's node, and what is written to it
		// would go with that one as soon as nobody uses it any more.
		parentNode->Pin();
	}
	return result;
}


static status_t
overlay_close_attr(fs_volume *volume, fs_vnode *vnode, void *_cookie)
{
	TRACE("close_attr\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->Close(cookie);
}


static status_t
overlay_free_attr_cookie(fs_volume *volume, fs_vnode *vnode, void *_cookie)
{
	TRACE("free_attr_cookie\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->FreeCookie(cookie);
}


static status_t
overlay_read_attr(fs_volume *volume, fs_vnode *vnode, void *_cookie, off_t pos,
	void *buffer, size_t *length)
{
	TRACE("read_attr\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->Read(cookie, pos, buffer, length);
}


static status_t
overlay_write_attr(fs_volume *volume, fs_vnode *vnode, void *_cookie, off_t pos,
	const void *buffer, size_t *length)
{
	TRACE("write_attr\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->Write(cookie, pos, buffer, length);
}


static status_t
overlay_read_attr_stat(fs_volume *volume, fs_vnode *vnode, void *_cookie,
	struct stat *stat)
{
	TRACE("read_attr_stat\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->ReadStat(stat);
}


static status_t
overlay_write_attr_stat(fs_volume *volume, fs_vnode *vnode, void *_cookie,
	const struct stat *stat, int statMask)
{
	TRACE("write_attr_stat\n");
	open_cookie *cookie = (open_cookie *)_cookie;
	return cookie->node->WriteStat(stat, statMask);
}


static status_t
overlay_rename_attr(fs_volume *volume, fs_vnode *vnode,
	const char *fromName, fs_vnode *toVnode, const char *toName)
{
	TRACE("rename attr: \"%s\" -> \"%s\"\n", fromName, toName);
	OverlayInode *fromNode = (OverlayInode *)vnode->private_node;
	OverlayInode *toNode = (OverlayInode *)toVnode->private_node;
	RecursiveLocker entryLocker(
		((OverlayVolume *)volume->private_volume)->entryLock);

	status_t result = fromNode->CheckAccess(W_OK);
	if (result == B_OK)
		result = toNode->CheckAccess(W_OK);
	if (result != B_OK)
		return result;

	// Everything that can fail easily comes before the entry is moved.
	OverlayInode *node = NULL;
	result = fromNode->LookupAttribute(fromName, &node);
	if (result != B_OK)
		return result;
	if (fromNode == toNode && strcmp(fromName, toName) == 0) {
		node->ReleaseAttributeRef();
		return B_OK;
	}

	result = node->DetachAttribute();
	node->ReleaseAttributeRef();
		// (the entry keeps it: we have the lock for changes of entries)
	if (result != B_OK)
		return result;

	char *newName = strdup(toName);
	if (newName == NULL)
		return B_NO_MEMORY;

	overlay_dirent *entry = NULL;
	result = fromNode->RemoveEntry(fromName, &entry, true);
	if (result != B_OK) {
		free(newName);
		return result;
	}

	char *oldName = entry->name;
	entry->name = newName;
	result = toNode->AddEntry(entry, true);
	if (result != B_OK) {
		entry->name = oldName;
		fromNode->RestoreEntry(entry, true);
		free(newName);
		return result;
	}

	entry->inode_number = toNode->InodeNumber();
	node->SetName(entry->name);
	node->SetInodeNumber(toNode->InodeNumber());

	notify_attribute_changed(volume->id, -1, fromNode->InodeNumber(), fromName,
		B_ATTR_REMOVED);
	notify_attribute_changed(volume->id, -1, toNode->InodeNumber(), toName,
		B_ATTR_CREATED);

	free(oldName);
	return B_OK;
}


static status_t
overlay_remove_attr(fs_volume *volume, fs_vnode *vnode, const char *name)
{
	TRACE("remove_attr\n");
	OverlayInode *node = (OverlayInode *)vnode->private_node;
	status_t result = node->RemoveEntry(name, NULL, true);
	if (result != B_OK)
		return result;

	notify_attribute_changed(volume->id, -1, node->InodeNumber(), name,
		B_ATTR_REMOVED);
	return result;
}


static status_t
overlay_create_special_node(fs_volume *volume, fs_vnode *vnode,
	const char *name, fs_vnode *subVnode, mode_t mode, uint32 flags,
	fs_vnode *_superVnode, ino_t *nodeID)
{
	TRACE("create_special_node: \"%s\" mode %#x\n", name, (int)mode);
	if (name == NULL || subVnode != NULL)
		return B_UNSUPPORTED;

	OverlayInode *node = NULL;
	status_t result = ((OverlayInode *)vnode->private_node)->CreateSpecialNode(
		name, mode, &node, nodeID);
	if (result != B_OK)
		return result;

	// the directory's ops are ours
	_superVnode->private_node = node;
	_superVnode->ops = vnode->ops;
	return B_OK;
}


static fs_vnode_ops sOverlayVnodeOps = {
	&overlay_lookup,
	&overlay_get_vnode_name,

	&overlay_put_vnode,
	&overlay_remove_vnode,

	&overlay_can_page,
	&overlay_read_pages,
	&overlay_write_pages,

	&overlay_io,
	&overlay_cancel_io,

	&overlay_get_file_map,

	/* common */
	&overlay_ioctl,
	&overlay_set_flags,
	&overlay_select,
	&overlay_deselect,
	&overlay_fsync,

	&overlay_read_symlink,
	&overlay_create_symlink,
	&overlay_link,
	&overlay_unlink,
	&overlay_rename,

	&overlay_access,
	&overlay_read_stat,
	&overlay_write_stat,
	NULL,	// fs_preallocate

	/* file */
	&overlay_create,
	&overlay_open,
	&overlay_close,
	&overlay_free_cookie,
	&overlay_read,
	&overlay_write,

	/* directory */
	&overlay_create_dir,
	&overlay_remove_dir,
	&overlay_open_dir,
	&overlay_close_dir,
	&overlay_free_dir_cookie,
	&overlay_read_dir,
	&overlay_rewind_dir,

	/* attribute directory operations */
	&overlay_open_attr_dir,
	&overlay_close_attr_dir,
	&overlay_free_attr_dir_cookie,
	&overlay_read_attr_dir,
	&overlay_rewind_attr_dir,

	/* attribute operations */
	&overlay_create_attr,
	&overlay_open_attr,
	&overlay_close_attr,
	&overlay_free_attr_cookie,
	&overlay_read_attr,
	&overlay_write_attr,

	&overlay_read_attr_stat,
	&overlay_write_attr_stat,
	&overlay_rename_attr,
	&overlay_remove_attr,

	/* support for node and FS layers */
	&overlay_create_special_node,
	&overlay_get_super_vnode
};


//	#pragma mark - volume ops


#define OVERLAY_VOLUME_CALL(op, params...) \
	TRACE_VOLUME("relaying volume op: " #op "\n"); \
	if (volume->super_volume->ops->op != NULL) \
		return volume->super_volume->ops->op(volume->super_volume, params);


static status_t
overlay_unmount(fs_volume *volume)
{
	TRACE_VOLUME("relaying volume op: unmount\n");
	if (volume->super_volume != NULL
		&& volume->super_volume->ops != NULL
		&& volume->super_volume->ops->unmount != NULL)
		volume->super_volume->ops->unmount(volume->super_volume);

	delete (OverlayVolume *)volume->private_volume;
	return B_OK;
}


static status_t
overlay_read_fs_info(fs_volume *volume, struct fs_info *info)
{
	TRACE_VOLUME("relaying volume op: read_fs_info\n");
	status_t result = B_UNSUPPORTED;
	if (volume->super_volume->ops->read_fs_info != NULL) {
		result = volume->super_volume->ops->read_fs_info(volume->super_volume,
			info);
		if (result != B_OK)
			return result;

		info->flags &= ~B_FS_IS_READONLY;

		// TODO: maybe calculate based on available ram
		off_t available = 1024 * 1024 * 100 / info->block_size;
		info->total_blocks += available;
		info->free_blocks += available;
		return B_OK;
	}

	return B_UNSUPPORTED;
}


static status_t
overlay_write_fs_info(fs_volume *volume, const struct fs_info *info,
	uint32 mask)
{
	OVERLAY_VOLUME_CALL(write_fs_info, info, mask)
	return B_UNSUPPORTED;
}


static status_t
overlay_sync(fs_volume *volume)
{
	TRACE_VOLUME("relaying volume op: sync\n");
	if (volume->super_volume->ops->sync != NULL)
		return volume->super_volume->ops->sync(volume->super_volume);

	// Nothing to write (a read-only file system has no such hook). An error
	// would keep the volume from being unmounted.
	return B_OK;
}


static status_t
overlay_get_vnode(fs_volume *volume, ino_t id, fs_vnode *vnode, int *_type,
	uint32 *_flags, bool reenter)
{
	TRACE_VOLUME("relaying volume op: get_vnode\n");
	if (volume->super_volume->ops->get_vnode != NULL) {
		status_t status = volume->super_volume->ops->get_vnode(
			volume->super_volume, id, vnode, _type, _flags, reenter);
		if (status != B_OK)
			return status;

		OverlayInode *node = new(std::nothrow) OverlayInode(
			(OverlayVolume *)volume->private_volume, vnode, id);
		if (node == NULL) {
			vnode->ops->put_vnode(volume->super_volume, vnode, reenter);
			return B_NO_MEMORY;
		}

		status = node->InitCheck();
		if (status != B_OK) {
			vnode->ops->put_vnode(volume->super_volume, vnode, reenter);
			delete node;
			return status;
		}

		if (S_ISREG(*_type)) {
			status = node->CreateCache();
			if (status != B_OK) {
				vnode->ops->put_vnode(volume->super_volume, vnode, reenter);
				delete node;
				return status;
			}
		}

		vnode->private_node = node;
		vnode->ops = &sOverlayVnodeOps;
		return B_OK;
	}

	return B_UNSUPPORTED;
}


static status_t
overlay_open_index_dir(fs_volume *volume, void **cookie)
{
	OVERLAY_VOLUME_CALL(open_index_dir, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_close_index_dir(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(close_index_dir, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_free_index_dir_cookie(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(free_index_dir_cookie, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_read_index_dir(fs_volume *volume, void *cookie, struct dirent *buffer,
	size_t bufferSize, uint32 *_num)
{
	OVERLAY_VOLUME_CALL(read_index_dir, cookie, buffer, bufferSize, _num)
	return B_UNSUPPORTED;
}


static status_t
overlay_rewind_index_dir(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(rewind_index_dir, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_create_index(fs_volume *volume, const char *name, uint32 type,
	uint32 flags)
{
	OVERLAY_VOLUME_CALL(create_index, name, type, flags)
	return B_UNSUPPORTED;
}


static status_t
overlay_remove_index(fs_volume *volume, const char *name)
{
	OVERLAY_VOLUME_CALL(remove_index, name)
	return B_UNSUPPORTED;
}


static status_t
overlay_read_index_stat(fs_volume *volume, const char *name, struct stat *stat)
{
	OVERLAY_VOLUME_CALL(read_index_stat, name, stat)
	return B_UNSUPPORTED;
}


static status_t
overlay_open_query(fs_volume *volume, const char *query, uint32 flags,
	port_id port, uint32 token, void **_cookie)
{
	OVERLAY_VOLUME_CALL(open_query, query, flags, port, token, _cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_close_query(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(close_query, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_free_query_cookie(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(free_query_cookie, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_read_query(fs_volume *volume, void *cookie, struct dirent *buffer,
	size_t bufferSize, uint32 *_num)
{
	OVERLAY_VOLUME_CALL(read_query, cookie, buffer, bufferSize, _num)
	return B_UNSUPPORTED;
}


static status_t
overlay_rewind_query(fs_volume *volume, void *cookie)
{
	OVERLAY_VOLUME_CALL(rewind_query, cookie)
	return B_UNSUPPORTED;
}


static status_t
overlay_all_layers_mounted(fs_volume *volume)
{
	return B_OK;
}


static status_t
overlay_create_sub_vnode(fs_volume *volume, ino_t id, fs_vnode *vnode)
{
	OverlayInode *node = new(std::nothrow) OverlayInode(
		(OverlayVolume *)volume->private_volume, vnode, id);
	if (node == NULL)
		return B_NO_MEMORY;

	status_t status = node->InitCheck();
	if (status != B_OK) {
		delete node;
		return status;
	}

	vnode->private_node = node;
	vnode->ops = &sOverlayVnodeOps;
	return B_OK;
}


static status_t
overlay_delete_sub_vnode(fs_volume *volume, fs_vnode *vnode)
{
	delete (OverlayInode *)vnode->private_node;
	return B_OK;
}


static fs_volume_ops sOverlayVolumeOps = {
	&overlay_unmount,

	&overlay_read_fs_info,
	&overlay_write_fs_info,
	&overlay_sync,

	&overlay_get_vnode,
	&overlay_open_index_dir,
	&overlay_close_index_dir,
	&overlay_free_index_dir_cookie,
	&overlay_read_index_dir,
	&overlay_rewind_index_dir,

	&overlay_create_index,
	&overlay_remove_index,
	&overlay_read_index_stat,

	&overlay_open_query,
	&overlay_close_query,
	&overlay_free_query_cookie,
	&overlay_read_query,
	&overlay_rewind_query,

	&overlay_all_layers_mounted,
	&overlay_create_sub_vnode,
	&overlay_delete_sub_vnode
};


//	#pragma mark - filesystem module


static status_t
overlay_mount(fs_volume *volume, const char *device, uint32 flags,
	const char *args, ino_t *rootID)
{
	if (volume->super_volume == NULL)
		return B_UNSUPPORTED;

	TRACE_VOLUME("mounting write overlay\n");
	volume->private_volume = new(std::nothrow) OverlayVolume(volume);
	if (volume->private_volume == NULL)
		return B_NO_MEMORY;

	volume->ops = &sOverlayVolumeOps;
	return B_OK;
}


static status_t
overlay_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		case B_MODULE_UNINIT:
			return B_OK;
		default:
			return B_ERROR;
	}
}


static file_system_module_info sOverlayFileSystem = {
	{
		"file_systems/write_overlay" B_CURRENT_FS_API_VERSION,
		0,
		overlay_std_ops,
	},

	"write_overlay",				// short_name
	"Write Overlay File System",	// pretty_name
	0,								// DDM flags

	// scanning
	NULL, // identify_partition
	NULL, // scan_partition
	NULL, // free_identify_partition_cookie
	NULL, // free_partition_content_cookie

	// general operations
	&overlay_mount,

	// capability querying
	NULL, // get_supported_operations

	NULL, // validate_resize
	NULL, // validate_move
	NULL, // validate_set_content_name
	NULL, // validate_set_content_parameters
	NULL, // validate_initialize

	// shadow partition modification
	NULL, // shadow_changed

	// writing
	NULL, // defragment
	NULL, // repair
	NULL, // resize
	NULL, // move
	NULL, // set_content_name
	NULL, // set_content_parameters
	NULL // initialize
};


status_t
publish_overlay_vnode(fs_volume *volume, ino_t inodeNumber, void *privateNode,
	int type)
{
	return publish_vnode(volume, inodeNumber, privateNode, &sOverlayVnodeOps,
		type, 0);
}

}	// namespace write_overlay

using namespace write_overlay;

module_info *modules[] = {
	(module_info *)&sOverlayFileSystem,
	NULL,
};
