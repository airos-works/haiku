/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AVD_DEVICE_H
#define AVD_DEVICE_H


#include <vector>

#include <OS.h>

#include <apple_avd.h>


/*!	Memory the decoder reads or writes: the driver's, mapped here. */
struct AvdBuffer {
	uint32		id;
	area_id		area;
	uint8*		address;
	size_t		size;
	uint32		device;		// the decoder's address of it

	AvdBuffer() : id(0xffffffff), area(-1), address(NULL), size(0), device(0) {}
	bool IsValid() const { return address != NULL; }
};


/*!	/dev/video/apple_avd/0: buffers, and pictures as instruction words.

	Without the device (AVD_FAKE in the environment, or a host build) it
	makes buffers in memory at made-up device addresses and keeps the
	words of every picture instead of decoding: for comparing the words
	with a reference.
*/
class AvdDevice {
public:
								AvdDevice();
								~AvdDevice();

			status_t			Open(bool fake = false);
			void				Close();
			bool				IsOpen() const
									{ return fDevice >= 0 || fFake; }
			bool				IsFake() const { return fFake; }

			status_t			Allocate(AvdBuffer& buffer, size_t size);
			void				Free(AvdBuffer& buffer);
			//!	The CPU wrote \a size bytes at \a offset: to memory with them.
			void				SyncForDevice(const AvdBuffer& buffer,
									size_t offset, size_t size);
			//!	The CPU is about to read: drop what the cache has.
			void				SyncForCpu(const AvdBuffer& buffer,
									size_t offset, size_t size);

			/*!	\a submits: how often the post-processing pipe is
				started (HEVC: once for each tile). */
			status_t			Decode(uint32 pipe, const uint32* words,
									uint32 count, uint32& status,
									uint32 submits = 1);

			bigtime_t			PipeTime() const { return fPipeTime; }
			uint32				Pictures() const { return fPictures; }
			//!	fake: the words of every picture, in order
			const std::vector<std::vector<uint32> >& Recorded() const
									{ return fRecorded; }
			//!	fake: the submits of every picture
			const std::vector<uint32>& RecordedSubmits() const
									{ return fRecordedSubmits; }

private:
			int					fDevice;
			bool				fFake;
			uint32				fNextFake;
			bigtime_t			fPipeTime;
			uint32				fPictures;
			std::vector<std::vector<uint32> > fRecorded;
			std::vector<uint32>	fRecordedSubmits;
};


#endif	// AVD_DEVICE_H
