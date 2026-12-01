/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_DART_H
#define APPLE_DART_H


/*!	Apple's IOMMU (DART), the kind of the M1 generation ("t8020"), with
	translation: for the devices whose DART cannot be bypassed (PCIe).

	A DART serves up to 16 streams; which device is which stream is wired or,
	for PCIe, set in the host bridge. A stream that was attached here sees
	nothing but what Map() gave it: 16 KiB pages of physical memory at device
	addresses the DART chooses, in a window of 1 GiB that starts at 64 MiB
	(so that small and wild addresses fault). Everything else a device
	touches raises the DART's interrupt, which is logged with the stream and
	the address.

	Meant for memory that lives long (rings, buffer pools): a mapping costs
	a flush of the DART's TLB. Map() and Unmap() may block.
*/


#include <OS.h>
#include <SupportDefs.h>

#include <lock.h>


#define APPLE_DART_PAGE_SIZE	16384


class AppleDart {
public:
								AppleDart();
								~AppleDart();

	/*!	\a node is the DART's node in the kernel's device tree. Fails with
		B_NOT_SUPPORTED for another kind of DART, and with B_BUSY for one
		that is locked or already translates (the display's): those are not
		ours to reset.
	*/
			status_t			Init(int node);

	/*!	Gives the stream an empty address space and switches its translation
		on: from here on every access of the stream that is not mapped faults.
	*/
			status_t			AttachStream(uint32 stream);
			bool				IsAttached(uint32 stream) const;

	/*!	\a physicalAddress and \a size are multiples of 16 KiB. */
			status_t			Map(uint32 stream, phys_addr_t physicalAddress,
									size_t size, uint64* _deviceAddress);
			status_t			Unmap(uint32 stream, uint64 deviceAddress,
									size_t size);

			uint64				AddressLimit() const;
			phys_addr_t			Base() const { return fBase; }

private:
			struct Table {
				area_id			area;
				uint64*			entries;
				phys_addr_t		physical_address;
			};
			struct Stream;

	static	int32				_HandleFault(void* data);
			status_t			_AllocateTable(Table& table);
			void				_FlushTlb(uint32 stream);

			uint32				_Read(uint32 offset) const
									{ return fRegisters[offset / 4]; }
			void				_Write(uint32 offset, uint32 value)
									{ fRegisters[offset / 4] = value; }

			mutex				fLock;
			phys_addr_t			fBase;
			area_id				fArea;
			volatile uint32*	fRegisters;
			uint32				fVector;
			bool				fHandlerInstalled;
			Stream*				fStreams[16];
			int32				fFaults;
};


#endif	// APPLE_DART_H
