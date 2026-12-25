/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Changes files at random, while other processes read them, and compares
	everything that is read with a model of the files in memory.

	Each file has one process that makes it longer (with write(), behind a gap,
	from a buffer that ends too early, with ftruncate()), shorter, writes it
	anew after an open() with O_TRUNC, writes over parts of it (with write()
	or a shared mapping), throws it out of the file cache, and at times writes
	without that.
	The others use read(), fstat(), and shared and private mappings. What they
	get must be the file as it was when they began, or what one of the changes
	that were made meanwhile has written there. Anything else is an error: old
	contents of the blocks, zeros nobody wrote, a size the file never had.

	The volume should be a small one that is used for nothing else: its free
	blocks are filled with a pattern first. A full disk is not an error.

	Usage: bfs_file_model_test <directory> [seconds [MB to fill
		[MB of memory to leave [seed [directory for the copies]]]]]
	With "MB of memory to leave", the rest of the memory is used up, so that
	large writes go around the file cache.
	At the end there is a file "model<n>.ref" for each "model<n>", which must be
	the same, also after the volume was mounted again. When the volume is nearly
	full, have them written elsewhere.
*/


#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kFiles = 4;
static const int kReaders = 4;
	// for each file
static const size_t kMaxSize = 2 * 1024 * 1024;
static const int64 kChanges = 1024;
static const uint8 kOld = 0xff;
	// what the free blocks have; byte_for() never returns it


struct change {
	off_t	oldSize;
	off_t	newSize;
	off_t	dataStart;
	off_t	dataEnd;
	off_t	zeroStart;
	off_t	zeroEnd;
	const char*	kind;
	size_t	wanted;
		// for a write() that was cut short
};

struct file_model {
	int64	started;
	int64	completed;
		// numbers of the changes
	int64	version;
		// odd while the model itself is changed
	off_t	size;
	change	changes[kChanges];
	uint8	data[kMaxSize];
};

struct shared_state {
	int32	stop;
	int32	bigFailures;
	int64	changesMade, full, partial;
	int64	reads, stats, maps, faults;
	int64	wrongOld, wrongZero, wrongData, wrongLength, wrongSize, wrongFault;
	int64	wrongWriter, errors;
	file_model	files[kFiles];
};

static shared_state* sState;
static char sPath[kFiles][B_PATH_NAME_LENGTH];
static const char* sReferences;
static uint32 sRandom;
static sigjmp_buf sFaultJump;
static volatile sig_atomic_t sFaultExpected;


static inline uint32
next_random()
{
	sRandom = sRandom * 1664525 + 1013904223;
	return sRandom >> 8;
}


static inline uint32
random_below(uint32 limit)
{
	return limit == 0 ? 0 : (next_random() * 16777216ULL + next_random())
		% limit;
}


static inline uint8
byte_for(int file, int64 number, off_t offset)
{
	// Every 8 bytes say what they are: the file, the change that wrote them (4
	// times 6 bits), and where (3 times 6 bits).
	const int32 index = offset % 8;
	if (index == 0)
		return 0x80 + file;
	if (index <= 4)
		return 0x40 + ((number >> ((index - 1) * 6)) & 0x3f);
	return 0x40 + (((offset / 8) >> ((index - 5) * 6)) & 0x3f);
}


static void
print_origin(const char* what, const uint8* data)
{
	if (data[0] < 0x80 || data[0] >= 0x80 + kFiles) {
		fprintf(stderr, "    %s: %#x %#x %#x %#x\n", what, data[0], data[1],
			data[2], data[3]);
		return;
	}
	int64 number = 0;
	off_t offset = 0;
	for (int32 i = 0; i < 4; i++)
		number |= (int64)(data[1 + i] & 0x3f) << (i * 6);
	for (int32 i = 0; i < 3; i++)
		offset |= (off_t)(data[5 + i] & 0x3f) << (i * 6);
	fprintf(stderr, "    %s: file %d, change %" B_PRId64 ", written for %"
		B_PRIdOFF "\n", what, data[0] - 0x80, number, offset * 8);
}


static void
fault_handler(int signal)
{
	if (sFaultExpected)
		siglongjmp(sFaultJump, 1);
	_exit(99);
}


static bool
may_print()
{
	return atomic_add(&sState->bigFailures, 1) < 6;
}


static void
report_error(const char* what)
{
	const int error = errno;
	atomic_add64(&sState->errors, 1);
	if (may_print())
		fprintf(stderr, "%s: %s\n", what, strerror(error));
}


static void
print_changes(int file, int64 last)
{
	const file_model& model = sState->files[file];
	for (int64 i = max_c(last - 7, 1); i <= last; i++) {
		const change& next = model.changes[i % kChanges];
		fprintf(stderr, "    %" B_PRId64 " %s: size %" B_PRIdOFF " to %"
			B_PRIdOFF ", data %" B_PRIdOFF " to %" B_PRIdOFF "\n", i,
			next.kind, next.oldSize, next.newSize, next.dataStart,
			next.dataEnd);
		if (next.wanted != 0) {
			fprintf(stderr, "      (cut short, the buffer had %zu bytes)\n",
				next.wanted);
		}
	}
}


/*!	Like mmap(), but always at the same place, so a process can only have one of
	them. The page tables of an address space are not freed before its process
	ends: with an address of its own for each mapping, they would use up the
	memory within minutes.
*/
static uint8*
map_pages(size_t length, int protection, int flags, int fd, off_t offset)
{
	static void* sPlace = NULL;
	if (sPlace == NULL) {
		const size_t kRoom = 2 * kMaxSize;
		sPlace = mmap(NULL, kRoom, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1,
			0);
		if (sPlace == MAP_FAILED) {
			sPlace = NULL;
			return (uint8*)MAP_FAILED;
		}
		munmap(sPlace, kRoom);
	}
	return (uint8*)mmap(sPlace, length, protection, flags | MAP_FIXED, fd,
		offset);
}


//	#pragma mark - writer


struct writer {
	int			file;
	file_model*	model;
	int			fd;
	int			uncachedFD;
	int64		number;
	uint8*		buffer;

	writer(int index)
		:
		file(index),
		model(&sState->files[index]),
		fd(-1),
		uncachedFD(-1),
		number(0)
	{
		buffer = (uint8*)malloc(kMaxSize);
	}

	void Begin(const change& next)
	{
		number++;
		model->changes[number % kChanges] = next;
		atomic_set64(&model->started, number);
	}

	void End()
	{
		change& done = model->changes[number % kChanges];
		atomic_add64(&model->version, 1);
		__sync_synchronize();
		if (done.newSize > done.oldSize) {
			memset(model->data + done.oldSize, 0,
				done.newSize - done.oldSize);
		}
		for (off_t i = done.dataStart; i < done.dataEnd; i++)
			model->data[i] = byte_for(file, number, i);
		model->size = done.newSize;
		atomic_set64(&model->completed, number);
		__sync_synchronize();
		atomic_add64(&model->version, 1);
		atomic_add64(&sState->changesMade, 1);

		struct stat st;
		if (fstat(fd, &st) != 0)
			report_error("fstat");
		else if (st.st_size != done.newSize) {
			atomic_add64(&sState->wrongWriter, 1);
			if (may_print()) {
				fprintf(stderr, "file %d: size %" B_PRIdOFF " after change %"
					B_PRId64 " from %" B_PRIdOFF " to %" B_PRIdOFF "\n", file,
					st.st_size, number, done.oldSize, done.newSize);
			}
		}
	}

	void Write(off_t pos, size_t length, bool failing)
	{
		if (pos + length > kMaxSize)
			length = kMaxSize - pos;
		if (length == 0)
			return;

		const off_t size = model->size;
		change next = {};
		next.oldSize = size;
		next.newSize = max_c(size, pos + (off_t)length);
		next.dataStart = pos;
		next.dataEnd = pos + length;
		next.kind = uncachedFD >= 0 ? "uncached write" : "write";
		if (pos > size) {
			next.zeroStart = size;
			next.zeroEnd = pos;
		}

		uint8* from = buffer;
		size_t mapped = 0;
		size_t good = length;
		if (failing) {
			// the second half of the buffer does not exist
			good = (length / 2 + B_PAGE_SIZE - 1) / B_PAGE_SIZE * B_PAGE_SIZE;
			if (good >= length)
				failing = false;
		}
		if (failing) {
			mapped = (length + B_PAGE_SIZE - 1) / B_PAGE_SIZE * B_PAGE_SIZE;
			from = map_pages(mapped, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (from == MAP_FAILED)
				return;
			munmap(from + good, mapped - good);
		} else
			good = length;
		for (size_t i = 0; i < good; i++)
			from[i] = byte_for(file, number + 1, pos + i);

		Begin(next);
		ssize_t written = pwrite(uncachedFD >= 0 ? uncachedFD : fd, from,
			length, pos);
		if (written != (ssize_t)length) {
			if (written < 0 && errno == ENOSPC)
				atomic_add64(&sState->full, 1);
			else if (written < 0 && !failing)
				report_error("write");
			else
				atomic_add64(&sState->partial, 1);

			change& done = model->changes[number % kChanges];
			done.wanted = good;
			if (written <= 0) {
				done.newSize = size;
				done.dataEnd = done.dataStart;
				done.zeroEnd = done.zeroStart;
			} else {
				done.newSize = max_c(size, pos + (off_t)written);
				done.dataEnd = pos + written;
			}
		}
		End();
		if (failing)
			munmap(from, good);
	}

	void Truncate(off_t newSize)
	{
		change next = {};
		next.oldSize = model->size;
		next.newSize = newSize;
		next.kind = uncachedFD >= 0 ? "uncached ftruncate" : "ftruncate";
		if (newSize > next.oldSize) {
			next.zeroStart = next.oldSize;
			next.zeroEnd = newSize;
		}
		Begin(next);
		if (ftruncate(fd, newSize) != 0) {
			if (errno == ENOSPC)
				atomic_add64(&sState->full, 1);
			else
				report_error("ftruncate");
			change& done = model->changes[number % kChanges];
			done.newSize = done.oldSize;
			done.zeroEnd = done.zeroStart;
		}
		End();
	}

	void Rewrite()
	{
		const off_t size = model->size;
		change next = {};
		next.oldSize = size;
		next.kind = uncachedFD >= 0 ? "uncached O_TRUNC" : "O_TRUNC";
		Begin(next);
		int newFD = open(sPath[file], O_RDWR | O_TRUNC);
		if (newFD < 0) {
			report_error("open with O_TRUNC");
			model->changes[number % kChanges].newSize = size;
			End();
			return;
		}
		close(fd);
		fd = newFD;
		End();
		Write(0, size, false);
	}

	void WriteMapping()
	{
		const off_t size = model->size;
		if (size < B_PAGE_SIZE || uncachedFD >= 0) {
			// (read() does not look at mappings when the file cache is off)
			return;
		}
		const off_t start = random_below(size) / B_PAGE_SIZE * B_PAGE_SIZE;
		const off_t wanted = random_below(40000) + 1;
		const size_t length = min_c(size - start, wanted);
		uint8* address = map_pages(length, PROT_READ | PROT_WRITE, MAP_SHARED,
			fd, start);
		if (address == MAP_FAILED) {
			if (errno != ENOMEM)
				report_error("mmap to write");
			return;
		}
		change next = {};
		next.oldSize = next.newSize = size;
		next.dataStart = start;
		next.dataEnd = start + length;
		next.kind = "mapping";
		Begin(next);
		for (size_t i = 0; i < length; i++)
			address[i] = byte_for(file, number, start + i);
		End();
		munmap(address, length);
	}

	void Check()
	{
		const off_t size = model->size;
		for (off_t pos = 0; pos < size; pos += 65536) {
			const size_t length = min_c(size - pos, 65536);
			ssize_t bytes = pread(fd, buffer, length, pos);
			if (bytes == (ssize_t)length
				&& memcmp(buffer, model->data + pos, length) == 0) {
				continue;
			}
			atomic_add64(&sState->wrongWriter, 1);
			if (may_print()) {
				size_t i = 0;
				while (i < length && buffer[i] == model->data[pos + i])
					i++;
				fprintf(stderr, "file %d, nothing changes it: read %zd of %zu "
					"bytes at %" B_PRIdOFF ", byte %zu is %#x instead of %#x, "
					"size %" B_PRIdOFF ", change %" B_PRId64 "\n", file, bytes,
					length, pos, i, buffer[i], model->data[pos + i], size,
					number);
				size_t end = length;
				while (end > i && buffer[end - 1] == model->data[pos + end - 1])
					end--;
				fprintf(stderr, "    up to %" B_PRIdOFF "\n", pos + (off_t)end);
				const size_t word = (i + 7) / 8 * 8;
				if (word + 8 <= length)
					print_origin("first", buffer + word);
				if (end / 8 >= 1)
					print_origin("last", buffer + end / 8 * 8 - 8);
				print_changes(file, number);
			}
			return;
		}
	}

	void Run()
	{
		fd = open(sPath[file], O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (fd < 0) {
			report_error("open");
			return;
		}
		while (atomic_get(&sState->stop) == 0) {
			const off_t size = model->size;
			const uint32 value = next_random() % 100;
			const size_t length = value % 8 == 0
				? random_below(1024 * 1024) + 1 : random_below(30000) + 1;
			if (value < 30)
				Write(size, length, false);
			else if (value < 38)
				Write(size + random_below(100000), length, false);
			else if (value < 50)
				Write(random_below(size), length, false);
			else if (value < 54)
				Write(size, length, true);
			else if (value < 60)
				Truncate(min_c(size + length, kMaxSize));
			else if (value < 68)
				Truncate(random_below(size));
			else if (value < 82) {
				if (next_random() % 2 == 0)
					Evict();
				Rewrite();
			} else if (value < 88)
				WriteMapping();
			else if (value < 92)
				fsync(fd);
			else if (value < 95)
				Evict();
			else if (value < 97) {
				if (uncachedFD >= 0) {
					close(uncachedFD);
					uncachedFD = -1;
				} else if (next_random() % 4 == 0)
					uncachedFD = open(sPath[file], O_RDWR | O_NOCACHE);
			} else
				Check();

			if (model->size >= (off_t)kMaxSize - 100000)
				Truncate(random_below(100000));
			if (next_random() % 4 == 0)
				snooze(next_random() % 2000);
		}
		Check();
		if (uncachedFD >= 0)
			close(uncachedFD);

		// for a comparison after the volume was mounted again
		char path[B_PATH_NAME_LENGTH + 8];
		snprintf(path, sizeof(path), "%s/model%d.ref", sReferences, file);
		int reference = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (reference < 0 || write(reference, model->data, model->size)
				!= (ssize_t)model->size) {
			fprintf(stderr, "no reference for file %d: %s\n", file,
				strerror(errno));
			unlink(path);
		}
		close(reference);
		close(fd);
	}

	/*!	The next read of the file gets it from the disk. */
	void Evict()
	{
		int other = open(sPath[file], O_RDONLY | O_NOCACHE);
		if (other >= 0)
			close(other);
	}
};


//	#pragma mark - reader


struct reader {
	int			file;
	file_model*	model;
	int			fd;
	uint8*		buffer;
	uint8*		expected;
	int64		first;
	int64		last;
	off_t		size;
	off_t		smallest;
	off_t		largest;

	reader(int index)
		:
		file(index),
		model(&sState->files[index]),
		fd(-1)
	{
		buffer = (uint8*)malloc(kMaxLength);
		expected = (uint8*)malloc(kMaxLength);
	}

	static const size_t kMaxLength = 256 * 1024;

	/*!	Takes a consistent copy of the range. */
	void Begin(off_t pos, size_t length)
	{
		while (true) {
			const int64 version = atomic_get64(&model->version);
			if (version % 2 == 0) {
				first = model->completed;
				size = model->size;
				if (length > 0)
					memcpy(expected, model->data + pos, length);
				__sync_synchronize();
				if (atomic_get64(&model->version) == version)
					break;
			}
			snooze(20);
		}
	}

	/*!	Waits until the changes that were made meanwhile are over.
		\return whether they are all known
	*/
	bool End()
	{
		__sync_synchronize();
		last = atomic_get64(&model->started);
		while (atomic_get64(&model->completed) < last)
			snooze(50);
		smallest = largest = size;
		for (int64 i = first + 1; i <= last && i - first < kChanges; i++) {
			const change& next = model->changes[i % kChanges];
			smallest = min_c(smallest, next.newSize);
			largest = max_c(largest, next.newSize);
		}
		__sync_synchronize();
		return atomic_get64(&model->started) - first < kChanges;
	}

	bool IsSize(off_t value)
	{
		if (value == size)
			return true;
		for (int64 i = first + 1; i <= last; i++) {
			if (model->changes[i % kChanges].newSize == value)
				return true;
		}
		return false;
	}

	bool IsPossible(off_t offset, uint8 value, bool mapping)
	{
		// (a mapping has zeros behind the end of the file)
		if (mapping && value == 0 && offset >= smallest)
			return true;
		for (int64 i = first + 1; i <= last; i++) {
			const change& next = model->changes[i % kChanges];
			if (offset >= next.dataStart && offset < next.dataEnd
				&& value == byte_for(file, i, offset)) {
				return true;
			}
			if (value == 0 && offset >= next.zeroStart && offset < next.zeroEnd)
				return true;
		}
		return false;
	}

	void Compare(off_t pos, size_t length, const char* how, bool mapping)
	{
		for (size_t i = 0; i < length; i++) {
			if (buffer[i] == expected[i] && pos + (off_t)i < size)
				continue;
			if (IsPossible(pos + i, buffer[i], mapping))
				continue;

			int64* counter = &sState->wrongData;
			if (buffer[i] == kOld)
				counter = &sState->wrongOld;
			else if (buffer[i] == 0)
				counter = &sState->wrongZero;
			atomic_add64(counter, 1);
			if (may_print()) {
				fprintf(stderr, "file %d, %s of %zu bytes at %" B_PRIdOFF
					": byte %zu is %#x instead of %#x, size %" B_PRIdOFF
					" (%" B_PRIdOFF " to %" B_PRIdOFF "), changes %" B_PRId64
					" to %" B_PRId64 "\n", file, how, length, pos, i, buffer[i],
					expected[i], size, smallest, largest, first, last);
				size_t end = length;
				while (buffer[end - 1] == expected[end - 1])
					end--;
				const uint8 wrong = buffer[i];
				uint8 again = 0;
				pread(fd, &again, 1, pos + i);
				fprintf(stderr, "    up to %" B_PRIdOFF ", read again: %#x "
					"(was %#x), change %" B_PRId64 "\n", pos + (off_t)end,
					again, wrong, model->started);
				const size_t word = (pos + i + 7) / 8 * 8 - pos;
				const size_t lastWord = (pos + end) / 8 * 8 - pos;
				if (word + 8 <= length)
					print_origin("first", buffer + word);
				if (lastWord >= 8 && lastWord + 8 <= length) {
					print_origin("last", buffer + lastWord - 8);
					print_origin("behind", buffer + lastWord + 8);
				}
				print_changes(file, last);
			}
			return;
		}
	}

	void Read(off_t pos, size_t length)
	{
		Begin(pos, length);
		const ssize_t bytes = pread(fd, buffer, length, pos);
		const int error = errno;
		if (!End())
			return;

		atomic_add64(&sState->reads, 1);
		if (bytes < 0) {
			errno = error;
			report_error("read");
			return;
		}
		if (bytes < min_c((off_t)length, max_c(smallest - pos, 0))
			|| bytes > min_c((off_t)length, max_c(largest - pos, 0))) {
			atomic_add64(&sState->wrongLength, 1);
			if (may_print()) {
				fprintf(stderr, "file %d: read %zd of %zu bytes at %" B_PRIdOFF
					", size %" B_PRIdOFF " (%" B_PRIdOFF " to %" B_PRIdOFF
					"), changes %" B_PRId64 " to %" B_PRId64 "\n", file, bytes,
					length, pos, size, smallest, largest, first, last);
			}
			return;
		}
		Compare(pos, bytes, "read", false);
	}

	void Stat()
	{
		Begin(0, 0);
		struct stat st;
		if (fstat(fd, &st) != 0) {
			report_error("fstat");
			return;
		}
		if (!End())
			return;
		atomic_add64(&sState->stats, 1);
		if (!IsSize(st.st_size)) {
			atomic_add64(&sState->wrongSize, 1);
			if (may_print()) {
				fprintf(stderr, "file %d: fstat() says %" B_PRIdOFF ", size %"
					B_PRIdOFF " (%" B_PRIdOFF " to %" B_PRIdOFF "), changes %"
					B_PRId64 " to %" B_PRId64 "\n", file, st.st_size, size,
					smallest, largest, first, last);
			}
		}
	}

	void Map(off_t pos, size_t length, bool shared)
	{
		pos = pos / B_PAGE_SIZE * B_PAGE_SIZE;
		Begin(pos, length);
		if (pos + (off_t)length > size) {
			if (pos >= size)
				return;
			length = size - pos;
		}
		uint8* address = map_pages(length, PROT_READ,
			shared ? MAP_SHARED : MAP_PRIVATE, fd, pos);
		if (address == MAP_FAILED)
			return;

		volatile size_t done = 0;
		volatile bool fault = false;
		if (sigsetjmp(sFaultJump, 1) == 0) {
			sFaultExpected = 1;
			while (done < length) {
				const size_t bytes = min_c(length - done, (size_t)B_PAGE_SIZE);
				memcpy(buffer + done, address + done, bytes);
				done = done + bytes;
			}
		} else
			fault = true;
		sFaultExpected = 0;
		munmap(address, length);
		if (!End())
			return;

		atomic_add64(&sState->maps, 1);
		if (fault) {
			atomic_add64(&sState->faults, 1);
			if (smallest > pos + (off_t)done) {
				atomic_add64(&sState->wrongFault, 1);
				if (may_print()) {
					fprintf(stderr, "file %d: %s mapping has no page at %"
						B_PRIdOFF ", size %" B_PRIdOFF " (%" B_PRIdOFF " to %"
						B_PRIdOFF ")\n", file, shared ? "shared" : "private",
						pos + (off_t)done, size, smallest, largest);
				}
			}
		}
		Compare(pos, done, shared ? "shared mapping" : "private mapping", true);
	}

	void Run()
	{
		while (atomic_get(&sState->stop) == 0) {
			if (fd < 0)
				fd = open(sPath[file], O_RDONLY);
			if (fd < 0) {
				snooze(1000);
				continue;
			}
			const uint32 value = next_random() % 100;
			const size_t length = value % 2 == 0
				? random_below(kMaxLength) + 1 : random_below(6000) + 1;
			// near the end, or anywhere
			const off_t end = model->size;
			off_t pos = value % 3 == 0 ? max_c(end - (off_t)length / 2, 0)
				: random_below(end);
			if (value % 5 == 0)
				pos = 0;
			pos = min_c(pos, (off_t)(kMaxSize - length));

			if (value < 55)
				Read(pos, length);
			else if (value < 75)
				Stat();
			else
				Map(pos, length, value % 2 == 0);
			if (next_random() % 512 == 0) {
				close(fd);
				fd = -1;
			}
		}
	}
};


//	#pragma mark -


static void
use_up_memory(int leave)
{
	const size_t kPiece = 4 * 1024 * 1024;
	while (atomic_get(&sState->stop) == 0) {
		system_info info;
		get_system_info(&info);
		const uint64 left = (uint64)(info.max_pages - info.used_pages)
			* B_PAGE_SIZE / 1024 / 1024;
		if (left <= (uint64)leave) {
			snooze(200000);
			continue;
		}
		void* piece = mmap(NULL, kPiece, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (piece == MAP_FAILED) {
			snooze(200000);
			continue;
		}
		memset(piece, 1, kPiece);
	}
}


static bool
fill_free_blocks(const char* directory, int megaBytes)
{
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/fill", directory);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(path);
		return false;
	}
	static uint8 pattern[1024 * 1024];
	memset(pattern, kOld, sizeof(pattern));
	for (int i = 0; i < megaBytes; i++) {
		if (write(fd, pattern, sizeof(pattern)) != (ssize_t)sizeof(pattern))
			break;
	}
	fsync(fd);
	close(fd);
	unlink(path);
	sync();
	return true;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <directory> [seconds [MB to fill "
			"[MB of memory to leave [seed [directory for the copies]]]]]\n",
			argv[0]);
		return 1;
	}
	const int seconds = argc > 2 ? atoi(argv[2]) : 20;
	const int megaBytes = argc > 3 ? atoi(argv[3]) : 100;
	const int leave = argc > 4 ? atoi(argv[4]) : 0;
	const uint32 seed = argc > 5 ? atoi(argv[5]) : 1;
	sReferences = argc > 6 ? argv[6] : argv[1];

	sState = (shared_state*)mmap(NULL, sizeof(shared_state),
		PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sState == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(sState, 0, sizeof(shared_state));
	if (!fill_free_blocks(argv[1], megaBytes))
		return 1;

	struct sigaction action = {};
	action.sa_handler = fault_handler;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);

	pid_t children[kFiles * (1 + kReaders) + 1];
	int count = 0;
	for (int i = 0; i < kFiles; i++) {
		snprintf(sPath[i], sizeof(sPath[i]), "%s/model%d", argv[1], i);
		unlink(sPath[i]);
		for (int j = 0; j <= kReaders; j++) {
			children[count] = fork();
			if (children[count] == 0) {
				sRandom = seed * 7919 + i * 101 + j;
				if (j == 0) {
					writer(i).Run();
				} else
					reader(i).Run();
				_exit(0);
			}
			if (children[count] < 0) {
				perror("fork");
				sState->stop = 1;
				return 1;
			}
			count++;
		}
	}
	if (leave > 0) {
		children[count] = fork();
		if (children[count] == 0) {
			use_up_memory(leave);
			_exit(0);
		}
		if (children[count] > 0)
			count++;
	}

	sleep(seconds);
	atomic_set(&sState->stop, 1);

	// in case one of them hangs
	const bigtime_t deadline = system_time() + 120000000LL;
	int crashed = 0;
	for (int i = 0; i < count; i++) {
		int status = 0;
		pid_t result;
		while ((result = waitpid(children[i], &status, WNOHANG)) == 0
			&& system_time() < deadline) {
			snooze(20000);
		}
		if (result == 0) {
			fprintf(stderr, "process %d hangs\n", (int)children[i]);
			crashed++;
		} else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fprintf(stderr, "process %d ended with %#x\n", (int)children[i],
				status);
			crashed++;
		}
	}

	const shared_state& state = *sState;
	printf("%" B_PRId64 " changes (%" B_PRId64 " times the disk was full, %"
		B_PRId64 " cut short)\n", state.changesMade, state.full, state.partial);
	printf("%" B_PRId64 " reads, %" B_PRId64 " fstat(), %" B_PRId64
		" mappings, %" B_PRId64 " ended behind the file\n", state.reads,
		state.stats, state.maps, state.faults);
	printf("wrong: %" B_PRId64 " old contents, %" B_PRId64 " zeros, %" B_PRId64
		" other data, %" B_PRId64 " lengths, %" B_PRId64 " sizes, %" B_PRId64
		" faults, %" B_PRId64 " after a change; %" B_PRId64 " errors\n",
		state.wrongOld, state.wrongZero, state.wrongData, state.wrongLength,
		state.wrongSize, state.wrongFault, state.wrongWriter, state.errors);

	const bool passed = crashed == 0 && state.wrongOld == 0
		&& state.wrongZero == 0 && state.wrongData == 0
		&& state.wrongLength == 0 && state.wrongSize == 0
		&& state.wrongFault == 0 && state.wrongWriter == 0 && state.errors == 0
		&& state.changesMade > 0 && state.reads > 0 && state.maps > 0;
	printf("%s\n", passed ? "PASSED" : "FAILED");
	return passed ? 0 : 1;
}
