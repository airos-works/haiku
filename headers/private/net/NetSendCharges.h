/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef NET_SEND_CHARGES_H
#define NET_SEND_CHARGES_H


#include <net_buffer.h>


/*!	For drivers that copy what they send into a ring and free the net_buffer at
	once: keeps the charges of the net_buffers (see net_send_account) for each
	slot of the ring until the device has sent it.
	A driver that uses this reports ETHER_COUNTS_SENT, and looks for frames
	that were sent on ETHER_RECLAIM_SENT. All methods are called with the
	transmit lock held.
*/
template<uint32 kSlotCount>
class NetSendCharges {
public:
	void Init()
	{
		for (uint32 i = 0; i < kSlotCount; i++)
			fSlots[i].account = NULL;
	}

	/*!	The data of \a buffer is in \a slot now, the caller may free it. */
	void Take(net_buffer_module_info* module, uint32 slot, net_buffer* buffer)
	{
		fModule = module;
		Release(slot);
			// in case the ring was reset
		fSlots[slot].account = buffer->send_account;
		fSlots[slot].charge = buffer->send_charge;
		buffer->send_account = NULL;
	}

	/*!	The device has sent what was in \a slot. */
	void Release(uint32 slot)
	{
		net_send_account* account = fSlots[slot].account;
		if (account != NULL) {
			fSlots[slot].account = NULL;
			fModule->release_send_account(account, fSlots[slot].charge);
		}
	}

	void ReleaseAll()
	{
		for (uint32 i = 0; i < kSlotCount; i++)
			Release(i);
	}

private:
	struct Slot {
		net_send_account*	account;
		uint32				charge;
	};

	net_buffer_module_info*	fModule;
	Slot					fSlots[kSlotCount];
};


#endif	// NET_SEND_CHARGES_H
