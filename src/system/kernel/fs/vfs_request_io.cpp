/*
 * Copyright 2008-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */

// included by vfs.cpp


//#define TRACE_VFS_REQUEST_IO
#ifdef TRACE_VFS_REQUEST_IO
#	define TRACE_RIO(x...) dprintf(x)
#else
#	define TRACE_RIO(x...) do {} while (false)
#endif


#include <heap.h>
#include <AutoDeleterDrivers.h>


// #pragma mark - AsyncIOCallback


AsyncIOCallback::~AsyncIOCallback()
{
}


/* static */ void
AsyncIOCallback::IORequestCallback(void* data, io_request* request,
	status_t status, bool partialTransfer, generic_size_t bytesTransferred)
{
	((AsyncIOCallback*)data)->IOFinished(status, partialTransfer,
		bytesTransferred);
}


// #pragma mark - StackableAsyncIOCallback


StackableAsyncIOCallback::StackableAsyncIOCallback(AsyncIOCallback* next)
	:
	fNextCallback(next)
{
}


// #pragma mark -


/*!	The thread that sends an iterative request in several rounds, while it
	waits for one of them. Lives on that thread's stack.
*/
struct iterative_io_submitter {
	ConditionVariable				condition;
	bool							request_finished;

	void RoundDone(bool finished)
	{
		request_finished = finished;
		condition.NotifyAll();
	}
};


struct iterative_io_cookie {
	struct vnode*					vnode;
	file_descriptor*				descriptor;
	iterative_io_get_vecs			get_vecs;
	iterative_io_finished			finished;
	void*							cookie;
	off_t							request_offset;
	io_request_finished_callback	next_finished_callback;
	void*							next_finished_cookie;
	iterative_io_submitter*			submitter;
		// set while it waits for a round that is not the last one
};


class DoIO {
public:
	DoIO(bool write)
		:
		fWrite(write)
	{
	}

	virtual	~DoIO()
	{
	}

	virtual status_t IO(off_t offset, void* buffer, size_t* length) = 0;

protected:
	bool	fWrite;
};


class CallbackIO : public DoIO {
public:
	CallbackIO(bool write,
			status_t (*doIO)(void* cookie, off_t offset, void* buffer,
				size_t* length),
			void* cookie)
		:
		DoIO(write),
		fDoIO(doIO),
		fCookie(cookie)
	{
	}

	virtual status_t IO(off_t offset, void* buffer, size_t* length)
	{
		return fDoIO(fCookie, offset, buffer, length);
	}

private:
	status_t (*fDoIO)(void*, off_t, void*, size_t*);
	void*		fCookie;
};


class VnodeIO : public DoIO {
public:
	VnodeIO(bool write, struct vnode* vnode, void* cookie)
		:
		DoIO(write),
		fVnode(vnode),
		fCookie(cookie)
	{
	}

	virtual status_t IO(off_t offset, void* buffer, size_t* length)
	{
		iovec vec;
		vec.iov_base = buffer;
		vec.iov_len = *length;

		// We need to use write_pages (if it exists and is supported) to bypass any caches.

		if (fWrite) {
			status_t status = B_UNSUPPORTED;
			if (HAS_FS_CALL(fVnode, write_pages))
				status = FS_CALL(fVnode, write_pages, fCookie, offset, &vec, 1, length);
			if (status == B_UNSUPPORTED)
				return FS_CALL(fVnode, write, fCookie, offset, buffer, length);
			return status;
		}

		status_t status = B_UNSUPPORTED;
		if (HAS_FS_CALL(fVnode, read_pages))
			status = FS_CALL(fVnode, read_pages, fCookie, offset, &vec, 1, length);
		if (status == B_UNSUPPORTED)
			return FS_CALL(fVnode, read, fCookie, offset, buffer, length);
		return status;
	}

private:
	struct vnode*	fVnode;
	void*			fCookie;
};


/*!	Creates the next sub requests of an iterative request, as many as go into
	one round.
	\param _count Set to how many there are. If there are none, and no error
		is returned, all that remained was sparse, or beyond the end.
	\param _last Set to whether nothing is left for another round.
*/
static status_t
do_iterative_fd_io_create_round(iterative_io_cookie* cookie,
	io_request* request, size_t& _count, bool& _last)
{
	static const size_t kMaxVecs = 8;
	static const size_t kMinSubRequests = 8;
	static const size_t kMaxSubRequests = 64;
		// enough for the 128 kB the file cache reads or writes at once, down
		// to blocks of 2 kB; read-ahead and the page writer send up to 1 MB
	static const size_t kMaxVIPSubRequests = 16;
		// the page writer's: nobody waits for those, but others wait behind
		// them for a slow disk

	const size_t maxSubRequests = (request->Flags() & B_VIP_IO_REQUEST) != 0
		? kMaxVIPSubRequests : kMaxSubRequests;

	off_t requestOffset = cookie->request_offset;
	size_t requestLength = request->Length()
		- (requestOffset - request->Offset());

	size_t subRequestCount = 0;
	bool partialTransfer = false;
	status_t error = B_OK;

	while (requestLength > 0 && error == B_OK
		&& subRequestCount + kMaxVecs <= maxSubRequests) {
		// get the next file vecs
		file_io_vec vecs[kMaxVecs];
		size_t vecCount = kMaxVecs;
		error = cookie->get_vecs(cookie->cookie, request, requestOffset,
			requestLength, vecs, &vecCount);
		if (error == B_BUFFER_OVERFLOW)
			error = B_OK;
		if (error != B_OK)
			break;
		TRACE_RIO("[%ld]  got %zu file vecs\n", find_thread(NULL), vecCount);

		const off_t vecsOffset = requestOffset;

		// create subrequests for the file vecs we've got
		for (size_t i = 0; i < vecCount && requestLength > 0; i++) {
			off_t vecOffset = vecs[i].offset;
			off_t vecLength = min_c(vecs[i].length, (off_t)requestLength);
			TRACE_RIO("[%ld]    vec %lu offset: %lld, length: %lld\n",
				find_thread(NULL), i, vecOffset, vecLength);

			// Special offset -1 means that this is part of sparse file that is
			// zero. We fill it in right here.
			if (vecOffset == -1) {
				if (request->IsWrite()) {
					panic("do_iterative_fd_io(): write to sparse file vector");
					error = B_BAD_VALUE;
					break;
				}

				error = request->ClearData(requestOffset, vecLength);
				if (error != B_OK)
					break;
			} else if (vecLength > 0) {
				// The pages under this request may be what others wait for to
				// get memory: only the first few sub requests are worth a wait
				// (or the page writer's reserve), more just make it faster.
				IORequest* subRequest;
				error = request->CreateSubRequest(requestOffset, vecOffset,
					vecLength, subRequest, subRequestCount >= kMinSubRequests);
				if (error != B_OK)
					break;

				subRequestCount++;
			}

			requestOffset += vecLength;
			requestLength -= vecLength;
		}

		if (error == B_OK && requestOffset == vecsOffset) {
			// This is as far as the file goes.
			partialTransfer = true;
			break;
		}
	}

	// Only if we couldn't create any subrequests, we fail. Otherwise those we
	// have are sent, and the rest is tried again in the next round.
	if (error != B_OK && subRequestCount == 0)
		return error;

	request->Advance(requestOffset - cookie->request_offset);
	cookie->request_offset = requestOffset;

	if (partialTransfer)
		request->SetTransferredBytes(true, request->TransferredBytes());

	_count = subRequestCount;
	_last = partialTransfer || request->RemainingBytes() == 0;
	return B_OK;
}


/*!	Sends an iterative request, a part of the file (or several) at a time. The
	request is always finished, or will be, when this returns.

	All of this is up to the thread the request comes from, never to the one
	that reports finished transfers (a disk's or an I/O scheduler's), as that
	one must not wait for anything a transfer is needed for that it has yet to
	report. And each step can wait: get_vecs() for the lock of the file's map,
	or for a block of its extent list; the sub requests for memory; and the
	io() hook, if it is that of a file system (a mounted disk image), for the
	image file's inode. All transfers of the image file have that one locked
	until they are finished, and a write that waits for them keeps everyone
	else out.

	This thread may wait for all of them, as it may have to do the whole
	transfer synchronously anyway, if the file system wants that. The transfers
	it has sent never need it again to be finished: those that a file system
	has to split are completely sent when its io() hook returns.

	So, a request with very many parts is not entirely asynchronous. Usually it
	is, the parts of a round do not wait for each other.

	There is no error to return, not even if the first part could not be found:
	the request has it, and has told whoever wants to know. An io() hook that
	returned it would have the request done once more if it is B_UNSUPPORTED
	(see vfs_vnode_io()), when it may be gone already.
*/
static void
do_iterative_fd_io_rounds(iterative_io_cookie* cookie, io_request* request)
{
	while (true) {
		size_t subRequestCount;
		bool last;
		status_t error = do_iterative_fd_io_create_round(cookie, request,
			subRequestCount, last);
		if (error != B_OK || subRequestCount == 0) {
			ASSERT(error != B_OK || last);
			request->SetStatusAndNotify(error);
			return;
		}

		iterative_io_submitter submitter;
		ConditionVariableEntry entry;
		if (!last) {
			submitter.condition.Init(cookie, "iterative I/O");
			submitter.condition.Add(&entry);
			cookie->submitter = &submitter;
		}

		// Schedule the subrequests. After the last one of the last round, the
		// request and the cookie may be gone.
		struct vnode* vnode = cookie->vnode;
		void* openCookie = cookie->descriptor->cookie;
		IORequest* nextSubRequest = request->FirstSubRequest();
		while (nextSubRequest != NULL) {
			IORequest* subRequest = nextSubRequest;
			nextSubRequest = request->NextSubRequest(subRequest);

			if (error == B_OK) {
				TRACE_RIO("[%ld]  scheduling subrequest: %p\n",
					find_thread(NULL), subRequest);
				error = vfs_vnode_io(vnode, openCookie, subRequest);
			} else {
				// Once scheduling a subrequest failed, we cancel all subsequent
				// subrequests.
				subRequest->SetStatusAndNotify(B_CANCELED);
			}
		}

		// TODO: Cancel the subrequests that were scheduled successfully.

		if (last)
			return;

		entry.Wait();
		submitter.condition.WaitForNotifications();
		if (submitter.request_finished) {
			// a part failed
			return;
		}

		cookie->submitter = NULL;
		request->DeleteSubRequests();
	}
}


/*!	All sub requests of a round are done, but the request is not. Called by the
	thread that reported the last one.
*/
static status_t
do_iterative_fd_io_round_done(void* _cookie, io_request* request,
	bool* _partialTransfer)
{
	iterative_io_cookie* cookie = (iterative_io_cookie*)_cookie;

	ASSERT(cookie->submitter != NULL);
	cookie->submitter->RoundDone(false);
	return B_OK;
}


static void
do_iterative_fd_io_finish(void* _cookie, io_request* request, status_t status,
	bool partialTransfer, generic_size_t bytesTransferred)
{
	iterative_io_cookie* cookie = (iterative_io_cookie*)_cookie;

	if (cookie->submitter != NULL) {
		// it waits for a round, but there will be no other
		cookie->submitter->RoundDone(true);
	}

	if (cookie->finished != NULL) {
		// This may be the thread that reports all finished transfers of a disk.
		// The hook usually puts the vnode. If that was the last reference to a
		// deleted file, the file system would have to remove it, and wait for
		// its journal, and so for this disk: put_vnode() leaves that to the
		// vnode undertaker.
		Thread* thread = thread_get_current_thread();
		thread->io_finished_hooks++;
		cookie->finished(cookie->cookie, request, status, partialTransfer,
			bytesTransferred);
		thread->io_finished_hooks--;
	}

	put_fd(cookie->descriptor);

	if (cookie->next_finished_callback != NULL) {
		cookie->next_finished_callback(cookie->next_finished_cookie, request,
			status, partialTransfer, bytesTransferred);
	}

	delete cookie;
}


static status_t
do_synchronous_iterative_vnode_io(struct vnode* vnode, void* openCookie,
	io_request* request, iterative_io_get_vecs getVecs,
	iterative_io_finished finished, void* cookie)
{
	IOBuffer* buffer = request->Buffer();
	VnodeIO io(request->IsWrite(), vnode, openCookie);

	iovec vector;
	void* virtualVecCookie = NULL;
	off_t offset = request->Offset();
	generic_size_t length = request->Length();

	status_t error = B_OK;
	bool partial = false;

	for (; error == B_OK && length > 0 && !partial
			&& buffer->GetNextVirtualVec(virtualVecCookie, vector) == B_OK;) {
		uint8* vecBase = (uint8*)vector.iov_base;
		generic_size_t vecLength = min_c(vector.iov_len, length);

		while (error == B_OK && vecLength > 0) {
			file_io_vec fileVecs[8];
			size_t fileVecCount = 8;
			if (getVecs != NULL) {
				error = getVecs(cookie, request, offset, vecLength, fileVecs,
					&fileVecCount);
			} else {
				fileVecs[0].offset = offset;
				fileVecs[0].length = vecLength;
				fileVecCount = 1;
			}
			if (error != B_OK)
				break;
			if (fileVecCount == 0) {
				partial = true;
				break;
			}

			for (size_t i = 0; i < fileVecCount; i++) {
				const file_io_vec& fileVec = fileVecs[i];
				size_t toTransfer = min_c(fileVec.length, (off_t)length);
				size_t transferred = toTransfer;
				error = io.IO(fileVec.offset, vecBase, &transferred);
				if (error != B_OK)
					break;

				offset += transferred;
				length -= transferred;
				vecBase += transferred;
				vecLength -= transferred;

				if (transferred != toTransfer) {
					partial = true;
					break;
				}
			}
		}
	}

	buffer->FreeVirtualVecCookie(virtualVecCookie);

	partial = (partial || length > 0);
	size_t bytesTransferred = request->Length() - length;
	request->SetTransferredBytes(partial, bytesTransferred);
	if (finished != NULL)
		finished(cookie, request, error, partial, bytesTransferred);
	request->SetStatusAndNotify(error);
	return error;
}


static status_t
synchronous_io(io_request* request, DoIO& io)
{
	TRACE_RIO("[%" B_PRId32 "] synchronous_io(request: %p (offset: %" B_PRIdOFF
		", length: %" B_PRIuGENADDR "))\n", find_thread(NULL), request,
		request->Offset(), request->Length());

	IOBuffer* buffer = request->Buffer();

	iovec vector;
	void* virtualVecCookie = NULL;
	off_t offset = request->Offset();
	generic_size_t length = request->Length();

	status_t status = B_OK;
	while (length > 0) {
		status = buffer->GetNextVirtualVec(virtualVecCookie, vector);
		if (status != B_OK)
			break;

		void* vecBase = (void*)(addr_t)vector.iov_base;
		size_t vecLength = min_c(vector.iov_len, length);

		TRACE_RIO("[%ld]   I/O: offset: %lld, vecBase: %p, length: %lu\n",
			find_thread(NULL), offset, vecBase, vecLength);

		size_t transferred = vecLength;
		status = io.IO(offset, vecBase, &transferred);
		if (status != B_OK)
			break;

		offset += transferred;
		length -= transferred;

		if (transferred != vecLength)
			break;
	}

	TRACE_RIO("[%ld] synchronous_io() finished: %#lx\n",
		find_thread(NULL), status);

	buffer->FreeVirtualVecCookie(virtualVecCookie);
	request->SetTransferredBytes(length > 0, request->Length() - length);
	request->SetStatusAndNotify(status);
	return status;
}


// #pragma mark - kernel private API


status_t
vfs_vnode_io(struct vnode* vnode, void* cookie, io_request* request)
{
	status_t result = B_ERROR;
	if (!HAS_FS_CALL(vnode, io)
		|| (result = FS_CALL(vnode, io, cookie, request)) == B_UNSUPPORTED) {
		// no io() call -- fall back to synchronous I/O
		VnodeIO io(request->IsWrite(), vnode, cookie);
		return synchronous_io(request, io);
	}

	return result;
}


status_t
vfs_synchronous_io(io_request* request,
	status_t (*doIO)(void* cookie, off_t offset, void* buffer, size_t* length),
	void* cookie)
{
	CallbackIO io(request->IsWrite(), doIO, cookie);
	return synchronous_io(request, io);
}


status_t
vfs_asynchronous_read_pages(struct vnode* vnode, void* cookie, off_t pos,
	const generic_io_vec* vecs, size_t count, generic_size_t numBytes,
	uint32 flags, AsyncIOCallback* callback)
{
	IORequest* request = IORequest::Create((flags & B_VIP_IO_REQUEST) != 0);
	if (request == NULL) {
		callback->IOFinished(B_NO_MEMORY, true, 0);
		return B_NO_MEMORY;
	}

	status_t status = request->Init(pos, vecs, count, numBytes, false,
		flags | B_DELETE_IO_REQUEST);
	if (status != B_OK) {
		delete request;
		callback->IOFinished(status, true, 0);
		return status;
	}

	request->SetFinishedCallback(&AsyncIOCallback::IORequestCallback,
		callback);

	return vfs_vnode_io(vnode, cookie, request);
}


status_t
vfs_asynchronous_write_pages(struct vnode* vnode, void* cookie, off_t pos,
	const generic_io_vec* vecs, size_t count, generic_size_t numBytes,
	uint32 flags, AsyncIOCallback* callback)
{
	IORequest* request = IORequest::Create((flags & B_VIP_IO_REQUEST) != 0);
	if (request == NULL) {
		callback->IOFinished(B_NO_MEMORY, true, 0);
		return B_NO_MEMORY;
	}

	status_t status = request->Init(pos, vecs, count, numBytes, true,
		flags | B_DELETE_IO_REQUEST);
	if (status != B_OK) {
		delete request;
		callback->IOFinished(status, true, 0);
		return status;
	}

	request->SetFinishedCallback(&AsyncIOCallback::IORequestCallback,
		callback);

	return vfs_vnode_io(vnode, cookie, request);
}


// #pragma mark - public API


status_t
do_fd_io(int fd, io_request* request)
{
	return do_iterative_fd_io(fd, request, NULL, NULL, NULL);
}


status_t
do_iterative_fd_io(int fd, io_request* request, iterative_io_get_vecs getVecs,
	iterative_io_finished finished, void* cookie)
{
	TRACE_RIO("[%" B_PRId32 "] do_iterative_fd_io(fd: %d, request: %p "
		"(offset: %" B_PRIdOFF ", length: %" B_PRIuGENADDR "))\n",
		find_thread(NULL), fd, request, request->Offset(), request->Length());

	struct vnode* vnode;
	file_descriptor* descriptor = get_fd_and_vnode(fd, &vnode, true);
	FileDescriptorPutter descriptorPutter(descriptor);
	if (descriptor != NULL && (request->IsWrite()
			? (descriptor->open_mode & O_RWMASK) == O_RDONLY
			: (descriptor->open_mode & O_RWMASK) == O_WRONLY)) {
		descriptor = NULL;
	}

	if (descriptor == NULL) {
		if (finished != NULL)
			finished(cookie, request, B_FILE_ERROR, true, 0);
		request->SetStatusAndNotify(B_FILE_ERROR);
		return B_FILE_ERROR;
	}

	if (!HAS_FS_CALL(vnode, io)) {
		// no io() call -- fall back to synchronous I/O
		return do_synchronous_iterative_vnode_io(vnode, descriptor->cookie,
			request, getVecs, finished, cookie);
	}

	iterative_io_cookie* iterationCookie
		= (request->Flags() & B_VIP_IO_REQUEST) != 0
			? new(malloc_flags(HEAP_PRIORITY_VIP)) iterative_io_cookie
			: new(std::nothrow) iterative_io_cookie;
	if (iterationCookie == NULL) {
		// no memory -- fall back to synchronous I/O
		return do_synchronous_iterative_vnode_io(vnode, descriptor->cookie,
			request, getVecs, finished, cookie);
	}

	iterationCookie->vnode = vnode;
	iterationCookie->descriptor = descriptor;
	iterationCookie->get_vecs = getVecs;
	iterationCookie->finished = finished;
	iterationCookie->cookie = cookie;
	iterationCookie->request_offset = request->Offset();
	iterationCookie->next_finished_callback = request->FinishedCallback(
		&iterationCookie->next_finished_cookie);
	iterationCookie->submitter = NULL;

	request->SetFinishedCallback(&do_iterative_fd_io_finish, iterationCookie);
	descriptorPutter.Detach();
		// From now on the descriptor is put by our finish callback.

	if (getVecs == NULL)
		return vfs_vnode_io(vnode, descriptor->cookie, request);

	request->SetIterationCallback(&do_iterative_fd_io_round_done,
		iterationCookie);
	do_iterative_fd_io_rounds(iterationCookie, request);
	return B_OK;
}
