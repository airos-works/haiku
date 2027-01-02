/*
 * Copyright 2004-2020, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 */


//!	Connection between pure inode and kernel_interface attributes.


#include "Attribute.h"


// TODO: clean this up, find a better separation between Inode and this class
// TODO: even after Create(), the attribute cannot be stat() for until the
// first write


extern void fill_stat_buffer(Inode* inode, struct stat& stat);


// An attribute file stays alive through its vnode reference. For an inline
// attribute save just the small_data record so removing it needs no disk
// space. Only a subsequent write needs an anonymous attribute file.
struct UnlinkedAttribute {
	mutex			lock;
	int32			references;
	small_data*		small;
	Inode*			file;

	UnlinkedAttribute()
		:
		references(0),
		small(NULL),
		file(NULL)
	{
		mutex_init(&lock, "bfs unlinked attribute");
	}

	~UnlinkedAttribute()
	{
		if (file != NULL)
			put_vnode(file->GetVolume()->FSVolume(), file->ID());
		free(small);
		mutex_destroy(&lock);
	}

	status_t MakeFile(Volume* volume)
	{
		Transaction transaction(volume, 0);
		Inode* inode;
		status_t status = Inode::Create(transaction, NULL, NULL,
			S_ATTR | S_FILE | 0666, 0, small->Type(), NULL, NULL, &inode);
		if (status != B_OK)
			return status;

		// There is no directory entry. The last put_vnode() frees the file.
		status = remove_vnode(volume->FSVolume(), inode->ID());
		if (status == B_OK) {
			inode->Node().flags |= HOST_ENDIAN_TO_BFS_INT32(INODE_DELETED);
			inode->Node().flags &= ~HOST_ENDIAN_TO_BFS_INT32(INODE_IN_USE);
			status = inode->WriteBack(transaction);
		}
		status_t commit = transaction.Done();
		if (status == B_OK)
			status = commit;
		if (status == B_OK && small->DataSize() != 0) {
			size_t length = small->DataSize();
			status = inode->WriteAt(transaction, 0, small->Data(), &length);
			if (status == B_OK && length != small->DataSize())
				status = B_IO_ERROR;
		}
		if (status != B_OK) {
			put_vnode(volume->FSVolume(), inode->ID());
			return status;
		}

		file = inode;
		free(small);
		small = NULL;
		return B_OK;
	}
};


Attribute::Attribute(Inode* inode)
	:
	fUnlinked(NULL),
	fLocker(inode->fAttributeLock, false, false),
	fNodeGetter(inode->GetVolume()),
	fInode(inode),
	fSmall(NULL),
	fAttribute(NULL),
	fName(NULL)
{
}


Attribute::~Attribute()
{
	if (fUnlinked == NULL)
		Put();
}


status_t
Attribute::_Get(attr_cookie* cookie, Transaction* transaction)
{
	fLocker.Lock();
	fUnlinked = cookie->unlinked;
	if (fUnlinked == NULL)
		return Get(cookie->name);

	// The cookie keeps this object alive. Drop the namespace lock and
	// journal before taking its private lock: a writer may need both the
	// journal and space in the file cache.
	fLocker.Unlock();
	if (transaction != NULL) {
		status_t status = transaction->Done();
		if (status != B_OK)
			return status;
	}
	fLocker.SetTo(fUnlinked->lock, false);
	fSmall = fUnlinked->small;
	fAttribute = fUnlinked->file;
	return B_OK;
}


status_t
Attribute::CheckAccess(const char* name, int openMode)
{
	// Opening the name attribute using this function is not allowed,
	// also using the reserved indices name, last_modified, and size
	// shouldn't be allowed.
	// TODO: we might think about allowing to update those values, but
	//	really change their corresponding values in the bfs_inode structure
	if (name[0] == FILE_NAME_NAME && name[1] == '\0'
// TODO: reenable this check -- some WonderBrush locale files used them
/*		|| !strcmp(name, "name")
		|| !strcmp(name, "last_modified")
		|| !strcmp(name, "size")*/)
		RETURN_ERROR(B_NOT_ALLOWED);

	return fInode->CheckPermissions(open_mode_to_access(openMode));
}


status_t
Attribute::Get(const char* name)
{
	Put();

	fName = name;

	// try to find it in the small data region
	if (recursive_lock_lock(&fInode->SmallDataLock()) == B_OK) {
		status_t status = fNodeGetter.SetTo(fInode);
		if (status != B_OK) {
			recursive_lock_unlock(&fInode->SmallDataLock());
			return status;
		}

		fSmall = fInode->FindSmallData(fNodeGetter.Node(), (const char*)name);
		if (fSmall != NULL)
			return B_OK;

		recursive_lock_unlock(&fInode->SmallDataLock());
		fNodeGetter.Unset();
	}

	// then, search in the attribute directory
	return fInode->GetAttribute(name, &fAttribute);
}


void
Attribute::Put()
{
	if (fSmall != NULL) {
		recursive_lock_unlock(&fInode->SmallDataLock());
		fNodeGetter.Unset();
		fSmall = NULL;
	}

	if (fAttribute != NULL) {
		fInode->ReleaseAttribute(fAttribute);
		fAttribute = NULL;
	}
}


status_t
Attribute::Create(const char* name, type_code type, int openMode,
	attr_cookie** _cookie)
{
	return _Open(name, type, openMode, true, _cookie);
}


status_t
Attribute::Open(const char* name, int openMode, attr_cookie** _cookie)
{
	return _Open(name, 0, openMode, false, _cookie);
}


status_t
Attribute::_Open(const char* name, type_code type, int openMode, bool create,
	attr_cookie** _cookie)
{
	status_t status = CheckAccess(name, openMode);
	if (status != B_OK)
		return status;

	attr_cookie* cookie = new(std::nothrow) attr_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	ObjectDeleter<attr_cookie> cookieDeleter(cookie);

	Transaction transaction;
	for (;;) {
		fLocker.Lock();
		status = Get(name);
		if (status != B_OK) {
			if (!create || status != B_ENTRY_NOT_FOUND)
				return status;
			break;
		}
		if (create && (openMode & O_EXCL) != 0)
			return B_FILE_EXISTS;
		if (!create)
			type = fSmall != NULL ? fSmall->Type() : fAttribute->Type();

		// fs_write_attr() replaces inline contents in its write transaction.
		if ((openMode & O_TRUNC) == 0 || (fSmall != NULL
				&& ((openMode & O_REPLACE_ATTRIBUTE) != 0 || fSmall->DataSize() == 0))) {
			break;
		}
		if (fInode->GetVolume()->IsReadOnly())
			return B_READ_ONLY_DEVICE;
		if (transaction.IsStarted()) {
			status = _Truncate(transaction);
			if (status != B_OK)
				return status;
			break;
		}

		// Start the transaction before locking the inode, then look again.
		Put();
		fLocker.Unlock();
		status = transaction.Start(fInode->GetVolume(), fInode->BlockNumber());
		if (status != B_OK)
			return status;
	}

	status = transaction.Done();
	if (status != B_OK)
		return status;

	strlcpy(cookie->name, name, sizeof(cookie->name));
	cookie->type = type;
	cookie->create = create;
	cookie->unlinked = NULL;
	cookie->next = fInode->fOpenAttributes;
	fInode->fOpenAttributes = cookie;
	*_cookie = cookieDeleter.Detach();
	return B_OK;
}


/*static*/ void
Attribute::FreeCookie(Inode* inode, attr_cookie* cookie)
{
	MutexLocker locker(inode->fAttributeLock);
	attr_cookie** link = &inode->fOpenAttributes;
	while (*link != cookie)
		link = &(*link)->next;
	*link = cookie->next;

	UnlinkedAttribute* unlinked = cookie->unlinked;
	bool last = unlinked != NULL && --unlinked->references == 0;
	locker.Unlock();
	if (last)
		delete unlinked;
	delete cookie;
}


status_t
Attribute::Remove(Transaction& transaction, const char* name)
{
	fLocker.Lock();
	attr_cookie* first = fInode->fOpenAttributes;
	while (first != NULL
		&& (first->unlinked != NULL || strcmp(first->name, name) != 0)) {
		first = first->next;
	}

	UnlinkedAttribute* unlinked = NULL;
	ObjectDeleter<UnlinkedAttribute> deleter;
	if (first != NULL) {
		status_t status = Get(name);
		if (status != B_OK)
			return status;
		unlinked = new(std::nothrow) UnlinkedAttribute;
		if (unlinked == NULL)
			return B_NO_MEMORY;
		deleter.SetTo(unlinked);
		if (fSmall != NULL) {
			unlinked->small = (small_data*)malloc(fSmall->Size());
			if (unlinked->small == NULL)
				return B_NO_MEMORY;
			memcpy(unlinked->small, fSmall, fSmall->Size());
			Put();
		} else {
			unlinked->file = fAttribute;
			fAttribute = NULL;
		}
	}

	status_t status = fInode->RemoveAttribute(transaction, name);
	if (status == B_OK)
		status = transaction.Done();
	if (status != B_OK || first == NULL)
		return status;

	for (attr_cookie* cookie = first; cookie != NULL; cookie = cookie->next) {
		if (cookie->unlinked == NULL && strcmp(cookie->name, name) == 0) {
			cookie->unlinked = unlinked;
			unlinked->references++;
		}
	}
	deleter.Detach();
	return B_OK;
}


status_t
Attribute::Stat(attr_cookie* cookie, struct stat& stat)
{
	status_t status = _Get(cookie);
	if (status != B_OK)
		return status;

	if (fSmall != NULL) {
		fill_stat_buffer(fInode, stat);

		// overwrite some data to suit our needs
		stat.st_type = fSmall->Type();
		stat.st_size = fSmall->DataSize();
		stat.st_mtim = stat.st_ctim;
			// attribute changes cause status_change updates
	}

	if (fAttribute != NULL)
		fill_stat_buffer(fAttribute, stat);

	return B_OK;
}


status_t
Attribute::Read(attr_cookie* cookie, off_t pos, uint8* buffer, size_t* _length)
{
	status_t status = _Get(cookie);
	if (status != B_OK)
		return status;

	if (pos < 0)
		pos = 0;
	if (fAttribute != NULL)
		return fAttribute->ReadAt(pos, buffer, _length);
	if (pos >= fSmall->DataSize()) {
		*_length = 0;
		return B_OK;
	}
	*_length = min_c(*_length, (size_t)(fSmall->DataSize() - pos));
	return user_memcpy(buffer, fSmall->Data() + pos, *_length);
}


status_t
Attribute::Write(Transaction& transaction, attr_cookie* cookie, off_t pos,
	const uint8* buffer, size_t* _length, bool* _created)
{
	status_t status = _Get(cookie, &transaction);
	if (status != B_OK && !(cookie->create && status == B_ENTRY_NOT_FOUND))
		return status;

	if (fUnlinked != NULL) {
		if (fUnlinked->file == NULL) {
			status = fUnlinked->MakeFile(fInode->GetVolume());
			if (status != B_OK)
				return status;
		}
		return fUnlinked->file->WriteAt(transaction, pos, buffer, _length);
	}

	return fInode->WriteAttribute(transaction, cookie->name, cookie->type,
		pos, buffer, _length, _created);
}


status_t
Attribute::_Truncate(Transaction& transaction)
{
	if (fSmall != NULL) {
		const uint32 type = fSmall->Type();
		Put();
		size_t length = 0;
		return fInode->WriteAttribute(transaction, fName, type, 0,
			(const uint8*)"", &length, NULL);
	}

	fAttribute->WriteLockInTransaction(transaction);
	status_t status = fAttribute->SetFileSize(transaction, 0);
	if (status == B_OK)
		status = fAttribute->WriteBack(transaction);
	return status;
}
