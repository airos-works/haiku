/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_SART_H
#define APPLE_SART_H


#include <OS.h>

#include "apple_rtkit.h"


/*!	The SART is the address filter in front of the SSD controller's
	coprocessor: the firmware only reaches the ranges of main memory that are
	entered here. (The data of NVMe commands does not go through it, that is
	what the controller's NVMMU is for.) Some entries are Apple's boot
	loader's and are left alone.
*/
class AppleSART : public AppleRTKitMemory {
public:
								AppleSART();
	virtual						~AppleSART();

	//!	\a node is the offset of the "apple,...-sart" node in gFDT.
			status_t			Init(int node);

	virtual	status_t			Map(phys_addr_t address, size_t size,
									uint64* _deviceAddress);
	virtual	void				Unmap(phys_addr_t address, size_t size);

	//!	Removes every entry made here.
			void				Clear();

private:
			void				_Get(uint32 index, uint32& flags,
									phys_addr_t& address, size_t& size);
			bool				_Set(uint32 index, uint32 flags,
									phys_addr_t address, size_t size);

			area_id				fArea;
			volatile uint32*	fRegisters;
			int					fVersion;
			uint32				fProtected;
				// entries that were in use before this driver came
			uint32				fOwn;
};


#endif	// APPLE_SART_H
