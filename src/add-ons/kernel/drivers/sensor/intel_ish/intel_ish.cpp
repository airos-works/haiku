/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The Intel Integrated Sensor Hub (ISH): a small processor in the PCH that
	runs the sensors of a laptop or a tablet (the accelerometer behind the
	screen, the gyroscope, the light sensor, the lid's...) and hands them to
	the operating system as HID devices, over a doorbell and 128 byte message
	registers (Linux: drivers/hid/intel-ish-hid).

	The layers, bottom up:
	- IPC: one message each way at a time. The host writes the message
	  registers, then the doorbell; the firmware takes it and clears the
	  doorbell's busy bit. The firmware's messages come with an interrupt;
	  the host clears the doorbell once it has copied them.
	  "Management" messages reset the link; ISHTP messages carry the rest.
	- ISHTP: messages between host clients and firmware clients, in
	  fragments of at most 124 bytes. Address 0 is the bus itself (HBM): its
	  start, the list of firmware clients and their properties, connecting
	  to one, and flow control (one message may be sent per credit).
	- The HID client (protocol 33aecd58-b679-4e54-9bd9-a04d34f0c226): lists
	  the HID devices, gives their report descriptors, gets and sets feature
	  reports, and reads input reports.
	- HID sensors (usage page 0x20): each sensor is a collection with a
	  report of its own: feature fields (reporting state, power state, report
	  interval) and input fields (for an accelerometer X, Y and Z).

	The firmware's own boot is started by the host: after a cold start it
	waits for the host (FW status 4), runs once the host sent it a reset
	notification (status 15, "sensor app running"), and then sends one of
	its own, which the host acknowledges. A reset notification in any other
	state (seen in status 8, half way through its boot) can make it take the
	whole machine down: none is ever sent then.

	What is published: the accelerometer of the display, as
	/dev/sensor/accelerometer/<n> (see <accelerometer.h>). The sensor is
	powered and read only while somebody reads it.
*/


#include <accelerometer.h>
#include <ACPI.h>
#include <PCI.h>
#include <bus/PCI.h>

#include <AutoDeleter.h>
#include <condition_variable.h>
#include <kdevice_manager.h>
#include <kernel.h>
#include <lock.h>
#include <shutdown_hooks.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define ISH_MODULE_NAME			"drivers/sensor/intel_ish/driver_v1"
#define ISH_DEVICE_MODULE_NAME	"drivers/sensor/intel_ish/device_v1"
#define ACCELEROMETER_BASENAME	"sensor/accelerometer/%d"
#define ACCELEROMETER_GENERATOR	"accelerometer/path_id"

//#define TRACE_INTEL_ISH
#ifdef TRACE_INTEL_ISH
#	define TRACE(x...) dprintf("intel_ish: " x)
#else
#	define TRACE(x...)
#endif
#define INFO(x...) dprintf("intel_ish: " x)


// #pragma mark - hardware


// registers
#define ISH_PIMR				0x08	// interrupt mask
#define ISH_PISR				0x0c	// interrupt status
#define ISH_FWSTS				0x34	// firmware status
#define ISH_HOST_COMM			0x38
#define ISH_H2I_DOORBELL		0x48
#define ISH_I2H_DOORBELL		0x54
#define ISH_I2H_MESSAGE			0x60
#define ISH_H2I_MESSAGE			0xe0
#define ISH_RMP2				0x368	// DMA enable

#define PIMR_INT_ENABLE			(1 << 0)
#define PIMR_BUSY_CLEAR_MASK	(1 << 8)
#define HOST_COMM_READY			(1 << 7)
#define FWSTS_ILUP				(1 << 0)
#define FWSTS_ISHTP_READY		(1 << 1)
#define FWSTS_STATE(status)		(((status) >> 12) & 0xf)
#define FW_STATE_WAIT_FOR_HOST	4

#define DOORBELL_BUSY			(1u << 31)
#define DOORBELL_LENGTH(d)		((d) & 0x3ff)
#define DOORBELL_PROTOCOL(d)	(((d) >> 10) & 0xf)
#define DOORBELL_MNG_COMMAND(d)	(((d) >> 16) & 0xf)

#define PROTOCOL_ISHTP			1
#define PROTOCOL_MNG			3

#define MNG_RX_COMPLETE			2
#define MNG_RESET_NOTIFY		3
#define MNG_RESET_NOTIFY_ACK	4
#define MNG_SYNC_FW_CLOCK		5

#define IPC_PAYLOAD_SIZE		128
#define ISHTP_FRAGMENT_SIZE		(IPC_PAYLOAD_SIZE - 4)

// HBM, the bus messages (ISHTP address 0)
#define HBM_START				0x01
#define HBM_ENUMERATE			0x04
#define HBM_PROPERTIES			0x05
#define HBM_CONNECT				0x06
#define HBM_DISCONNECT			0x07
#define HBM_FLOW_CONTROL		0x08
#define HBM_RESPONSE			0x80

// the HID client
#define HOSTIF_GET_REPORT_DESCRIPTOR	1
#define HOSTIF_GET_FEATURE_REPORT		2
#define HOSTIF_SET_FEATURE_REPORT		3
#define HOSTIF_GET_INPUT_REPORT			4
#define HOSTIF_PUBLISH_INPUT_REPORT		5
#define HOSTIF_PUBLISH_INPUT_REPORT_LIST	6
#define HOSTIF_DM_ENUM_DEVICES			33
#define HOSTIF_RESPONSE					0x80

struct hostif_header {
	uint8	command;
	uint8	device_id;
	uint8	status;
	uint8	flags;
	uint16	size;
} _PACKED;

struct hostif_device_info {
	uint32	id;
	uint8	device_class;
	uint16	product;
	uint16	vendor;
} _PACKED;

static const uint8 kHidClientGuid[16] = {
	0x58, 0xcd, 0xae, 0x33, 0x79, 0xb6, 0x54, 0x4e,
	0x9b, 0xd9, 0xa0, 0x4d, 0x34, 0xf0, 0xc2, 0x26
};

static const uint8 kHostAddress = 1;

// The ISHs of these PCHs come up the same way (Linux' "BXT" style
// registers) and carry their firmware in the flash: Linux' newer ones (Meteor
// Lake on) are loaded by the host, and Cherry Trail's differ.
static const uint16 kDeviceIds[] = {
	0x9d35,		// Sunrise Point-LP
	0xa135,		// Sunrise Point-H
	0x9dfc,		// Cannon Point-LP
	0x02fc,		// Comet Lake-LP
	0x06fc,		// Comet Lake-H
	0xa0fc,		// Tiger Lake-LP
	0x43fc,		// Tiger Lake-H
	0x4bb3,		// Elkhart Lake
	0x51fc,		// Alder Lake-P
	0x54fc,		// Alder Lake-N
	0x7af8,		// Alder Lake-S
	0x7a78,		// Raptor Lake-S
};

#define RX_RING_SIZE			256
#define MAX_HID_DEVICES			8
#define MAX_CLIENT_MESSAGE		8192

// the accelerometer is turned off once nobody read it for this long
static const bigtime_t kIdlePowerOff = 4000000;
// how old a sample may be to be handed out as it is
static const bigtime_t kSampleMaxAge = 120000;


// #pragma mark - HID sensor descriptors


#define SENSOR_PAGE					0x20
#define SENSOR_ACCELEROMETER_3D		0x73
#define USAGE_REPORTING_STATE		0x316
#define USAGE_POWER_STATE			0x319
#define USAGE_REPORT_INTERVAL		0x30e
#define USAGE_SENSOR_STATE			0x201
#define USAGE_ACCEL_X				0x453
#define USAGE_ACCEL_Y				0x454
#define USAGE_ACCEL_Z				0x455
#define SELECT_REPORTING_NONE		0x840
#define SELECT_REPORTING_ALL		0x841
#define SELECT_POWER_D0				0x851
#define SELECT_POWER_D4				0x855

struct sensor_field {
	bool	found;
	uint32	bit_offset;		// from the start of the report, its ID included
	uint32	bit_size;
	int32	logical_minimum;
	int8	exponent;
	uint16	selectors[8];	// an array field's usages, in order
	uint8	selector_count;
};

struct accelerometer_layout {
	bool			found;
	uint8			device_index;
	uint8			report_id;
	uint32			feature_bits;
	uint32			input_bits;
	sensor_field	reporting_state;
	sensor_field	power_state;
	sensor_field	report_interval;
	sensor_field	axis[3];
};


/*!	Finds the 3D accelerometer of a sensor hub's report descriptor, and where
	its fields are. Just enough of the HID descriptor language for the sensor
	collections the ISH describes.
*/
static bool
parse_sensor_descriptor(const uint8* data, size_t length,
	accelerometer_layout& layout)
{
	struct globals {
		uint16	usage_page;
		int32	logical_minimum;
		uint32	report_size;
		uint32	report_count;
		uint8	report_id;
		int8	exponent;
	} global = {}, stack[4];
	int stackDepth = 0;

	uint32 usages[64];
	uint32 usageCount = 0;

	// the depth of the accelerometer's collection we are in (0: none; it is
	// in the application collection of the sensors, 0x200001), and the
	// logical collection's usage (array fields)
	int depth = 0;
	int sensorDepth = 0;
	uint32 logicalUsage = 0;

	// bit positions, per report type (input, output, feature) and ID
	uint32* positions = (uint32*)calloc(3 * 256, sizeof(uint32));
	if (positions == NULL)
		return false;
	MemoryDeleter positionsDeleter(positions);

	memset(&layout, 0, sizeof(layout));

	size_t i = 0;
	while (i < length) {
		uint8 prefix = data[i];
		if (prefix == 0xfe) {
			// long item: skip
			if (i + 2 >= length)
				break;
			i += 3 + data[i + 1];
			continue;
		}
		uint32 size = prefix & 3;
		if (size == 3)
			size = 4;
		uint32 type = (prefix >> 2) & 3;
		uint32 tag = prefix >> 4;
		if (i + 1 + size > length)
			break;
		uint32 value = 0;
		for (uint32 b = 0; b < size; b++)
			value |= (uint32)data[i + 1 + b] << (8 * b);
		int32 signedValue = (int32)value;
		if (size == 1)
			signedValue = (int8)value;
		else if (size == 2)
			signedValue = (int16)value;
		i += 1 + size;

		if (type == 1) {
			// global
			switch (tag) {
				case 0: global.usage_page = value; break;
				case 1: global.logical_minimum = signedValue; break;
				case 5:
					global.exponent = (value & 0x8) != 0
						? (int8)(value & 0xf) - 16 : (int8)(value & 0xf);
					break;
				case 7: global.report_size = value; break;
				case 8: global.report_id = value; break;
				case 9: global.report_count = value; break;
				case 10:
					if (stackDepth < 4)
						stack[stackDepth++] = global;
					break;
				case 11:
					if (stackDepth > 0)
						global = stack[--stackDepth];
					break;
			}
			continue;
		}
		if (type == 2) {
			// local: usages (minimum/maximum ranges are not used here)
			if (tag == 0 && usageCount < B_COUNT_OF(usages)) {
				usages[usageCount++] = size == 4
					? value : ((uint32)global.usage_page << 16) | value;
			}
			continue;
		}
		if (type != 0)
			continue;

		// main
		switch (tag) {
			case 10:	// collection
			{
				uint32 usage = usageCount > 0 ? usages[0] : 0;
				depth++;
				if (sensorDepth == 0 && !layout.found && usage
						== (((uint32)SENSOR_PAGE << 16)
							| SENSOR_ACCELEROMETER_3D)) {
					sensorDepth = depth;
				}
				if (value == 2)	// logical
					logicalUsage = usage;
				break;
			}
			case 12:	// end collection
				if (depth == sensorDepth)
					sensorDepth = 0;
				if (depth > 0)
					depth--;
				logicalUsage = 0;
				break;
			case 8:		// input
			case 9:		// output
			case 11:	// feature
			{
				int kind = tag == 8 ? 0 : tag == 9 ? 1 : 2;
				uint32& position = positions[kind * 256 + global.report_id];
				uint32 start = position + (global.report_id != 0 ? 8 : 0);
				bool isArray = (value & 2) == 0;
				bool isConstant = (value & 1) != 0;
				bool isAccelerometer = sensorDepth != 0;

				if (isAccelerometer && !isConstant) {
					layout.found = true;
					layout.report_id = global.report_id;
					for (uint32 n = 0; n < global.report_count; n++) {
						uint32 usage;
						if (isArray)
							usage = logicalUsage;
						else if (usageCount == 0)
							continue;
						else
							usage = usages[min_c(n, usageCount - 1)];
						if ((usage >> 16) != SENSOR_PAGE)
							continue;

						sensor_field* field = NULL;
						switch (usage & 0xffff) {
							case USAGE_REPORTING_STATE:
								if (kind == 2)
									field = &layout.reporting_state;
								break;
							case USAGE_POWER_STATE:
								if (kind == 2)
									field = &layout.power_state;
								break;
							case USAGE_REPORT_INTERVAL:
								if (kind == 2)
									field = &layout.report_interval;
								break;
							case USAGE_ACCEL_X:
							case USAGE_ACCEL_Y:
							case USAGE_ACCEL_Z:
								if (kind == 0)
									field = &layout.axis[(usage & 0xffff)
										- USAGE_ACCEL_X];
								break;
						}
						if (field == NULL || field->found)
							continue;
						field->found = true;
						field->bit_offset = start + n * global.report_size;
						field->bit_size = global.report_size;
						field->logical_minimum = global.logical_minimum;
						field->exponent = global.exponent;
						if (isArray) {
							for (uint32 u = 0; u < usageCount
									&& u < B_COUNT_OF(field->selectors); u++) {
								field->selectors[u] = usages[u] & 0xffff;
							}
							field->selector_count = min_c(usageCount,
								B_COUNT_OF(field->selectors));
						}
					}
				}
				position += global.report_size * global.report_count;
				break;
			}
		}
		usageCount = 0;
	}

	if (layout.found) {
		layout.input_bits = positions[0 * 256 + layout.report_id]
			+ (layout.report_id != 0 ? 8 : 0);
		layout.feature_bits = positions[2 * 256 + layout.report_id]
			+ (layout.report_id != 0 ? 8 : 0);
	}
	return layout.found && layout.axis[0].found && layout.axis[1].found
		&& layout.axis[2].found;
}


static uint32
get_bits(const uint8* report, size_t length, uint32 offset, uint32 size)
{
	uint32 value = 0;
	for (uint32 bit = 0; bit < size && bit < 32; bit++) {
		uint32 position = offset + bit;
		if (position / 8 >= length)
			break;
		if ((report[position / 8] >> (position % 8)) & 1)
			value |= 1u << bit;
	}
	return value;
}


static void
set_bits(uint8* report, size_t length, uint32 offset, uint32 size,
	uint32 value)
{
	for (uint32 bit = 0; bit < size && bit < 32; bit++) {
		uint32 position = offset + bit;
		if (position / 8 >= length)
			break;
		if ((value >> bit) & 1)
			report[position / 8] |= 1 << (position % 8);
		else
			report[position / 8] &= ~(1 << (position % 8));
	}
}


/*!	The value of an array field that selects the given usage. */
static bool
selector_value(const sensor_field& field, uint16 usage, uint32& value)
{
	for (uint8 i = 0; i < field.selector_count; i++) {
		if (field.selectors[i] == usage) {
			value = field.logical_minimum + i;
			return true;
		}
	}
	return false;
}


/*!	An axis in thousandths of the standard gravity (mg). */
static int32
axis_milli_g(const sensor_field& field, const uint8* report, size_t length)
{
	int64 value = (int32)get_bits(report, length, field.bit_offset,
		field.bit_size);
	if (field.bit_size < 32 && (value & (1ll << (field.bit_size - 1))) != 0)
		value -= 1ll << field.bit_size;

	// value * 10^exponent g, in mg
	int exponent = field.exponent + 3;
	for (; exponent > 0; exponent--)
		value *= 10;
	for (; exponent < 0; exponent++)
		value /= 10;
	return (int32)value;
}


// #pragma mark - the device


struct ipc_message {
	uint32	doorbell;
	uint32	data[IPC_PAYLOAD_SIZE / 4];
};

struct ish_device {
	device_node*			node;
	pci_device_module_info*	pci;
	pci_device*				pci_cookie;
	area_id					registers_area;
	volatile uint8*			registers;
	uint8					irq;
	bool					irq_installed;
	bool					shutdown_hook;

	// messages the interrupt handler took from the firmware
	spinlock				rx_lock;
	ipc_message				rx[RX_RING_SIZE];
	uint32					rx_head;
	uint32					rx_count;
	uint32					rx_dropped;
	sem_id					rx_sem;

	thread_id				worker;
	bool					quit;

	// The worker owns the link, except during the system sleep notifications.
	mutex					link_lock;
	bool					supports_standby;
	bool					in_standby;
	bool					reset_acked;
	int32					resets_sent;	// since the link was last up
	bool					link_up;
	uint8					hid_client;
	int32					credits;
	uint8*					client_message;
	size_t					client_length;
	bool					client_complete;
	uint8*					response;	// the last HID response
	size_t					response_length;

	uint8					hid_device_count;
	hostif_device_info		hid_devices[MAX_HID_DEVICES];
	accelerometer_layout	accelerometer;
	size_t					feature_length;

	// the accelerometer, for its readers
	mutex					lock;
	ConditionVariable		sample_condition;
	bool					published;
	char					path[B_DEV_NAME_LENGTH];
	bool					sensor_on;
	bigtime_t				wanted;		// last time a reader asked
	bigtime_t				sample_time;
	int32					sample[3];	// mg, in <accelerometer.h>'s axes
	uint32					sample_generation;
};

struct ish_cookie {
	ish_device*				device;
};


static device_manager_info* sDeviceManager;


static inline uint32
read_reg(ish_device* device, uint32 offset)
{
	return *(volatile uint32*)(device->registers + offset);
}


static inline void
write_reg(ish_device* device, uint32 offset, uint32 value)
{
	*(volatile uint32*)(device->registers + offset) = value;
}


static int32
ish_interrupt(void* data)
{
	ish_device* device = (ish_device*)data;

	uint32 status = read_reg(device, ISH_PISR);
	if (status == 0 || status == 0xffffffff)
		return B_UNHANDLED_INTERRUPT;
	write_reg(device, ISH_PISR, status);

	uint32 doorbell = read_reg(device, ISH_I2H_DOORBELL);
	if ((doorbell & DOORBELL_BUSY) == 0)
		return B_HANDLED_INTERRUPT;

	SpinLocker locker(device->rx_lock);
	if (device->rx_count < RX_RING_SIZE) {
		ipc_message& message = device->rx[(device->rx_head
			+ device->rx_count) % RX_RING_SIZE];
		message.doorbell = doorbell;
		uint32 length = min_c(DOORBELL_LENGTH(doorbell),
			(uint32)IPC_PAYLOAD_SIZE);
		for (uint32 i = 0; i < (length + 3) / 4; i++)
			message.data[i] = read_reg(device, ISH_I2H_MESSAGE + i * 4);
		device->rx_count++;
	} else
		device->rx_dropped++;
	locker.Unlock();

	write_reg(device, ISH_I2H_DOORBELL, 0);
	read_reg(device, ISH_FWSTS);

	release_sem_etc(device->rx_sem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


// #pragma mark - sending


static status_t
send_ipc(ish_device* device, uint32 doorbell, const void* data,
	size_t length)
{
	bigtime_t until = system_time() + 1000000;
	while ((read_reg(device, ISH_H2I_DOORBELL) & DOORBELL_BUSY) != 0) {
		if (system_time() > until) {
			INFO("the firmware does not take messages (doorbell %#" B_PRIx32
				")\n", read_reg(device, ISH_H2I_DOORBELL));
			return B_TIMED_OUT;
		}
		snooze(50);
	}

	uint32 words[IPC_PAYLOAD_SIZE / 4] = {};
	memcpy(words, data, min_c(length, sizeof(words)));
	for (size_t i = 0; i < (length + 3) / 4; i++)
		write_reg(device, ISH_H2I_MESSAGE + i * 4, words[i]);
	write_reg(device, ISH_H2I_DOORBELL, doorbell);
	read_reg(device, ISH_FWSTS);
	return B_OK;
}


static status_t
send_management(ish_device* device, uint32 command, const void* data,
	size_t length)
{
	return send_ipc(device, DOORBELL_BUSY | (PROTOCOL_MNG << 10)
		| (command << 16) | length, data, length);
}


static status_t
send_ishtp(ish_device* device, uint8 fwAddress, uint8 hostAddress,
	const void* data, size_t length)
{
	const uint8* bytes = (const uint8*)data;
	size_t offset = 0;
	do {
		size_t chunk = min_c(length - offset, (size_t)ISHTP_FRAGMENT_SIZE);
		bool last = offset + chunk == length;
		uint8 message[IPC_PAYLOAD_SIZE];
		uint32 header = fwAddress | ((uint32)hostAddress << 8)
			| ((uint32)chunk << 16) | (last ? 1u << 31 : 0);
		memcpy(message, &header, 4);
		memcpy(message + 4, bytes + offset, chunk);
		status_t status = send_ipc(device, DOORBELL_BUSY
			| (PROTOCOL_ISHTP << 10) | (chunk + 4), message, chunk + 4);
		if (status != B_OK)
			return status;
		offset += chunk;
	} while (offset < length);
	return B_OK;
}


static status_t
send_hbm(ish_device* device, const void* data, size_t length)
{
	return send_ishtp(device, 0, 0, data, length);
}


static status_t
give_credit(ish_device* device)
{
	uint8 message[8] = { HBM_FLOW_CONTROL, device->hid_client, kHostAddress };
	return send_hbm(device, message, sizeof(message));
}


// #pragma mark - receiving


enum {
	GOT_NOTHING = 0,
	GOT_HBM,			// in hbm
	GOT_CLIENT,			// device->client_message is complete
	GOT_OTHER
};


static void handle_client_message(ish_device* device);


/*!	Takes one message from the interrupt handler, waiting at most timeout.
	A management message is dealt with here, an HBM message is copied to
	hbm, a client message is put together. Only the idle wait between
	transactions may drop the link lock. A reply is part of its request.
*/
static int
receive(ish_device* device, bigtime_t timeout, uint8* hbm, size_t& hbmLength,
	MutexLocker* idleLocker = NULL)
{
	if (idleLocker != NULL)
		idleLocker->Unlock();
	status_t status = acquire_sem_etc(device->rx_sem, 1, B_RELATIVE_TIMEOUT,
		timeout);
	if (idleLocker != NULL)
		idleLocker->Lock();
	if (status != B_OK)
		return GOT_NOTHING;

	ipc_message message;
	{
		InterruptsSpinLocker locker(device->rx_lock);
		if (device->rx_count == 0)
			return GOT_NOTHING;
		message = device->rx[device->rx_head];
		device->rx_head = (device->rx_head + 1) % RX_RING_SIZE;
		device->rx_count--;
	}

	uint32 doorbell = message.doorbell;
	uint32 length = min_c(DOORBELL_LENGTH(doorbell), (uint32)IPC_PAYLOAD_SIZE);

	if (DOORBELL_PROTOCOL(doorbell) == PROTOCOL_MNG) {
		switch (DOORBELL_MNG_COMMAND(doorbell)) {
			case MNG_RESET_NOTIFY:
			{
				// the firmware (re)started: acknowledge, with its ID
				uint32 resetId = message.data[0] & 0xffff;
				write_reg(device, ISH_HOST_COMM,
					read_reg(device, ISH_HOST_COMM) | HOST_COMM_READY);
				send_management(device, MNG_RESET_NOTIFY_ACK, &resetId, 4);
				TRACE("firmware reset notification %" B_PRIu32 "\n", resetId);
				device->reset_acked = true;
				if (device->link_up) {
					INFO("the firmware restarted\n");
					device->link_up = false;
				}
				break;
			}
			case MNG_RESET_NOTIFY_ACK:
				device->reset_acked = true;
				break;
		}
		return GOT_OTHER;
	}

	if (DOORBELL_PROTOCOL(doorbell) != PROTOCOL_ISHTP || length < 4)
		return GOT_OTHER;

	uint32 header = message.data[0];
	uint8 fwAddress = header & 0xff;
	uint8 hostAddress = (header >> 8) & 0xff;
	uint32 dataLength = min_c((header >> 16) & 0x1ff, length - 4);
	bool complete = (header >> 31) != 0;
	const uint8* payload = (const uint8*)&message.data[1];

	if (fwAddress == 0 && hostAddress == 0) {
		memcpy(hbm, payload, dataLength);
		hbmLength = dataLength;
		if (dataLength > 0 && hbm[0] == HBM_FLOW_CONTROL) {
			if (hbm[1] == device->hid_client && hbm[2] == kHostAddress)
				device->credits++;
			return GOT_OTHER;
		}
		return GOT_HBM;
	}

	if (hostAddress != kHostAddress || fwAddress != device->hid_client)
		return GOT_OTHER;

	if (device->client_complete) {
		device->client_length = 0;
		device->client_complete = false;
	}
	if (device->client_length + dataLength <= MAX_CLIENT_MESSAGE) {
		memcpy(device->client_message + device->client_length, payload,
			dataLength);
		device->client_length += dataLength;
	}
	if (!complete)
		return GOT_OTHER;

	device->client_complete = true;
	// one credit for the next one
	give_credit(device);
	handle_client_message(device);
	return GOT_CLIENT;
}


/*!	Waits for an HBM message with the given command. */
static status_t
wait_for_hbm(ish_device* device, uint8 command, uint8* hbm, size_t& length,
	bigtime_t timeout = 2000000)
{
	bigtime_t until = system_time() + timeout;
	while (system_time() < until) {
		if (receive(device, until - system_time(), hbm, length) == GOT_HBM
			&& length > 0 && hbm[0] == command) {
			return B_OK;
		}
	}
	return B_TIMED_OUT;
}


// #pragma mark - the HID client


static void
handle_input_report(ish_device* device, const uint8* report, size_t length)
{
	accelerometer_layout& layout = device->accelerometer;
	if (!layout.found || length == 0 || report[0] != layout.report_id)
		return;
	if (length * 8 < layout.input_bits)
		return;

	// The HID sensor usages measure the acceleration of gravity (a screen
	// held upright reads -1 g on Y); <accelerometer.h> wants the force that
	// holds it (+1000 mg on Y).
	int32 sample[3];
	for (int i = 0; i < 3; i++)
		sample[i] = -axis_milli_g(layout.axis[i], report, length);

	MutexLocker locker(device->lock);
	memcpy(device->sample, sample, sizeof(sample));
	device->sample_time = system_time();
	device->sample_generation++;
	device->sample_condition.NotifyAll();
}


static void
handle_client_message(ish_device* device)
{
	const uint8* data = device->client_message;
	size_t length = device->client_length;
	size_t position = 0;

	// one ISHTP message may carry several
	while (position + sizeof(hostif_header) <= length) {
		const hostif_header* header = (const hostif_header*)(data + position);
		size_t payloadLength = min_c((size_t)header->size,
			length - position - sizeof(hostif_header));
		const uint8* payload = data + position + sizeof(hostif_header);
		uint8 command = header->command & ~HOSTIF_RESPONSE;

		if (command == HOSTIF_PUBLISH_INPUT_REPORT) {
			if (header->device_id
					== device->hid_devices[device->accelerometer.device_index]
						.id) {
				handle_input_report(device, payload, payloadLength);
			}
		} else if (command == HOSTIF_PUBLISH_INPUT_REPORT_LIST) {
			// total size (2), count (1), flags (1), then the reports, each
			// a size (2) and a message
			if (payloadLength >= 4) {
				uint8 count = payload[2];
				size_t offset = 4;
				for (uint8 i = 0; i < count && offset + 2
						+ sizeof(hostif_header) <= payloadLength; i++) {
					uint16 size = payload[offset] | (payload[offset + 1] << 8);
					const hostif_header* report
						= (const hostif_header*)(payload + offset + 2);
					if (size < sizeof(hostif_header)
						|| offset + 2 + size > payloadLength) {
						break;
					}
					if (report->device_id == device->hid_devices[
							device->accelerometer.device_index].id) {
						handle_input_report(device, (const uint8*)(report + 1),
							size - sizeof(hostif_header));
					}
					offset += 2 + size;
				}
			}
		} else if ((header->command & HOSTIF_RESPONSE) != 0) {
			// the answer to a request; requests are made one at a time
			size_t size = sizeof(hostif_header) + payloadLength;
			memcpy(device->response, header, size);
			device->response_length = size;
		}

		position += sizeof(hostif_header) + header->size;
		if (header->size == 0 && command != HOSTIF_DM_ENUM_DEVICES)
			break;
	}
}


/*!	Sends a request to the HID client and waits for its answer, which is
	then in device->response. Input reports that come meanwhile are taken.
*/
static status_t
hid_request(ish_device* device, uint8 command, uint8 deviceId,
	const void* data = NULL, size_t length = 0, bigtime_t timeout = 2000000)
{
	uint8 message[sizeof(hostif_header) + 512];
	if (length > 512)
		return B_BAD_VALUE;
	hostif_header* header = (hostif_header*)message;
	memset(header, 0, sizeof(*header));
	header->command = command;
	header->device_id = deviceId;
	header->size = length;
	if (data != NULL)
		memcpy(message + sizeof(hostif_header), data, length);

	bigtime_t until = system_time() + timeout;
	uint8 hbm[IPC_PAYLOAD_SIZE];
	size_t hbmLength;
	while (device->credits == 0) {
		if (system_time() > until)
			return B_TIMED_OUT;
		receive(device, until - system_time(), hbm, hbmLength);
	}
	device->credits--;

	device->response_length = 0;
	status_t status = send_ishtp(device, device->hid_client, kHostAddress,
		message, sizeof(hostif_header) + length);
	if (status != B_OK)
		return status;

	while (system_time() < until) {
		receive(device, until - system_time(), hbm, hbmLength);
		if (device->response_length >= sizeof(hostif_header)) {
			hostif_header* response = (hostif_header*)device->response;
			if ((response->command & ~HOSTIF_RESPONSE) == command)
				return response->status == 0 ? B_OK : B_ERROR;
			device->response_length = 0;
		}
		if (!device->link_up && command != HOSTIF_DM_ENUM_DEVICES
			&& command != HOSTIF_GET_REPORT_DESCRIPTOR
			&& command != HOSTIF_GET_FEATURE_REPORT) {
			return B_DEV_NOT_READY;
		}
	}
	return B_TIMED_OUT;
}


// #pragma mark - bringing it up


static status_t
start_firmware(ish_device* device)
{
	uint32 status = read_reg(device, ISH_FWSTS);
	TRACE("firmware status %#" B_PRIx32 "\n", status);

	if ((status & (FWSTS_ILUP | FWSTS_ISHTP_READY))
			== (FWSTS_ILUP | FWSTS_ISHTP_READY)) {
		// running already (started before, and not reset since)
		write_reg(device, ISH_HOST_COMM,
			read_reg(device, ISH_HOST_COMM) | HOST_COMM_READY);
		write_reg(device, ISH_PIMR, (read_reg(device, ISH_PIMR)
			| PIMR_INT_ENABLE) & ~PIMR_BUSY_CLEAR_MASK);
		return B_OK;
	}

	if (device->resets_sent >= 2) {
		INFO("the firmware does not start (status %#" B_PRIx32 "): given "
			"up\n", status);
		return B_DEV_NOT_READY;
	}
	if (device->resets_sent == 1) {
		// The first reset notification did not start it: power the function
		// off and on first, as Linux' _ish_hw_reset()
		INFO("resetting the sensor hub (status %#" B_PRIx32 ")\n", status);
		write_reg(device, ISH_RMP2, 0);
		device->pci->suspend_device(device->pci_cookie, PCI_pm_state_d3);
		snooze(10000);
		device->pci->resume_device(device->pci_cookie);
		snooze(10000);
		status = read_reg(device, ISH_FWSTS);
	}

	// It starts once the host is there, from "waiting for the host" only:
	// a reset notification while it is half way through its boot can take
	// the machine down. Give a boot already going on some time.
	bigtime_t until = system_time() + 5000000;
	while (FWSTS_STATE(status) != FW_STATE_WAIT_FOR_HOST) {
		if ((status & (FWSTS_ILUP | FWSTS_ISHTP_READY))
				== (FWSTS_ILUP | FWSTS_ISHTP_READY)) {
			return start_firmware(device);
		}
		if (system_time() > until) {
			INFO("the firmware is neither waiting for the host nor running "
				"(status %#" B_PRIx32 "): left alone\n", status);
			return B_DEV_NOT_READY;
		}
		snooze(50000);
		status = read_reg(device, ISH_FWSTS);
	}

	// as Linux' ish_hw_start(): host ready, interrupts, DMA, reset
	write_reg(device, ISH_HOST_COMM,
		read_reg(device, ISH_HOST_COMM) | HOST_COMM_READY);
	write_reg(device, ISH_PIMR, (read_reg(device, ISH_PIMR) | PIMR_INT_ENABLE)
		& ~PIMR_BUSY_CLEAR_MASK);
	write_reg(device, ISH_RMP2, 1);
	write_reg(device, ISH_I2H_DOORBELL, 0);
	read_reg(device, ISH_FWSTS);

	device->reset_acked = false;
	device->resets_sent++;
	uint32 reset = 1;
	status_t result = send_management(device, MNG_RESET_NOTIFY, &reset, 4);
	if (result != B_OK)
		return result;

	// The firmware boots, then sends a reset notification of its own,
	// acknowledged by receive().
	uint8 hbm[IPC_PAYLOAD_SIZE];
	size_t hbmLength;
	until = system_time() + 10000000;
	while (system_time() < until) {
		receive(device, 100000, hbm, hbmLength);
		uint32 now = read_reg(device, ISH_FWSTS);
		if (device->reset_acked && (now & (FWSTS_ILUP | FWSTS_ISHTP_READY))
				== (FWSTS_ILUP | FWSTS_ISHTP_READY)) {
			// Linux leaves it 300 ms more
			bigtime_t settle = system_time() + 300000;
			while (system_time() < settle)
				receive(device, settle - system_time(), hbm, hbmLength);
			return B_OK;
		}
	}
	INFO("the firmware did not start (status %#" B_PRIx32 ")\n",
		read_reg(device, ISH_FWSTS));
	return B_TIMED_OUT;
}


static status_t
start_link(ish_device* device)
{
	uint8 hbm[IPC_PAYLOAD_SIZE];
	size_t length;

	// HBM start, version 1.0
	uint8 start[4] = { HBM_START, 0, 0, 1 };
	status_t status = send_hbm(device, start, sizeof(start));
	if (status == B_OK) {
		status = wait_for_hbm(device, HBM_START | HBM_RESPONSE, hbm,
			length);
	}
	if (status != B_OK || length < 2 || hbm[1] == 0) {
		INFO("the firmware's bus did not start\n");
		return B_ERROR;
	}

	// the firmware's clock (not needed for anything here, but Linux does)
	struct {
		uint64	primary;
		uint8	primary_source;
		uint8	secondary_source;
		uint16	reserved;
		uint64	secondary;
	} _PACKED clock = { (uint64)system_time(), 1, 0, 0,
		(uint64)real_time_clock_usecs() };
	send_management(device, MNG_SYNC_FW_CLOCK, &clock, sizeof(clock));

	// the clients, for the HID one
	uint8 enumerate[4] = { HBM_ENUMERATE };
	if (send_hbm(device, enumerate, sizeof(enumerate)) != B_OK
		|| wait_for_hbm(device, HBM_ENUMERATE | HBM_RESPONSE, hbm, length)
			!= B_OK
		|| length < 36) {
		INFO("no list of firmware clients\n");
		return B_ERROR;
	}
	uint8 map[32];
	memcpy(map, hbm + 4, sizeof(map));

	device->hid_client = 0;
	for (int client = 1; client < 256; client++) {
		if ((map[client / 8] & (1 << (client % 8))) == 0)
			continue;
		uint8 properties[4] = { HBM_PROPERTIES, (uint8)client };
		if (send_hbm(device, properties, sizeof(properties)) != B_OK
			|| wait_for_hbm(device, HBM_PROPERTIES | HBM_RESPONSE, hbm,
				length) != B_OK
			|| length < 20 || hbm[2] != 0) {
			continue;
		}
		if (memcmp(hbm + 4, kHidClientGuid, 16) == 0) {
			device->hid_client = client;
			break;
		}
	}
	if (device->hid_client == 0) {
		INFO("the firmware has no HID client\n");
		return B_ENTRY_NOT_FOUND;
	}

	// connect (after a disconnect, should it still be connected from
	// before)
	for (int attempt = 0; attempt < 2; attempt++) {
		uint8 connect[4] = { HBM_CONNECT, device->hid_client, kHostAddress };
		if (send_hbm(device, connect, sizeof(connect)) != B_OK
			|| wait_for_hbm(device, HBM_CONNECT | HBM_RESPONSE, hbm, length)
				!= B_OK
			|| length < 4) {
			INFO("no answer to connecting the HID client\n");
			return B_ERROR;
		}
		if (hbm[3] == 0)
			break;
		if (attempt == 1) {
			INFO("could not connect the HID client: %u\n", hbm[3]);
			return B_ERROR;
		}
		uint8 disconnect[4] = { HBM_DISCONNECT, device->hid_client,
			kHostAddress };
		send_hbm(device, disconnect, sizeof(disconnect));
		wait_for_hbm(device, HBM_DISCONNECT | HBM_RESPONSE, hbm, length);
	}
	device->credits = 0;
	device->client_length = 0;
	device->client_complete = false;
	give_credit(device);

	// its HID devices
	status = hid_request(device, HOSTIF_DM_ENUM_DEVICES, 0);
	if (status != B_OK
		|| device->response_length < sizeof(hostif_header) + 1) {
		INFO("the HID client lists no devices\n");
		return B_ERROR;
	}
	const uint8* payload = device->response + sizeof(hostif_header);
	size_t payloadLength = device->response_length - sizeof(hostif_header);
	device->hid_device_count = min_c(payload[0], MAX_HID_DEVICES);
	for (uint8 i = 0; i < device->hid_device_count; i++) {
		if (1 + (i + 1) * sizeof(hostif_device_info) > payloadLength) {
			device->hid_device_count = i;
			break;
		}
		memcpy(&device->hid_devices[i],
			payload + 1 + i * sizeof(hostif_device_info),
			sizeof(hostif_device_info));
	}

	// the one with the accelerometer
	device->accelerometer.found = false;
	for (uint8 i = 0; i < device->hid_device_count; i++) {
		uint8 id = device->hid_devices[i].id;
		if (hid_request(device, HOSTIF_GET_REPORT_DESCRIPTOR, id) != B_OK)
			continue;
		accelerometer_layout layout;
		if (parse_sensor_descriptor(device->response + sizeof(hostif_header),
				device->response_length - sizeof(hostif_header), layout)) {
			layout.device_index = i;
			device->accelerometer = layout;
			device->feature_length = (layout.feature_bits + 7) / 8;
			TRACE("accelerometer: device %u, report %u, axes at bits %"
				B_PRIu32 "/%" B_PRIu32 "/%" B_PRIu32 " (exponent %d)\n", id,
				layout.report_id, layout.axis[0].bit_offset,
				layout.axis[1].bit_offset, layout.axis[2].bit_offset,
				layout.axis[0].exponent);
			break;
		}
	}

	device->link_up = true;
	INFO("%u HID devices%s\n", device->hid_device_count,
		device->accelerometer.found ? ", one an accelerometer" : "");
	return B_OK;
}


/*!	Turns the accelerometer on (reporting every event, full power) or off. */
static status_t
set_accelerometer_power(ish_device* device, bool on)
{
	accelerometer_layout& layout = device->accelerometer;
	if (!layout.found || !layout.power_state.found)
		return B_NOT_SUPPORTED;

	uint8 id = device->hid_devices[layout.device_index].id;
	uint8 reportId = layout.report_id;
	status_t status = hid_request(device, HOSTIF_GET_FEATURE_REPORT, id,
		&reportId, 1);
	if (status != B_OK)
		return status;

	size_t length = device->response_length - sizeof(hostif_header);
	uint8 report[512];
	if (length > sizeof(report) || length < device->feature_length)
		return B_BAD_DATA;
	memcpy(report, device->response + sizeof(hostif_header), length);

	uint32 value;
	if (layout.reporting_state.found
		&& selector_value(layout.reporting_state,
			on ? SELECT_REPORTING_ALL : SELECT_REPORTING_NONE, value)) {
		set_bits(report, length, layout.reporting_state.bit_offset,
			layout.reporting_state.bit_size, value);
	}
	if (selector_value(layout.power_state,
			on ? SELECT_POWER_D0 : SELECT_POWER_D4, value)) {
		set_bits(report, length, layout.power_state.bit_offset,
			layout.power_state.bit_size, value);
	}
	if (on && layout.report_interval.found) {
		// as often as the screen's turn wants it
		set_bits(report, length, layout.report_interval.bit_offset,
			layout.report_interval.bit_size, 100);
	}

	status = hid_request(device, HOSTIF_SET_FEATURE_REPORT, id, report,
		length);
	TRACE("accelerometer %s: %s\n", on ? "on" : "off", strerror(status));
	return status;
}


/*!	Asks for the accelerometer's current values (it may not report a change
	by itself while it lies still).
*/
static void
read_accelerometer(ish_device* device)
{
	accelerometer_layout& layout = device->accelerometer;
	uint8 id = device->hid_devices[layout.device_index].id;
	uint8 reportId = layout.report_id;
	if (hid_request(device, HOSTIF_GET_INPUT_REPORT, id, &reportId, 1)
			== B_OK) {
		handle_input_report(device, device->response + sizeof(hostif_header),
			device->response_length - sizeof(hostif_header));
	}
}


static status_t
ish_worker(void* data)
{
	ish_device* device = (ish_device*)data;

	int attempts = 0;
	while (!device->quit) {
		MutexLocker linkLocker(device->link_lock);
		if (!device->link_up) {
			if (attempts >= 3) {
				// given up; wait for the end
				linkLocker.Unlock();
				snooze(1000000);
				continue;
			}
			attempts++;
			if (start_firmware(device) != B_OK || start_link(device) != B_OK) {
				linkLocker.Unlock();
				snooze(1000000);
				continue;
			}
			attempts = 0;
			device->resets_sent = 0;
			device->sensor_on = false;
			// The device manager can be calling our suspend hook.
			linkLocker.Unlock();

			if (device->accelerometer.found && !device->published) {
				int id = sDeviceManager->create_id(ACCELEROMETER_GENERATOR);
				if (id >= 0) {
					snprintf(device->path, sizeof(device->path),
						ACCELEROMETER_BASENAME, id);
					if (sDeviceManager->publish_device(device->node,
							device->path, ISH_DEVICE_MODULE_NAME) == B_OK) {
						device->published = true;
					} else
						sDeviceManager->free_id(ACCELEROMETER_GENERATOR, id);
				}
			}
			continue;
		}

		bigtime_t now = system_time();
		bool wanted = now - device->wanted < kIdlePowerOff;
		if (wanted && !device->sensor_on) {
			if (set_accelerometer_power(device, true) == B_OK)
				device->sensor_on = true;
		} else if (!wanted && device->sensor_on) {
			set_accelerometer_power(device, false);
			device->sensor_on = false;
		}

		if (wanted && now - device->sample_time > kSampleMaxAge / 2)
			read_accelerometer(device);

		uint8 hbm[IPC_PAYLOAD_SIZE];
		size_t length;
		receive(device, wanted ? 50000 : 1000000, hbm, length, &linkLocker);
	}
	return B_OK;
}


// #pragma mark - device module API


static status_t
ish_init_device(void* driverCookie, void** cookie)
{
	*cookie = driverCookie;
	return B_OK;
}


static void
ish_uninit_device(void* cookie)
{
}


static status_t
ish_open(void* _device, const char* path, int flags, void** _cookie)
{
	ish_cookie* cookie = new(std::nothrow) ish_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	cookie->device = (ish_device*)_device;
	*_cookie = cookie;
	return B_OK;
}


static status_t
ish_close(void* cookie)
{
	return B_OK;
}


static status_t
ish_free(void* cookie)
{
	delete (ish_cookie*)cookie;
	return B_OK;
}


static status_t
get_sample(ish_device* device, accelerometer_sample& sample)
{
	MutexLocker locker(device->lock);
	device->wanted = system_time();

	if (system_time() - device->sample_time > kSampleMaxAge) {
		// wake the worker up, and wait for what it reads
		release_sem_etc(device->rx_sem, 1, 0);
		uint32 generation = device->sample_generation;
		bigtime_t until = system_time() + 1500000;
		while (device->sample_generation == generation) {
			ConditionVariableEntry entry;
			device->sample_condition.Add(&entry);
			locker.Unlock();
			status_t status = entry.Wait(B_ABSOLUTE_TIMEOUT
				| B_CAN_INTERRUPT, until);
			locker.Lock();
			if (status != B_OK && device->sample_generation == generation)
				return status == B_TIMED_OUT ? B_DEV_NOT_READY : status;
		}
	}

	memset(&sample, 0, sizeof(sample));
	sample.time = device->sample_time;
	sample.x = device->sample[0];
	sample.y = device->sample[1];
	sample.z = device->sample[2];
	return B_OK;
}


static status_t
ish_read(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	ish_cookie* cookie = (ish_cookie*)_cookie;
	if (position != 0) {
		*_length = 0;
		return B_OK;
	}

	accelerometer_sample sample;
	status_t status = get_sample(cookie->device, sample);
	if (status != B_OK) {
		*_length = 0;
		return status;
	}

	char line[64];
	snprintf(line, sizeof(line), "%" B_PRId32 " %" B_PRId32 " %" B_PRId32 "\n",
		sample.x, sample.y, sample.z);
	size_t length = min_c(strlen(line), *_length);
	if (user_memcpy(buffer, line, length) != B_OK) {
		*_length = 0;
		return B_BAD_ADDRESS;
	}
	*_length = length;
	return B_OK;
}


static status_t
ish_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
ish_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	ish_cookie* cookie = (ish_cookie*)_cookie;
	ish_device* device = cookie->device;

	switch (op) {
		case ACCELEROMETER_GET_INFO:
		{
			accelerometer_info info;
			memset(&info, 0, sizeof(info));
			info.version = ACCELEROMETER_API_VERSION;
			// A tablet's sensor hub reports the screen's: Windows wants the
			// accelerometer in the display's axes.
			info.location = ACCELEROMETER_LOCATION_DISPLAY;
			strlcpy(info.name, "Intel ISH accelerometer", sizeof(info.name));
			info.range = 0;
			info.resolution = 1000;
			return user_memcpy(buffer, &info, sizeof(info));
		}

		case ACCELEROMETER_GET_SAMPLE:
		{
			accelerometer_sample sample;
			status_t status = get_sample(device, sample);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &sample, sizeof(sample));
		}
	}

	return B_DEV_INVALID_IOCTL;
}


// #pragma mark - driver module API


static float
ish_support(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK
		|| strcmp(bus, "pci") != 0) {
		return 0.0f;
	}

	uint16 vendor, deviceId;
	if (sDeviceManager->get_attr_uint16(parent, B_DEVICE_VENDOR_ID, &vendor,
			false) != B_OK
		|| sDeviceManager->get_attr_uint16(parent, B_DEVICE_ID, &deviceId,
			false) != B_OK
		|| vendor != 0x8086) {
		return 0.0f;
	}

	for (size_t i = 0; i < B_COUNT_OF(kDeviceIds); i++) {
		if (deviceId == kDeviceIds[i])
			return 0.8f;
	}
	return 0.0f;
}


static status_t
ish_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Intel Integrated Sensor Hub" }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, ISH_MODULE_NAME, attrs, NULL,
		NULL);
}


/*!	Before a reboot or a power off: the firmware is told the host is gone
	and may no longer interrupt it or reach its memory. Left talking to the
	host, the sensor hub was seen to keep the X12 from restarting.
*/
static void
ish_shutdown(bool reboot, void* cookie)
{
	ish_device* device = (ish_device*)cookie;
	write_reg(device, ISH_PIMR,
		read_reg(device, ISH_PIMR) & ~PIMR_INT_ENABLE);
	write_reg(device, ISH_HOST_COMM,
		read_reg(device, ISH_HOST_COMM) & ~HOST_COMM_READY);
	write_reg(device, ISH_RMP2, 0);
	read_reg(device, ISH_FWSTS);

	uint16 command = device->pci->read_pci_config(device->pci_cookie,
		PCI_command, 2);
	device->pci->write_pci_config(device->pci_cookie, PCI_command, 2,
		(command & ~PCI_command_master) | PCI_command_int_disable);
}


// ISHTP system state client, as in Linux' ishtp_send_suspend(). For S0
// idle the firmware stays in D0i3 and keeps its HID connections.
static status_t
notify_standby(ish_device* device, bool sleeping)
{
	const uint8 kSystemStateClient = 13;
	const uint32 kSystemStateStatus = 2;
	const uint32 kStates = (1 << 0) | (1 << 1);
		// connected standby and suspend
	uint32 message[] = { kSystemStateStatus, 0, kStates, sleeping ? kStates : 0 };
	status_t status = send_ishtp(device, kSystemStateClient, 0, message,
		sizeof(message));
	if (status != B_OK)
		return status;

	// Bound the wait for the firmware to consume the message. The worker
	// will drain the queued completion interrupt after resume.
	bigtime_t until = system_time() + 25000;
	while ((read_reg(device, ISH_H2I_DOORBELL) & DOORBELL_BUSY) != 0) {
		if (system_time() >= until) {
			INFO("firmware did not take the %s notification\n",
				sleeping ? "suspend" : "resume");
			return B_TIMED_OUT;
		}
		snooze(100);
	}
	return B_OK;
}


static status_t
ish_suspend(void* cookie, int32 state)
{
	ish_device* device = (ish_device*)cookie;
	if (!device->supports_standby || state != ACPI_POWER_STATE_ON
		|| device_manager_light_sleep()) {
		return B_OK;
	}

	// Wait for an active transaction to finish. The worker can be
	// waiting for an unsolicited report for a second, but no longer
	// holds the link during that wait.
	status_t status = mutex_lock_with_timeout(&device->link_lock,
		B_RELATIVE_TIMEOUT, 250000);
	if (status != B_OK) {
		INFO("link still busy at suspend: %s\n", strerror(status));
		return status;
	}
	if (!device->link_up) {
		mutex_unlock(&device->link_lock);
		return B_OK;
	}
	device->in_standby = true;
	return notify_standby(device, true);
}


static status_t
ish_resume(void* cookie)
{
	ish_device* device = (ish_device*)cookie;
	if (!device->in_standby)
		return B_OK;

	status_t status = B_OK;
	if ((read_reg(device, ISH_FWSTS) & FWSTS_ILUP) == 0)
		device->link_up = false;
	else
		status = notify_standby(device, false);
	device->in_standby = false;
	mutex_unlock(&device->link_lock);
	return status;
}


static void
free_device(ish_device* device)
{
	if (device->shutdown_hook)
		unregister_shutdown_hook(ish_shutdown, device);
	if (device->irq_installed)
		remove_io_interrupt_handler(device->irq, ish_interrupt, device);
	if (device->rx_sem >= 0)
		delete_sem(device->rx_sem);
	if (device->registers_area >= 0)
		delete_area(device->registers_area);
	free(device->client_message);
	free(device->response);
	mutex_destroy(&device->link_lock);
	mutex_destroy(&device->lock);
	delete device;
}


static status_t
ish_init_driver(device_node* node, void** _driverCookie)
{
	ish_device* device = new(std::nothrow) ish_device;
	if (device == NULL)
		return B_NO_MEMORY;

	memset((void*)device, 0, sizeof(*device));
	new(&device->sample_condition) ConditionVariable;
	device->sample_condition.Init(device, "intel_ish sample");
	mutex_init(&device->lock, "intel_ish");
	mutex_init(&device->link_lock, "intel_ish link");
	B_INITIALIZE_SPINLOCK(&device->rx_lock);
	device->node = node;
	device->registers_area = -1;
	device->rx_sem = -1;
	device->worker = -1;
	device->sample_time = -kSampleMaxAge * 10;
	device->wanted = -kIdlePowerOff * 10;

	device->client_message = (uint8*)malloc(MAX_CLIENT_MESSAGE);
	device->response = (uint8*)malloc(MAX_CLIENT_MESSAGE);
	if (device->client_message == NULL || device->response == NULL) {
		free_device(device);
		return B_NO_MEMORY;
	}

	device_node* parent = sDeviceManager->get_parent_node(node);
	sDeviceManager->get_driver(parent, (driver_module_info**)&device->pci,
		(void**)&device->pci_cookie);
	sDeviceManager->put_node(parent);

	pci_info info;
	device->pci->get_pci_info(device->pci_cookie, &info);
	device->supports_standby = info.device_id == 0xa0fc;
	phys_addr_t physical = info.u.h0.base_registers[0];
	if ((info.u.h0.base_register_flags[0] & PCI_address_type)
			== PCI_address_type_64) {
		physical |= (uint64)info.u.h0.base_registers[1] << 32;
	}
	device->irq = info.u.h0.interrupt_line;
	if (physical == 0 || device->irq == 0 || device->irq == 0xff) {
		INFO("no registers or no interrupt\n");
		free_device(device);
		return B_DEVICE_NOT_FOUND;
	}

	device->registers_area = map_physical_memory("intel_ish registers",
		physical, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&device->registers);
	if (device->registers_area < 0) {
		status_t status = device->registers_area;
		free_device(device);
		return status;
	}

	// memory, bus master, and its interrupt
	uint16 command = device->pci->read_pci_config(device->pci_cookie,
		PCI_command, 2);
	command |= PCI_command_memory | PCI_command_master;
	command &= ~PCI_command_int_disable;
	device->pci->write_pci_config(device->pci_cookie, PCI_command, 2,
		command);

	device->rx_sem = create_sem(0, "intel_ish messages");
	if (device->rx_sem < 0) {
		status_t status = device->rx_sem;
		free_device(device);
		return status;
	}

	if (read_reg(device, ISH_FWSTS) == 0xffffffff) {
		INFO("the registers read all ones\n");
		free_device(device);
		return B_DEVICE_NOT_FOUND;
	}

	status_t status = install_io_interrupt_handler(device->irq, ish_interrupt,
		device, 0);
	if (status != B_OK) {
		INFO("could not install the interrupt handler: %s\n",
			strerror(status));
		free_device(device);
		return status;
	}
	device->irq_installed = true;
	device->shutdown_hook
		= register_shutdown_hook(ish_shutdown, device) == B_OK;

	device->worker = spawn_kernel_thread(ish_worker, "intel_ish",
		B_NORMAL_PRIORITY, device);
	if (device->worker < 0) {
		status = device->worker;
		free_device(device);
		return status;
	}
	resume_thread(device->worker);

	*_driverCookie = device;
	return B_OK;
}


static void
ish_uninit_driver(void* driverCookie)
{
	ish_device* device = (ish_device*)driverCookie;
	device->quit = true;
	release_sem(device->rx_sem);
	status_t result;
	wait_for_thread(device->worker, &result);
	free_device(device);
}


static status_t
ish_register_child_devices(void* driverCookie)
{
	// published by the worker, once the firmware tells there is an
	// accelerometer
	return B_OK;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


static driver_module_info sIshDriverModule = {
	{
		ISH_MODULE_NAME,
		0,
		NULL
	},

	ish_support,
	ish_register_device,
	ish_init_driver,
	ish_uninit_driver,
	ish_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
	ish_suspend,
	ish_resume,
};


static struct device_module_info sIshDeviceModule = {
	{
		ISH_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	ish_init_device,
	ish_uninit_device,
	NULL,	// removed

	ish_open,
	ish_close,
	ish_free,
	ish_read,
	ish_write,
	NULL,	// io
	ish_control,
	NULL,	// select
	NULL	// deselect
};


module_info* modules[] = {
	(module_info*)&sIshDriverModule,
	(module_info*)&sIshDeviceModule,
	NULL
};
