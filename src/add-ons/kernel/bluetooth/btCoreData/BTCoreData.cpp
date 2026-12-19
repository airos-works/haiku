/*
 * Copyright 2008 Oliver Ruiz Dorantes, oliver.ruiz.dorantes_at_gmail.com
 * All rights reserved. Distributed under the terms of the MIT License.
 */
#include "ConnectionInterface.h"


#include <bluetooth/bdaddrUtils.h>
#include <bluetooth/bluetooth_error.h>
#include <bluetooth/HCI/btHCI_transport.h>
#include <bluetooth/HCI/btHCI_command.h>
#include <bluetooth/HCI/btHCI_event.h>
#include <ByteOrder.h>

#define BT_DEBUG_THIS_MODULE
#include <btDebug.h>


int32 api_version = B_CUR_DRIVER_API_VERSION;


mutex sConnectionListLock = MUTEX_INITIALIZER("bt connection list");
DoublyLinkedList<HciConnection> sConnectionList;
net_buffer_module_info* gBufferModule = NULL;


inline bool
ExistConnectionByDestination(const bdaddr_t& destination, hci_id hid = -1)
{
	return ConnectionByDestination(destination, hid) != NULL;
}


inline bool
ExistConnectionByHandle(uint16 handle, hci_id hid)
{
	return ConnectionByHandle(handle, hid);
}


status_t
PostEvent(bluetooth_device* ndev, void* event, size_t size)
{
	struct hci_event_header* outgoingEvent = (struct hci_event_header*) event;
	status_t err;

	// Take actions on certain type of events.
	switch (outgoingEvent->ecode) {
		case HCI_EVENT_CONN_COMPLETE:
		{
			struct hci_ev_conn_complete* data
				= (struct hci_ev_conn_complete*)(outgoingEvent + 1);

			// TODO: XXX parse handle field
			if (data->status != BT_OK)
				break;

			HciConnection* conn = AddConnection(data->handle, BT_ACL,
				data->bdaddr, ndev->index);

			if (conn == NULL)
				panic("no mem for conn desc");
			conn->ndevice = ndev;
			conn->isLE = false;
			TRACE("%s: Registered connection handle=%#x\n", __func__,
				data->handle);
			break;
		}

		case HCI_EVENT_LE_META:
		{
			if (outgoingEvent->elen < sizeof(hci_ev_le_conn_complete)
				|| size < sizeof(hci_event_header)
					+ sizeof(hci_ev_le_conn_complete))
				break;
			const hci_ev_le_conn_complete* data
				= (const hci_ev_le_conn_complete*)(outgoingEvent + 1);
			if (data->subevent != HCI_LE_SUBEVENT_CONN_COMPLETE
				|| data->status != BT_OK)
				break;

			uint16 handle = B_LENDIAN_TO_HOST_INT16(data->handle);
			const bdaddr_t& peer = data->peer_address;
			dprintf("btCoreData: LE link up, handle %#x peer "
				"%02X:%02X:%02X:%02X:%02X:%02X (type %u) interval %u latency "
				"%u timeout %u\n", handle, peer.b[5], peer.b[4], peer.b[3],
				peer.b[2], peer.b[1], peer.b[0], data->peer_address_type,
				B_LENDIAN_TO_HOST_INT16(data->connection_interval),
				B_LENDIAN_TO_HOST_INT16(data->connection_latency),
				B_LENDIAN_TO_HOST_INT16(data->supervision_timeout));

			// A link whose Disconnection Complete was lost (for example
			// across a bluetooth_server restart) would otherwise shadow this
			// one: L2CAP looks connections up by peer address.
			HciConnection* stale;
			while ((stale = ConnectionByDestination(peer, ndev->index)) != NULL
				&& stale->handle != handle) {
				dprintf("btCoreData: dropping stale link handle %#x to the same "
					"peer\n", stale->handle);
				if (RemoveConnection(stale->handle, ndev->index) != B_OK)
					break;
			}

			HciConnection* conn = AddConnection(handle, BT_ACL,
				data->peer_address, ndev->index);
			if (conn == NULL) {
				ERROR("%s: Cannot register LE connection handle=%#x\n",
					__func__, handle);
				break;
			}
			conn->ndevice = ndev;
			conn->isLE = true;
			TRACE("%s: Registered LE connection handle=%#x\n",
				__func__, handle);
			break;
		}

		case HCI_EVENT_CMD_COMPLETE:
		{
			// Command Complete: ncmd, opcode, status. A successful HCI
			// Reset ended every link the controller had, including those
			// it kept from before this boot that we never saw come up.
			if (outgoingEvent->elen < 4
				|| size < sizeof(hci_event_header) + 4)
				break;
			const uint8* data = (const uint8*)(outgoingEvent + 1);
			uint16 opcode = data[1] | (data[2] << 8);
			if (opcode == PACK_OPCODE(OGF_CONTROL_BASEBAND, OCF_RESET)
				&& data[3] == BT_OK)
				RemoveConnections(ndev->index);
			break;
		}

		case HCI_EVENT_DISCONNECTION_COMPLETE:
		{
			struct hci_ev_disconnection_complete_reply* data;

			data = (struct hci_ev_disconnection_complete_reply*)
				(outgoingEvent + 1);

			HciConnection* conn = ConnectionByHandle(data->handle,
				ndev->index);
			if (conn != NULL && conn->isLE) {
				dprintf("btCoreData: LE link down, handle %#x status %#x "
					"reason %#x\n", data->handle, data->status, data->reason);
			}
			if (data->status == BT_OK)
				RemoveConnection(data->handle, ndev->index);
			TRACE("%s: unRegistered connection handle=%#x\n", __func__,
				data->handle);
			break;
		}

	}

	// forward to bluetooth server
	port_id port = find_port(BT_USERLAND_PORT_NAME);
	if (port != B_NAME_NOT_FOUND) {
		// The HCI receive thread calls this, and ACL data (keyboards, mice,
		// audio) waits behind it. A server that is busy for a moment gets
		// a little time; one that does not read at all (stopped, hung, in
		// a crash alert) none, until it reads again.
		static int32 sServerStalled = 0;
		const bigtime_t timeout = atomic_get(&sServerStalled) != 0
			? 0 : 100000;

		err = write_port_etc(port, PACK_PORTCODE(BT_EVENT, ndev->index, -1),
			event, size, B_RELATIVE_TIMEOUT, timeout);

		if (err == B_OK) {
			if (atomic_get_and_set(&sServerStalled, 0) != 0)
				ERROR("%s: the bluetooth_server reads events again\n",
					__func__);
		} else if (err == B_TIMED_OUT || err == B_WOULD_BLOCK) {
			if (atomic_get_and_set(&sServerStalled, 1) == 0) {
				ERROR("%s: the bluetooth_server does not read its events, "
					"dropping them\n", __func__);
			}
		} else
			ERROR("%s: Error posting userland %s\n", __func__, strerror(err));

	} else {
		ERROR("%s: bluetooth_server not found for posting!\n", __func__);
		err = B_NAME_NOT_FOUND;
	}

	return err;
}


static status_t
bcd_std_ops(int32 op, ...)
{
	status_t status;

	switch (op) {
		case B_MODULE_INIT:
			new (&sConnectionList) DoublyLinkedList<HciConnection>;

			status = get_module(NET_BUFFER_MODULE_NAME,
				(module_info **)&gBufferModule);
			if (status != B_OK)
				return status;

			return B_OK;

		case B_MODULE_UNINIT:
			put_module(NET_BUFFER_MODULE_NAME);
			return B_OK;
	}

	return B_ERROR;
}


bluetooth_core_data_module_info sBCDModule = {
	{
		BT_CORE_DATA_MODULE_NAME,
		0,
		bcd_std_ops
	},
	PostEvent,
	AddConnection,
	// RemoveConnection,
	RemoveConnection,

	RouteConnection,

	ConnectionByHandle,
	ConnectionByDestination,

	allocate_command_ident,
	lookup_command_ident,
	free_command_ident,

	RemoveConnections,
};


module_info* modules[] = {
	(module_info*)&sBCDModule,
	NULL
};
