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

	A DART that Apple's boot loader set up and locked (the display
	coprocessor's) or left translating (the display's) is not ours to reset:
	Init() with \a adopt leaves every register as it is, and AdoptStream()
	takes over a window of a stream's address space in the boot loader's
	own tables. Only first level entries that are free are ever written,
	so whatever the boot loader mapped stays mapped.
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
			status_t			Init(int node, bool adopt = false);

	/*!	Gives the stream an empty address space and switches its translation
		on: from here on every access of the stream that is not mapped faults.
	*/
			status_t			AttachStream(uint32 stream);
	/*!	The same with the window of Map() at \a windowBase (a multiple of
		32 MiB): 1 GiB from there. A coprocessor whose firmware sits at
		device address 0 (the camera's) asks for 0.
	*/
			status_t			AttachStream(uint32 stream, uint64 windowBase);
			bool				IsAttached(uint32 stream) const;

	/*!	Lets this DART's \a stream translate with the tables of the same
		stream of \a primary, which has to be attached: for a device behind
		several DARTs that must see one address space (the camera's three).
		The primary then flushes this DART's TLB with its own at every
		change. DetachStream() here before the primary's.
	*/
			status_t			MirrorStream(uint32 stream, AppleDart& primary);

	/*!	Switches the stream's translation off and frees its tables (of a
		mirror: only the former), those of every address space it has. The
		device behind it has to be stopped.
	*/
			status_t			DetachStream(uint32 stream);

	/*!	Several address spaces for one attached stream, of which the
		hardware uses one at a time: for a device that works for several
		programs in turn, none of which may reach another's memory (the
		video decoder's clients). AttachStream() makes space 0 and selects
		it. CreateAddressSpace() makes another one, empty, with the same
		window; SelectAddressSpace() puts a space's table into the stream's
		TTBR and flushes the TLB, so the device must be idle when it is
		called. Map(), MapAt(), MapPages(), Unmap() and Translate() work in
		the space selected last. Not for an adopted or mirrored stream.
	*/
			status_t			CreateAddressSpace(uint32 stream,
									uint32* _space);
			status_t			SelectAddressSpace(uint32 stream,
									uint32 space);
	//!	Not the selected one, nor space 0.
			status_t			DeleteAddressSpace(uint32 stream,
									uint32 space);
			uint32				SelectedAddressSpace(uint32 stream) const;

	/*!	After the DART lost its registers (a power cycle of its domain, the
		tables in memory kept): the stream translates again with the tables
		of the selected address space, everything mapped where it was.
	*/
			status_t			RestoreStream(uint32 stream);

	/*!	For a DART that was adopted: Map() of the stream hands out device
		addresses from \a windowBase on (a multiple of 32 MiB, below 4 GiB),
		\a windowSize bytes of them, in the tables the stream already has.
		Fails with B_BUSY if the boot loader's tables use any of it.
	*/
			status_t			AdoptStream(uint32 stream, uint64 windowBase,
									uint64 windowSize);

	/*!	For an adopted DART whose stream does not translate yet, but for
		which the boot loader built a table (Apple's device tree names it:
		the DART's "l2-tt-0", the external display coprocessor's on the
		M1): the stream translates with that table from now on, as the
		boot loader would have set it up. AdoptStream() then works as for a
		stream that was left translating. B_BUSY if it translates already.
	*/
			status_t			InstallTable(uint32 stream,
									phys_addr_t table);

	/*!	The physical address the stream reaches at \a deviceAddress, from the
		tables (anyone's): for buffers a coprocessor brings along.
	*/
			status_t			Translate(uint32 stream, uint64 deviceAddress,
									phys_addr_t* _physicalAddress);

	/*!	Maps at a device address of the caller's choice, inside the window. */
			status_t			MapAt(uint32 stream, uint64 deviceAddress,
									phys_addr_t physicalAddress, size_t size);

	/*!	\a physicalAddress and \a size are multiples of 16 KiB. */
			status_t			Map(uint32 stream, phys_addr_t physicalAddress,
									size_t size, uint64* _deviceAddress);
			status_t			Unmap(uint32 stream, uint64 deviceAddress,
									size_t size);
	/*!	Maps \a count pages of 16 KiB, each anywhere in memory, to one run of
		device addresses.
	*/
			status_t			MapPages(uint32 stream,
									const phys_addr_t* pages, uint32 count,
									uint64* _deviceAddress);

			uint64				AddressLimit() const;

			struct Stream;
			phys_addr_t			Base() const { return fBase; }

private:
			struct Table {
				area_id			area;
				uint64*			entries;
				phys_addr_t		physical_address;
			};

	static	int32				_HandleFault(void* data);
			void				_InstallFaultHandler(int node);
			status_t			_AllocateTable(Table& table);
			uint32				_FindRun(Stream* stream, uint32 pages);
			void				_FreeStream(Stream* stream);
			status_t			_EnsureTables(Stream* stream, uint32 first,
									uint32 pages);
			void				_SetPages(Stream* stream, uint32 first,
									uint32 pages, phys_addr_t physicalAddress);
			uint64				_ReadL1(Stream* stream, uint32 index) const;
			void				_WriteL1(Stream* stream, uint32 index,
									uint64 entry);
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
			bool				fAdopted;
			Stream*				fStreams[16];
				// the selected address space of each stream
			Stream*				fSpaces[16];
				// all of them, a list through Stream::nextSpace
			uint32				fNextSpace;
			int32				fFaults;
			AppleDart*			fMirrors[4];
			uint32				fMirrorStreams[4];
			int32				fMirrorCount;
			AppleDart*			fMirrorOf;
};


#endif	// APPLE_DART_H
