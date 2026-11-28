/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	VirtIO console ("virtio-serial") driver.

	Only the multiport form is supported, which is what QEMU, UTM and libvirt
	give a virtual machine for its agent channels: every port is a named byte
	stream between a program in the guest and the host. SPICE's guest agent
	channel ("com.redhat.spice.0") and its WebDAV channel
	("org.spice-space.webdav.0") are such ports, and so is QEMU's own clipboard
	agent (the "qemu-vdagent" character device).

	Each port is published as /dev/misc/virtio_ports/<name>. The ports come and
	go at any time: the host announces them on the control queue after the
	driver has said it is ready, so they are published from a worker thread
	rather than from register_child_devices().

	Queues: 0/1 are port 0's receive/transmit queues, 2/3 the control queues,
	and port n > 0 uses 2n + 2 and 2n + 3.
*/


#include <new>
#include <stdio.h>
#include <string.h>

#include <ByteOrder.h>
#include <KernelExport.h>
#include <OS.h>
#include <device_manager.h>
#include <virtio.h>

#include <condition_variable.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <virtio_console_driver.h>


//#define TRACE_VIRTIO_CONSOLE
#ifdef TRACE_VIRTIO_CONSOLE
#	define TRACE(x...) dprintf("virtio_console: " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...)		dprintf("virtio_console: " x)
#define INFO(x...)		dprintf("virtio_console: " x)


#define VIRTIO_CONSOLE_DRIVER_MODULE_NAME "drivers/misc/virtio_console/driver_v1"
#define VIRTIO_CONSOLE_DEVICE_MODULE_NAME "drivers/misc/virtio_console/device_v1"

#define VIRTIO_CONSOLE_F_SIZE			(1 << 0)
#define VIRTIO_CONSOLE_F_MULTIPORT		(1 << 1)
#define VIRTIO_CONSOLE_F_EMERG_WRITE	(1 << 2)

enum {
	VIRTIO_CONSOLE_DEVICE_READY = 0,
	VIRTIO_CONSOLE_DEVICE_ADD = 1,
	VIRTIO_CONSOLE_DEVICE_REMOVE = 2,
	VIRTIO_CONSOLE_PORT_READY = 3,
	VIRTIO_CONSOLE_CONSOLE_PORT = 4,
	VIRTIO_CONSOLE_RESIZE = 5,
	VIRTIO_CONSOLE_PORT_OPEN = 6,
	VIRTIO_CONSOLE_PORT_NAME = 7,
};

struct virtio_console_config {
	uint16	cols;
	uint16	rows;
	uint32	max_nr_ports;
	uint32	emerg_wr;
} _PACKED;

struct virtio_console_control {
	uint32	id;
	uint16	event;
	uint16	value;
} _PACKED;


// Ports beyond this number are refused: QEMU numbers ports from 1 in the
// order they are added, and a machine rarely has more than a handful.
static const uint32 kMaxPorts = 16;

static const size_t kRxBufferSize = 4096;
static const uint32 kRxBufferCount = 32;
static const size_t kTxBufferSize = 64 * 1024;

static const size_t kControlBufferSize = 512;
static const uint32 kControlRxCount = 16;

// How long the worker waits for a PORT_NAME after a port became ready before
// it publishes the port under its number.
static const bigtime_t kNameTimeout = 200000;


struct VirtioConsole;


struct RxBuffer {
	uint8*			data;
	phys_addr_t		physical;
	uint32			length;		// bytes the host wrote
	uint32			offset;		// bytes already read
	bool			queued;		// owned by the device
};


struct Port {
	VirtioConsole*		console;
	uint32				id;

	virtio_queue		rxQueue;
	virtio_queue		txQueue;

	// set by the worker thread
	bool				added;
	bool				ready;		// PORT_READY sent
	bigtime_t			readyTime;
	bool				published;
	char				name[B_FILE_NAME_LENGTH];
	char				path[B_PATH_NAME_LENGTH];

	// protected by lock (a spinlock: the queue callbacks run in interrupt
	// context)
	spinlock			lock;
	bool				hostConnected;
	bool				open;
	uint32				openGeneration;
	RxBuffer*			rxReady[kRxBufferCount];
	uint32				rxReadyHead;
	uint32				rxReadyCount;
	bool				txInFlight;
	ConditionVariable	rxCondition;
	ConditionVariable	txCondition;
	ConditionVariable	stateCondition;

	// one reader and one writer at a time
	mutex				readLock;
	mutex				writeLock;

	area_id				rxArea;
	RxBuffer			rxBuffers[kRxBufferCount];
	area_id				txArea;
	uint8*				txData;
	phys_addr_t			txPhysical;
};


struct ControlBuffer {
	uint8*			data;
	phys_addr_t		physical;
	uint32			length;
};


struct VirtioConsole {
	device_node*				node;
	virtio_device_interface*	virtio;
	virtio_device				device;
	uint64						features;
	uint32						portCount;
	virtio_queue*				queues;
	uint32						queueCount;

	Port*						ports[kMaxPorts];

	// control receive: buffers the host filled, handed to the worker
	virtio_queue				controlRxQueue;
	virtio_queue				controlTxQueue;
	area_id						controlArea;
	ControlBuffer				controlRx[kControlRxCount];
	spinlock					controlLock;
	ControlBuffer*				controlReady[kControlRxCount];
	uint32						controlReadyHead;
	uint32						controlReadyCount;
	sem_id						controlSem;

	// control transmit: one message at a time
	mutex						controlTxLock;
	uint8*						controlTxData;
	phys_addr_t					controlTxPhysical;
	int32						controlTxDone;
	ConditionVariable			controlTxCondition;

	thread_id					worker;
	bool						quit;

	mutex						portLock;
		// protects published/added/name/path of the ports against the
		// device hooks
};


static device_manager_info* sDeviceManager;


static status_t
allocate_dma(const char* name, size_t size, uint8** _data,
	phys_addr_t* _physical)
{
	size = ROUNDUP(size, B_PAGE_SIZE);
	void* data;
	area_id area = create_area(name, &data, B_ANY_KERNEL_ADDRESS, size,
		B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return area;

	physical_entry entry;
	status_t status = get_memory_map(data, size, &entry, 1);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}

	memset(data, 0, size);
	*_data = (uint8*)data;
	*_physical = entry.address;
	return area;
}


//	#pragma mark - control queue


static void
control_rx_callback(void* driverCookie, void* cookie)
{
	VirtioConsole* console = (VirtioConsole*)cookie;

	ControlBuffer* buffer;
	uint32 length;
	bool any = false;
	while (console->virtio->queue_dequeue(console->controlRxQueue,
			(void**)&buffer, &length)) {
		InterruptsSpinLocker locker(console->controlLock);
		if (console->controlReadyCount < kControlRxCount) {
			buffer->length = length;
			console->controlReady[(console->controlReadyHead
				+ console->controlReadyCount) % kControlRxCount] = buffer;
			console->controlReadyCount++;
			any = true;
		}
	}

	if (any)
		release_sem_etc(console->controlSem, 1, B_DO_NOT_RESCHEDULE);
}


static void
control_tx_callback(void* driverCookie, void* cookie)
{
	VirtioConsole* console = (VirtioConsole*)cookie;

	bool done = false;
	while (console->virtio->queue_dequeue(console->controlTxQueue, NULL,
			NULL)) {
		done = true;
	}

	if (done) {
		atomic_set(&console->controlTxDone, 1);
		console->controlTxCondition.NotifyAll();
	}
}


static void
queue_control_rx(VirtioConsole* console, ControlBuffer* buffer)
{
	physical_entry entry = { buffer->physical, kControlBufferSize };
	status_t status = console->virtio->queue_request(console->controlRxQueue,
		NULL, &entry, buffer);
	if (status != B_OK)
		ERROR("could not queue control buffer: %s\n", strerror(status));
}


static status_t
send_control(VirtioConsole* console, uint32 id, uint16 event, uint16 value)
{
	MutexLocker locker(console->controlTxLock);

	virtio_console_control message;
	message.id = B_HOST_TO_LENDIAN_INT32(id);
	message.event = B_HOST_TO_LENDIAN_INT16(event);
	message.value = B_HOST_TO_LENDIAN_INT16(value);
	memcpy(console->controlTxData, &message, sizeof(message));

	atomic_set(&console->controlTxDone, 0);

	physical_entry entry = { console->controlTxPhysical, sizeof(message) };
	status_t status = console->virtio->queue_request(console->controlTxQueue,
		&entry, NULL, console);
	if (status != B_OK) {
		ERROR("could not send control message %u: %s\n", event,
			strerror(status));
		return status;
	}

	// The host handles control messages right away; a second is generous.
	bigtime_t deadline = system_time() + 1000000;
	while (atomic_get(&console->controlTxDone) == 0) {
		ConditionVariableEntry wait;
		console->controlTxCondition.Add(&wait);
		if (atomic_get(&console->controlTxDone) != 0)
			break;
		if (wait.Wait(B_ABSOLUTE_TIMEOUT, deadline) == B_TIMED_OUT)
			break;
	}

	if (atomic_get(&console->controlTxDone) == 0) {
		ERROR("control message %u (port %" B_PRIu32 ") not taken\n", event,
			id);
		// The buffer stays the device's; reusing it for the next message
		// is harmless, as the host has not looked at this one yet either.
		return B_TIMED_OUT;
	}
	return B_OK;
}


//	#pragma mark - ports


static void
port_rx_callback(void* driverCookie, void* cookie)
{
	Port* port = (Port*)cookie;
	VirtioConsole* console = port->console;

	RxBuffer* buffer;
	uint32 length;
	bool any = false;
	while (console->virtio->queue_dequeue(port->rxQueue, (void**)&buffer,
			&length)) {
		InterruptsSpinLocker locker(port->lock);
		buffer->queued = false;
		buffer->length = min_c(length, kRxBufferSize);
		buffer->offset = 0;
		if (port->rxReadyCount < kRxBufferCount) {
			port->rxReady[(port->rxReadyHead + port->rxReadyCount)
				% kRxBufferCount] = buffer;
			port->rxReadyCount++;
			any = true;
		}
	}

	if (any)
		port->rxCondition.NotifyAll();
}


static void
port_tx_callback(void* driverCookie, void* cookie)
{
	Port* port = (Port*)cookie;
	VirtioConsole* console = port->console;

	bool done = false;
	while (console->virtio->queue_dequeue(port->txQueue, NULL, NULL))
		done = true;

	if (done) {
		InterruptsSpinLocker locker(port->lock);
		port->txInFlight = false;
		port->txCondition.NotifyAll();
	}
}


static void
queue_port_rx(Port* port, RxBuffer* buffer)
{
	{
		InterruptsSpinLocker locker(port->lock);
		if (buffer->queued)
			return;
		buffer->queued = true;
	}

	physical_entry entry = { buffer->physical, kRxBufferSize };
	status_t status = port->console->virtio->queue_request(port->rxQueue,
		NULL, &entry, buffer);
	if (status != B_OK) {
		ERROR("port %" B_PRIu32 ": could not queue receive buffer: %s\n",
			port->id, strerror(status));
		InterruptsSpinLocker locker(port->lock);
		buffer->queued = false;
	}
}


static Port*
create_port(VirtioConsole* console, uint32 id)
{
	Port* port = new(std::nothrow) Port;
	if (port == NULL)
		return NULL;

	memset((void*)port, 0, sizeof(Port));
	port->console = console;
	port->id = id;
	port->rxQueue = console->queues[id == 0 ? 0 : 2 * id + 2];
	port->txQueue = console->queues[id == 0 ? 1 : 2 * id + 3];
	B_INITIALIZE_SPINLOCK(&port->lock);
	new(&port->rxCondition) ConditionVariable;
	new(&port->txCondition) ConditionVariable;
	new(&port->stateCondition) ConditionVariable;
	port->rxCondition.Init(port, "virtio port receive");
	port->txCondition.Init(port, "virtio port transmit");
	port->stateCondition.Init(port, "virtio port state");
	mutex_init(&port->readLock, "virtio port read");
	mutex_init(&port->writeLock, "virtio port write");
	port->rxArea = -1;
	port->txArea = -1;

	uint8* rxData;
	phys_addr_t rxPhysical;
	port->rxArea = allocate_dma("virtio port receive",
		kRxBufferSize * kRxBufferCount, &rxData, &rxPhysical);
	port->txArea = allocate_dma("virtio port transmit", kTxBufferSize,
		&port->txData, &port->txPhysical);
	if (port->rxArea < 0 || port->txArea < 0) {
		ERROR("port %" B_PRIu32 ": no memory for buffers\n", id);
		delete_area(port->rxArea);
		delete_area(port->txArea);
		mutex_destroy(&port->readLock);
		mutex_destroy(&port->writeLock);
		delete port;
		return NULL;
	}

	for (uint32 i = 0; i < kRxBufferCount; i++) {
		port->rxBuffers[i].data = rxData + i * kRxBufferSize;
		port->rxBuffers[i].physical = rxPhysical + i * kRxBufferSize;
	}

	console->virtio->queue_setup_interrupt(port->rxQueue, port_rx_callback,
		port);
	console->virtio->queue_setup_interrupt(port->txQueue, port_tx_callback,
		port);
	return port;
}


static void
delete_port(Port* port)
{
	delete_area(port->rxArea);
	delete_area(port->txArea);
	mutex_destroy(&port->readLock);
	mutex_destroy(&port->writeLock);
	delete port;
}


static void
publish_port(VirtioConsole* console, Port* port)
{
	MutexLocker locker(console->portLock);
	if (port->published || !port->added)
		return;

	char name[B_FILE_NAME_LENGTH];
	if (port->name[0] != '\0')
		strlcpy(name, port->name, sizeof(name));
	else
		snprintf(name, sizeof(name), "port%" B_PRIu32, port->id);

	snprintf(port->path, sizeof(port->path), "misc/virtio_ports/%s", name);
	status_t status = sDeviceManager->publish_device(console->node, port->path,
		VIRTIO_CONSOLE_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		ERROR("could not publish %s: %s\n", port->path, strerror(status));
		return;
	}
	port->published = true;
	INFO("port %" B_PRIu32 " is /dev/%s\n", port->id, port->path);
}


static void
unpublish_port(VirtioConsole* console, Port* port)
{
	MutexLocker locker(console->portLock);
	if (!port->published)
		return;

	port->published = false;
	char path[B_PATH_NAME_LENGTH];
	strlcpy(path, port->path, sizeof(path));
	locker.Unlock();

	// unpublish_device() may call the close hook
	sDeviceManager->unpublish_device(console->node, path);
}


static void
handle_control(VirtioConsole* console, const uint8* data, uint32 length)
{
	if (length < sizeof(virtio_console_control))
		return;

	virtio_console_control message;
	memcpy(&message, data, sizeof(message));
	uint32 id = B_LENDIAN_TO_HOST_INT32(message.id);
	uint16 event = B_LENDIAN_TO_HOST_INT16(message.event);
	uint16 value = B_LENDIAN_TO_HOST_INT16(message.value);

	TRACE("control: port %" B_PRIu32 " event %u value %u\n", id, event, value);

	if (event == VIRTIO_CONSOLE_DEVICE_ADD) {
		if (id >= console->portCount) {
			ERROR("port %" B_PRIu32 " is beyond the %" B_PRIu32 " supported\n",
				id, console->portCount);
			send_control(console, id, VIRTIO_CONSOLE_PORT_READY, 0);
			return;
		}

		Port* port = console->ports[id];
		if (port == NULL) {
			port = create_port(console, id);
			if (port == NULL) {
				send_control(console, id, VIRTIO_CONSOLE_PORT_READY, 0);
				return;
			}
			console->ports[id] = port;
		}

		{
			MutexLocker locker(console->portLock);
			port->added = true;
			port->name[0] = '\0';
		}
		{
			InterruptsSpinLocker locker(port->lock);
			port->hostConnected = false;
			port->rxReadyCount = 0;
		}
		for (uint32 i = 0; i < kRxBufferCount; i++)
			queue_port_rx(port, &port->rxBuffers[i]);

		port->ready = true;
		port->readyTime = system_time();
		send_control(console, id, VIRTIO_CONSOLE_PORT_READY, 1);
		return;
	}

	if (id >= console->portCount || console->ports[id] == NULL)
		return;
	Port* port = console->ports[id];

	switch (event) {
		case VIRTIO_CONSOLE_DEVICE_REMOVE:
		{
			unpublish_port(console, port);
			{
				MutexLocker locker(console->portLock);
				port->added = false;
			}
			port->ready = false;
			InterruptsSpinLocker locker(port->lock);
			port->hostConnected = false;
			port->rxCondition.NotifyAll();
			port->txCondition.NotifyAll();
			port->stateCondition.NotifyAll();
			INFO("port %" B_PRIu32 " removed\n", id);
			break;
		}

		case VIRTIO_CONSOLE_PORT_NAME:
		{
			uint32 nameLength = length - sizeof(message);
			char name[B_FILE_NAME_LENGTH];
			nameLength = min_c(nameLength, sizeof(name) - 1);
			memcpy(name, data + sizeof(message), nameLength);
			name[nameLength] = '\0';
			for (char* c = name; *c != '\0'; c++) {
				if (*c == '/')
					*c = '_';
			}
			if (name[0] == '\0' || strcmp(name, ".") == 0
				|| strcmp(name, "..") == 0) {
				break;
			}

			// a port published under its number gets its name now
			bool republish;
			{
				MutexLocker locker(console->portLock);
				republish = port->published && strcmp(port->name, name) != 0;
				strlcpy(port->name, name, sizeof(port->name));
			}
			if (republish)
				unpublish_port(console, port);
			publish_port(console, port);
			break;
		}

		case VIRTIO_CONSOLE_CONSOLE_PORT:
			// A "virtconsole": nothing special here, it is published like
			// any other port.
			break;

		case VIRTIO_CONSOLE_PORT_OPEN:
		{
			InterruptsSpinLocker locker(port->lock);
			port->hostConnected = value != 0;
			if (!port->hostConnected)
				port->txCondition.NotifyAll();
			port->stateCondition.NotifyAll();
			TRACE("port %" B_PRIu32 ": host %s\n", id,
				value != 0 ? "connected" : "disconnected");
			break;
		}

		case VIRTIO_CONSOLE_RESIZE:
		default:
			break;
	}
}


static status_t
control_worker(void* cookie)
{
	VirtioConsole* console = (VirtioConsole*)cookie;

	send_control(console, 0, VIRTIO_CONSOLE_DEVICE_READY, 1);

	while (!console->quit) {
		status_t status = acquire_sem_etc(console->controlSem, 1,
			B_RELATIVE_TIMEOUT, kNameTimeout / 2);
		if (console->quit)
			break;

		while (true) {
			ControlBuffer* buffer = NULL;
			{
				InterruptsSpinLocker locker(console->controlLock);
				if (console->controlReadyCount > 0) {
					buffer = console->controlReady[console->controlReadyHead];
					console->controlReadyHead
						= (console->controlReadyHead + 1) % kControlRxCount;
					console->controlReadyCount--;
				}
			}
			if (buffer == NULL)
				break;

			handle_control(console, buffer->data,
				min_c(buffer->length, kControlBufferSize));
			queue_control_rx(console, buffer);
		}

		// Ports the host did not name are published under their number.
		bigtime_t now = system_time();
		for (uint32 i = 0; i < console->portCount; i++) {
			Port* port = console->ports[i];
			if (port != NULL && port->ready && !port->published
				&& now - port->readyTime >= kNameTimeout) {
				publish_port(console, port);
			}
		}

		(void)status;
	}

	return B_OK;
}


//	#pragma mark - device module API


static status_t
virtio_console_init_device(void* driverCookie, void** _cookie)
{
	*_cookie = driverCookie;
	return B_OK;
}


static void
virtio_console_uninit_device(void* cookie)
{
}


static Port*
find_port(VirtioConsole* console, const char* path)
{
	MutexLocker locker(console->portLock);
	for (uint32 i = 0; i < console->portCount; i++) {
		Port* port = console->ports[i];
		if (port != NULL && port->published && strcmp(port->path, path) == 0)
			return port;
	}
	return NULL;
}


struct PortHandle {
	Port*	port;
	uint32	generation;
};


static status_t
virtio_console_open(void* cookie, const char* path, int openMode,
	void** _cookie)
{
	VirtioConsole* console = (VirtioConsole*)cookie;
	Port* port = find_port(console, path);
	if (port == NULL)
		return B_ENTRY_NOT_FOUND;

	PortHandle* handle = new(std::nothrow) PortHandle;
	if (handle == NULL)
		return B_NO_MEMORY;

	{
		InterruptsSpinLocker locker(port->lock);
		if (port->open) {
			delete handle;
			return B_BUSY;
		}
		port->open = true;
		port->openGeneration++;
		handle->port = port;
		handle->generation = port->openGeneration;

		// what arrived while nobody listened is stale
		for (uint32 i = 0; i < port->rxReadyCount; i++) {
			RxBuffer* buffer = port->rxReady[(port->rxReadyHead + i)
				% kRxBufferCount];
			buffer->offset = buffer->length;
		}
	}

	send_control(console, port->id, VIRTIO_CONSOLE_PORT_OPEN, 1);
	*_cookie = handle;
	return B_OK;
}


static status_t
virtio_console_close(void* cookie)
{
	PortHandle* handle = (PortHandle*)cookie;
	Port* port = handle->port;

	{
		InterruptsSpinLocker locker(port->lock);
		if (port->open && port->openGeneration == handle->generation) {
			port->open = false;
			port->openGeneration++;
		}
		port->rxCondition.NotifyAll();
		port->txCondition.NotifyAll();
		port->stateCondition.NotifyAll();
	}

	if (port->ready)
		send_control(port->console, port->id, VIRTIO_CONSOLE_PORT_OPEN, 0);
	return B_OK;
}


static status_t
virtio_console_free(void* cookie)
{
	delete (PortHandle*)cookie;
	return B_OK;
}


static bool
handle_valid(PortHandle* handle)
{
	// called with the port's lock held
	Port* port = handle->port;
	return port->open && port->openGeneration == handle->generation
		&& port->ready;
}


static status_t
virtio_console_read(void* cookie, off_t position, void* buffer,
	size_t* _length)
{
	PortHandle* handle = (PortHandle*)cookie;
	Port* port = handle->port;
	size_t wanted = *_length;
	*_length = 0;
	if (wanted == 0)
		return B_OK;

	MutexLocker readLocker(port->readLock);

	size_t done = 0;
	while (done < wanted) {
		RxBuffer* rx = NULL;
		{
			InterruptsSpinLocker locker(port->lock);
			while (true) {
				if (!handle_valid(handle))
					return done > 0 ? B_OK : B_FILE_ERROR;

				// drop buffers that were fully read
				while (port->rxReadyCount > 0) {
					RxBuffer* head = port->rxReady[port->rxReadyHead];
					if (head->offset < head->length)
						break;
					port->rxReadyHead
						= (port->rxReadyHead + 1) % kRxBufferCount;
					port->rxReadyCount--;
					locker.Unlock();
					queue_port_rx(port, head);
					locker.Lock();
				}

				if (port->rxReadyCount > 0) {
					rx = port->rxReady[port->rxReadyHead];
					break;
				}
				if (done > 0)
					break;

				ConditionVariableEntry wait;
				port->rxCondition.Add(&wait);
				locker.Unlock();
				status_t status = wait.Wait(B_CAN_INTERRUPT);
				locker.Lock();
				if (status == B_INTERRUPTED)
					return B_INTERRUPTED;
			}
		}

		if (rx == NULL)
			break;

		size_t chunk = min_c(wanted - done, rx->length - rx->offset);
		status_t status = user_memcpy((uint8*)buffer + done,
			rx->data + rx->offset, chunk);
		if (status != B_OK)
			return status;
		rx->offset += chunk;
		done += chunk;
		*_length = done;

		if (rx->offset >= rx->length) {
			InterruptsSpinLocker locker(port->lock);
			if (port->rxReadyCount > 0
				&& port->rxReady[port->rxReadyHead] == rx) {
				port->rxReadyHead = (port->rxReadyHead + 1) % kRxBufferCount;
				port->rxReadyCount--;
				locker.Unlock();
				queue_port_rx(port, rx);
			}
		}
	}

	return B_OK;
}


static status_t
wait_tx_idle(PortHandle* handle)
{
	Port* port = handle->port;
	InterruptsSpinLocker locker(port->lock);
	while (port->txInFlight) {
		if (!handle_valid(handle))
			return B_FILE_ERROR;
		ConditionVariableEntry wait;
		port->txCondition.Add(&wait);
		locker.Unlock();
		status_t status = wait.Wait(B_CAN_INTERRUPT);
		locker.Lock();
		if (status == B_INTERRUPTED)
			return B_INTERRUPTED;
	}
	return B_OK;
}


static status_t
virtio_console_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	PortHandle* handle = (PortHandle*)cookie;
	Port* port = handle->port;
	size_t wanted = *_length;
	*_length = 0;

	MutexLocker writeLocker(port->writeLock);

	size_t done = 0;
	while (done < wanted) {
		status_t status = wait_tx_idle(handle);
		if (status != B_OK)
			return done > 0 ? B_OK : status;

		{
			InterruptsSpinLocker locker(port->lock);
			if (!handle_valid(handle))
				return done > 0 ? B_OK : B_FILE_ERROR;
			if (!port->hostConnected)
				return done > 0 ? B_OK : B_DEV_NOT_READY;
		}

		size_t chunk = min_c(wanted - done, kTxBufferSize);
		status = user_memcpy(port->txData, (const uint8*)buffer + done, chunk);
		if (status != B_OK)
			return status;

		{
			InterruptsSpinLocker locker(port->lock);
			port->txInFlight = true;
		}
		physical_entry entry = { port->txPhysical, chunk };
		status = port->console->virtio->queue_request(port->txQueue, &entry,
			NULL, port);
		if (status != B_OK) {
			InterruptsSpinLocker locker(port->lock);
			port->txInFlight = false;
			return done > 0 ? B_OK : status;
		}

		done += chunk;
		*_length = done;
	}

	// Return once the host has the data, so the buffer can be reused and
	// the caller knows it went out.
	status_t status = wait_tx_idle(handle);
	if (status == B_INTERRUPTED)
		return B_OK;
	return B_OK;
}


static status_t
virtio_console_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	PortHandle* handle = (PortHandle*)cookie;
	Port* port = handle->port;

	switch (op) {
		case VIRTIO_PORT_GET_HOST_CONNECTED:
		{
			uint32 connected;
			{
				InterruptsSpinLocker locker(port->lock);
				connected = port->hostConnected ? 1 : 0;
			}
			if (buffer == NULL || length < sizeof(uint32))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &connected, sizeof(connected));
		}

		case VIRTIO_PORT_WAIT_HOST_CONNECTED:
		{
			uint32 known;
			if (buffer == NULL || length < sizeof(uint32)
				|| user_memcpy(&known, buffer, sizeof(known)) != B_OK) {
				return B_BAD_VALUE;
			}

			uint32 connected;
			{
				InterruptsSpinLocker locker(port->lock);
				while (true) {
					if (!handle_valid(handle))
						return B_INTERRUPTED;
					connected = port->hostConnected ? 1 : 0;
					if (connected != known)
						break;
					ConditionVariableEntry wait;
					port->stateCondition.Add(&wait);
					locker.Unlock();
					status_t status = wait.Wait(B_CAN_INTERRUPT);
					locker.Lock();
					if (status == B_INTERRUPTED)
						return B_INTERRUPTED;
				}
			}
			return user_memcpy(buffer, &connected, sizeof(connected));
		}

		case B_GET_DEVICE_NAME:
			if (buffer == NULL)
				return B_BAD_VALUE;
			return user_strlcpy((char*)buffer, port->name,
				min_c(length, B_FILE_NAME_LENGTH));
	}

	return B_DEV_INVALID_IOCTL;
}


//	#pragma mark - driver module API


static float
virtio_console_supports_device(device_node* parent)
{
	const char* bus;
	uint16 deviceType;

	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "virtio") != 0) {
		return 0.0;
	}

	if (sDeviceManager->get_attr_uint16(parent, VIRTIO_DEVICE_TYPE_ITEM,
			&deviceType, true) != B_OK
		|| deviceType != VIRTIO_DEVICE_ID_CONSOLE) {
		return 0.0;
	}

	return 0.6;
}


static status_t
virtio_console_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "VirtIO console" }},
		{ NULL }
	};

	return sDeviceManager->register_node(node,
		VIRTIO_CONSOLE_DRIVER_MODULE_NAME, attrs, NULL, NULL);
}


static void
free_console(VirtioConsole* console)
{
	if (console->worker >= 0) {
		console->quit = true;
		release_sem(console->controlSem);
		status_t result;
		wait_for_thread(console->worker, &result);
	}

	for (uint32 i = 0; i < kMaxPorts; i++) {
		if (console->ports[i] != NULL)
			unpublish_port(console, console->ports[i]);
	}

	if (console->queues != NULL) {
		console->virtio->free_interrupts(console->device);
		console->virtio->free_queues(console->device);
	}

	for (uint32 i = 0; i < kMaxPorts; i++) {
		if (console->ports[i] != NULL)
			delete_port(console->ports[i]);
	}

	delete[] console->queues;
	if (console->controlArea >= 0)
		delete_area(console->controlArea);
	if (console->controlSem >= 0)
		delete_sem(console->controlSem);
	mutex_destroy(&console->controlTxLock);
	mutex_destroy(&console->portLock);
	delete console;
}


static status_t
virtio_console_init_driver(device_node* node, void** _cookie)
{
	VirtioConsole* console = new(std::nothrow) VirtioConsole;
	if (console == NULL)
		return B_NO_MEMORY;

	memset((void*)console, 0, sizeof(VirtioConsole));
	console->node = node;
	console->worker = -1;
	console->controlArea = -1;
	console->controlSem = -1;
	B_INITIALIZE_SPINLOCK(&console->controlLock);
	new(&console->controlTxCondition) ConditionVariable;
	console->controlTxCondition.Init(console, "virtio console control");
	mutex_init(&console->controlTxLock, "virtio console control tx");
	mutex_init(&console->portLock, "virtio console ports");

	device_node* parent = sDeviceManager->get_parent_node(node);
	sDeviceManager->get_driver(parent, (driver_module_info**)&console->virtio,
		(void**)&console->device);
	sDeviceManager->put_node(parent);

	status_t status = console->virtio->negotiate_features(console->device,
		VIRTIO_CONSOLE_F_MULTIPORT, &console->features, NULL);
	if (status != B_OK) {
		ERROR("feature negotiation failed: %s\n", strerror(status));
		free_console(console);
		return status;
	}

	if ((console->features & VIRTIO_CONSOLE_F_MULTIPORT) == 0) {
		// A plain console without named ports: nothing for this driver.
		INFO("device without multiport support, ignored\n");
		free_console(console);
		return B_UNSUPPORTED;
	}

	virtio_console_config config;
	status = console->virtio->read_device_config(console->device,
		offsetof(virtio_console_config, max_nr_ports), &config.max_nr_ports,
		sizeof(config.max_nr_ports));
	if (status != B_OK) {
		free_console(console);
		return status;
	}

	uint32 maxPorts = B_LENDIAN_TO_HOST_INT32(config.max_nr_ports);
	console->portCount = min_c(maxPorts, kMaxPorts);
	if (console->portCount == 0)
		console->portCount = 1;
	console->queueCount = 2 * console->portCount + 2;
	INFO("%" B_PRIu32 " ports (%" B_PRIu32 " supported)\n", maxPorts,
		console->portCount);

	console->queues = new(std::nothrow) virtio_queue[console->queueCount];
	if (console->queues == NULL) {
		free_console(console);
		return B_NO_MEMORY;
	}

	status = console->virtio->alloc_queues(console->device,
		console->queueCount, console->queues, NULL);
	if (status != B_OK) {
		ERROR("queue allocation failed: %s\n", strerror(status));
		delete[] console->queues;
		console->queues = NULL;
		free_console(console);
		return status;
	}
	console->controlRxQueue = console->queues[2];
	console->controlTxQueue = console->queues[3];

	uint8* controlData;
	phys_addr_t controlPhysical;
	console->controlArea = allocate_dma("virtio console control",
		kControlBufferSize * (kControlRxCount + 1), &controlData,
		&controlPhysical);
	if (console->controlArea < 0) {
		status = console->controlArea;
		free_console(console);
		return status;
	}
	for (uint32 i = 0; i < kControlRxCount; i++) {
		console->controlRx[i].data = controlData + i * kControlBufferSize;
		console->controlRx[i].physical = controlPhysical
			+ i * kControlBufferSize;
	}
	console->controlTxData = controlData + kControlRxCount * kControlBufferSize;
	console->controlTxPhysical = controlPhysical
		+ kControlRxCount * kControlBufferSize;

	console->controlSem = create_sem(0, "virtio console control");
	if (console->controlSem < 0) {
		status = console->controlSem;
		free_console(console);
		return status;
	}

	console->virtio->queue_setup_interrupt(console->controlRxQueue,
		control_rx_callback, console);
	console->virtio->queue_setup_interrupt(console->controlTxQueue,
		control_tx_callback, console);

	status = console->virtio->setup_interrupt(console->device, NULL, console);
	if (status != B_OK) {
		ERROR("interrupt setup failed: %s\n", strerror(status));
		free_console(console);
		return status;
	}

	for (uint32 i = 0; i < kControlRxCount; i++)
		queue_control_rx(console, &console->controlRx[i]);

	console->worker = spawn_kernel_thread(control_worker,
		"virtio console control", B_NORMAL_PRIORITY, console);
	if (console->worker < 0) {
		status = console->worker;
		free_console(console);
		return status;
	}
	resume_thread(console->worker);

	*_cookie = console;
	return B_OK;
}


static void
virtio_console_uninit_driver(void* cookie)
{
	free_console((VirtioConsole*)cookie);
}


static status_t
virtio_console_register_child_devices(void* cookie)
{
	// The ports are published as the host announces them.
	return B_OK;
}


//	#pragma mark -


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{ NULL }
};


struct device_module_info sVirtioConsoleDevice = {
	.info = {
		.name = VIRTIO_CONSOLE_DEVICE_MODULE_NAME,
	},

	.init_device = virtio_console_init_device,
	.uninit_device = virtio_console_uninit_device,

	.open = virtio_console_open,
	.close = virtio_console_close,
	.free = virtio_console_free,
	.read = virtio_console_read,
	.write = virtio_console_write,
	.control = virtio_console_control,
};


struct driver_module_info sVirtioConsoleDriver = {
	.info = {
		.name = VIRTIO_CONSOLE_DRIVER_MODULE_NAME,
	},

	.supports_device = virtio_console_supports_device,
	.register_device = virtio_console_register_device,
	.init_driver = virtio_console_init_driver,
	.uninit_driver = virtio_console_uninit_driver,
	.register_child_devices = virtio_console_register_child_devices,
};


module_info* modules[] = {
	(module_info*)&sVirtioConsoleDriver,
	(module_info*)&sVirtioConsoleDevice,
	NULL
};
