/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include <neural/NeuralRoster.h>

#include <new>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <Autolock.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Handler.h>
#include <Looper.h>
#include <Message.h>
#include <MessageRunner.h>
#include <NodeMonitor.h>
#include <Path.h>
#include <PathFinder.h>
#include <SupportDefs.h>
#include <StringList.h>
#include <driver_settings.h>
#include <image.h>

#include <neural/NeuralModel.h>

#include <NeuralGraphData.h>
#include <NeuralInterpreter.h>
#include <NeuralRosterPrivate.h>
#include <PathMonitor.h>


namespace BPrivate {


const char* const kNeuralCPUDeviceID = "cpu";

//! Where the drivers of neural processors publish their devices.
static const char* const kDeviceDirectory = "/dev/npu";

static const uint32 kMsgDevicesChanged = 'NRch';

static pthread_once_t sRosterOnce = PTHREAD_ONCE_INIT;
static NeuralRosterData* sRosterData;


/*!	Looks for devices again when something changes under /dev/npu, a
	moment later: a driver publishes several nodes in a row.
*/
class NeuralWatchHandler : public BHandler {
public:
	NeuralWatchHandler()
		:
		BHandler("neural devices"),
		fPending(false)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case B_PATH_MONITOR:
				if (!fPending) {
					fPending = true;
					BMessage changed(kMsgDevicesChanged);
					BMessageRunner::StartSending(this, &changed, 500000, 1);
				}
				break;

			case kMsgDevicesChanged:
				fPending = false;
				NeuralRosterData::Default()->Rescan();
				break;

			default:
				BHandler::MessageReceived(message);
				break;
		}
	}

private:
	bool	fPending;
};


// #pragma mark - NeuralRosterData


NeuralRosterData::NeuralRosterData()
	:
	fLock("neural roster"),
	fLoaded(false),
	fBackends(4),
	fDevices(4),
	fWatchers(4),
	fWatchLooper(NULL),
	fCompareDevices(true),
	fSpeedsLoaded(false),
	fSpeeds(16)
{
}


/*static*/ void
NeuralRosterData::_Create()
{
	sRosterData = new NeuralRosterData();
}


/*static*/ NeuralRosterData*
NeuralRosterData::Default()
{
	pthread_once(&sRosterOnce, &_Create);

	BAutolock locker(sRosterData->fLock);
	if (!sRosterData->fLoaded) {
		sRosterData->fLoaded = true;
		sRosterData->_ReadSettings();
		sRosterData->_LoadBackends();
		sRosterData->_CollectDevices(sRosterData->fDevices);
	}
	return sRosterData;
}


/*static*/ void
NeuralRosterData::InitDevice(BNeuralDevice& device, const char* id,
	const char* name, const char* vendor, const char* backend,
	neural_device_kind kind, uint32 flags)
{
	device.fID = id;
	device.fName = name;
	device.fVendor = vendor;
	device.fBackend = backend;
	device.fKind = kind;
	device.fFlags = flags;
}


/*!	The settings file "neural" (driver settings syntax) and the
	environment: which device to prefer, which back ends to leave alone.

		preferred_device rk3588_npu/0
		disable_backend vulkan
*/
void
NeuralRosterData::_ReadSettings()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK
		&& path.Append("neural") == B_OK) {
		void* settings = load_driver_settings(path.Path());
		if (settings != NULL) {
			const char* device = get_driver_parameter(settings,
				"preferred_device", NULL, NULL);
			if (device != NULL)
				fPreferredDevice = device;
			fCompareDevices = get_driver_boolean_parameter(settings,
				"compare_devices", true, true);

			const driver_settings* all = get_driver_settings(settings);
			for (int32 i = 0; all != NULL && i < all->parameter_count; i++) {
				const driver_parameter& parameter = all->parameters[i];
				if (strcmp(parameter.name, "disable_backend") == 0
					&& parameter.value_count > 0) {
					fDisabledBackends << " " << parameter.values[0] << " ";
				}
			}
			unload_driver_settings(settings);
		}
	}

	// for tests and for trying things out
	const char* device = getenv("NEURAL_DEVICE");
	if (device != NULL && device[0] != '\0')
		fPreferredDevice = device;
	const char* disabled = getenv("NEURAL_DISABLE_BACKENDS");
	if (disabled != NULL)
		fDisabledBackends << " " << disabled << " ";
	const char* compare = getenv("NEURAL_COMPARE_DEVICES");
	if (compare != NULL && compare[0] != '\0')
		fCompareDevices = strcmp(compare, "0") != 0;
}


void
NeuralRosterData::_LoadBackends()
{
	// The first add-on of a name wins: non-packaged before packaged, the
	// user's before the system's.
	BStringList directories;
	if (BPathFinder::FindPaths(B_FIND_PATH_ADD_ONS_DIRECTORY, "neural",
			B_FIND_PATH_EXISTING_ONLY, directories) != B_OK) {
		return;
	}

	BStringList seen;
	for (int32 i = 0; i < directories.CountStrings(); i++) {
		BDirectory directory(directories.StringAt(i));
		BEntry entry;
		while (directory.GetNextEntry(&entry, true) == B_OK) {
			BPath path;
			if (!entry.IsFile() || entry.GetPath(&path) != B_OK)
				continue;
			if (seen.HasString(path.Leaf()))
				continue;
			seen.Add(path.Leaf());

			// "disable_backend vulkan" keeps vulkan.neural from being
			// loaded at all: it may be the reason for the setting.
			BString name(path.Leaf());
			if (name.EndsWith(".neural"))
				name.Truncate(name.Length() - 7);
			BString pattern;
			pattern << " " << name << " ";
			if (fDisabledBackends.FindFirst(pattern) >= 0
				|| fDisabledBackends.FindFirst(" all ") >= 0) {
				continue;
			}

			_LoadBackend(path.Path());
		}
	}
}


void
NeuralRosterData::_LoadBackend(const char* path)
{
	image_id image = load_add_on(path);
	if (image < 0)
		return;

	BNeuralBackend* (*instantiate)(image_id);
	if (get_image_symbol(image, "instantiate_neural_backend",
			B_SYMBOL_TYPE_TEXT, (void**)&instantiate) != B_OK) {
		unload_add_on(image);
		return;
	}

	BNeuralBackend* backend = instantiate(image);
	if (backend == NULL) {
		unload_add_on(image);
		return;
	}

	Backend* entry = new(std::nothrow) Backend;
	if (entry == NULL || !fBackends.AddItem(entry)) {
		delete entry;
		delete backend;
		unload_add_on(image);
		return;
	}

	entry->name = backend->Name();
	entry->path = path;
	entry->image = image;
	entry->backend = backend;
}


status_t
NeuralRosterData::AddBackend(BNeuralBackend* backend)
{
	if (backend == NULL)
		return B_BAD_VALUE;

	{
		BAutolock locker(fLock);

		Backend* entry = new(std::nothrow) Backend;
		if (entry == NULL || !fBackends.AddItem(entry)) {
			delete entry;
			delete backend;
			return B_NO_MEMORY;
		}

		entry->name = backend->Name();
		entry->image = -1;
		entry->backend = backend;
	}

	return Rescan();
}


/*!	Asks every back end for its devices. The CPU comes first. */
void
NeuralRosterData::_CollectDevices(BObjectList<Device, true>& devices)
{
	Device* cpu = new(std::nothrow) Device;
	if (cpu != NULL) {
		InitDevice(cpu->device, kNeuralCPUDeviceID, "CPU", "", "cpu",
			B_NEURAL_DEVICE_CPU, B_NEURAL_DEVICE_QUANTIZED
				| B_NEURAL_DEVICE_FLOAT | B_NEURAL_DEVICE_REFERENCE);
		cpu->backend = NULL;
		cpu->index = 0;
		cpu->priority = 0;
		if (!devices.AddItem(cpu))
			delete cpu;
	}

	for (int32 i = 0; i < fBackends.CountItems(); i++) {
		Backend* backend = fBackends.ItemAt(i);
		int32 count = backend->backend->CountDevices();
		for (int32 j = 0; j < count; j++) {
			neural_device_info info;
			memset(&info, 0, sizeof(info));
			if (backend->backend->GetDeviceInfo(j, &info, NULL) != B_OK)
				continue;
			info.id[sizeof(info.id) - 1] = '\0';
			info.name[sizeof(info.name) - 1] = '\0';
			info.vendor[sizeof(info.vendor) - 1] = '\0';

			Device* device = new(std::nothrow) Device;
			if (device == NULL)
				return;

			BString id;
			id << backend->name << "/" << info.id;
			InitDevice(device->device, id, info.name, info.vendor,
				backend->name, info.kind, info.flags);
			device->backend = backend;
			device->index = j;
			device->priority = info.priority;
			if (!devices.AddItem(device))
				delete device;
		}
	}
}


NeuralRosterData::Device*
NeuralRosterData::_FindDevice(const char* id)
{
	if (id == NULL)
		return NULL;

	for (int32 i = 0; i < fDevices.CountItems(); i++) {
		if (strcmp(fDevices.ItemAt(i)->device.ID(), id) == 0)
			return fDevices.ItemAt(i);
	}
	return NULL;
}


void
NeuralRosterData::_Notify(uint32 what, const Device& device)
{
	BMessage message(what);
	message.AddString("device", device.device.ID());
	message.AddString("name", device.device.Name());
	message.AddInt32("kind", device.device.Kind());

	for (int32 i = fWatchers.CountItems() - 1; i >= 0; i--) {
		BMessenger* watcher = fWatchers.ItemAt(i);
		if (!watcher->IsValid()) {
			delete fWatchers.RemoveItemAt(i);
			continue;
		}
		watcher->SendMessage(&message, (BHandler*)NULL, 0);
	}
}


status_t
NeuralRosterData::Rescan()
{
	BAutolock locker(fLock);

	BObjectList<Device, true> devices(4);
	_CollectDevices(devices);

	// tell the watchers what went and what came
	for (int32 i = 0; i < fDevices.CountItems(); i++) {
		const Device* old = fDevices.ItemAt(i);
		bool found = false;
		for (int32 j = 0; !found && j < devices.CountItems(); j++)
			found = devices.ItemAt(j)->device == old->device;
		if (!found)
			_Notify(B_NEURAL_DEVICE_REMOVED, *old);
	}

	for (int32 j = 0; j < devices.CountItems(); j++) {
		if (_FindDevice(devices.ItemAt(j)->device.ID()) == NULL)
			_Notify(B_NEURAL_DEVICE_ADDED, *devices.ItemAt(j));
	}

	fDevices.MakeEmpty();
	while (devices.CountItems() > 0)
		fDevices.AddItem(devices.RemoveItemAt(0));

	return B_OK;
}


int32
NeuralRosterData::CountDevices()
{
	BAutolock locker(fLock);
	return fDevices.CountItems();
}


status_t
NeuralRosterData::GetDeviceAt(int32 index, BNeuralDevice* device)
{
	BAutolock locker(fLock);

	Device* entry = fDevices.ItemAt(index);
	if (entry == NULL)
		return B_BAD_INDEX;

	*device = entry->device;
	return B_OK;
}


status_t
NeuralRosterData::FindDevice(const char* id, BNeuralDevice* device)
{
	BAutolock locker(fLock);

	Device* entry = _FindDevice(id);
	if (entry == NULL)
		return B_NAME_NOT_FOUND;

	*device = entry->device;
	return B_OK;
}


bool
NeuralRosterData::IsAvailable(const char* id)
{
	BAutolock locker(fLock);
	return _FindDevice(id) != NULL;
}


status_t
NeuralRosterData::GetBackend(const char* id, BNeuralBackend** _backend,
	int32* _index)
{
	BAutolock locker(fLock);

	Device* entry = _FindDevice(id);
	if (entry == NULL)
		return B_NEURAL_NO_DEVICE;

	*_backend = entry->backend != NULL ? entry->backend->backend : NULL;
	*_index = entry->index;
	return B_OK;
}


status_t
NeuralRosterData::GetDeviceDetails(const char* id, BMessage* details)
{
	BNeuralBackend* backend;
	int32 index;
	status_t status = GetBackend(id, &backend, &index);
	if (status != B_OK)
		return status;

	details->MakeEmpty();
	if (backend == NULL) {
		system_info info;
		get_system_info(&info);
		details->AddInt32("cores", info.cpu_count);
		details->AddInt32("threads",
			NeuralThreadPool::Default()->CountThreads());
		details->AddString("driver", "Neural Kit");
		return B_OK;
	}

	neural_device_info info;
	memset(&info, 0, sizeof(info));
	return backend->GetDeviceInfo(index, &info, details);
}


int32
NeuralRosterData::GetSupportedOperators(const char* id,
	const NeuralGraphData* graph, bool* supported)
{
	BNeuralBackend* backend;
	int32 index;
	status_t status = GetBackend(id, &backend, &index);
	if (status != B_OK)
		return status;

	int32 count = graph->CountOperators();
	if (backend == NULL) {
		for (int32 i = 0; i < count; i++)
			supported[i] = NeuralInterpreter::Supports(graph, i);
	} else {
		memset(supported, 0, count * sizeof(bool));
		status = backend->GetSupportedOperators(index, graph->Public(),
			supported);
		if (status != B_OK)
			return status;
	}

	int32 total = 0;
	for (int32 i = 0; i < count; i++) {
		if (supported[i])
			total++;
	}
	return total;
}


/*!	Roughly how much arithmetic an operator is: multiply-adds for those
	that multiply matrices, one per output number for the others. */
static double
operator_work(const NeuralGraphData* graph, int32 index)
{
	const neural_graph_operator& op = graph->Operator(index);
	if (op.output_count < 1)
		return 0;
	double outputs = (double)NeuralGraphData::CountElements(
		graph->Tensor(op.outputs[0]));

	// the weights are the second input of all three
	const int32 weightsInput = 1;
	switch (op.code) {
		case B_NEURAL_OP_CONV_2D:
		case B_NEURAL_OP_FULLY_CONNECTED:
		case B_NEURAL_OP_TRANSPOSE_CONV:
		{
			// weights: outputs first, then what makes one of them
			if (op.input_count <= weightsInput)
				break;
			const neural_graph_tensor& weights
				= graph->Tensor(op.inputs[weightsInput]);
			if (weights.rank < 1 || weights.dimensions[0] <= 0)
				break;
			return outputs * ((double)NeuralGraphData::CountElements(weights)
				/ weights.dimensions[0]);
		}
		case B_NEURAL_OP_DEPTHWISE_CONV_2D:
		{
			// weights: 1, height, width, outputs
			if (op.input_count < 2)
				break;
			const neural_graph_tensor& weights = graph->Tensor(op.inputs[1]);
			if (weights.rank < 1 || weights.dimensions[weights.rank - 1] <= 0)
				break;
			return outputs * ((double)NeuralGraphData::CountElements(weights)
				/ weights.dimensions[weights.rank - 1]);
		}
		case B_NEURAL_OP_BATCH_MATMUL:
		{
			if (op.input_count < 2 || op.params == NULL)
				break;
			const neural_graph_tensor& a = graph->Tensor(op.inputs[0]);
			if (a.rank < 2)
				break;
			bool adjoint
				= ((const neural_batch_matmul_params*)op.params)->adjoint_a;
			return outputs * a.dimensions[a.rank - (adjoint ? 2 : 1)];
		}
		default:
			break;
	}
	return outputs;
}


/*!	Whether a graphics processor is worth it for a model when the program
	did not ask for it: it has to take nearly all of the arithmetic, in a
	few pieces. Every stretch the CPU runs in between costs the tensors a
	trip through memory both see and the GPU a submission and a wait,
	which on a model the GPU runs only part of costs more than it saves
	(Whisper's encoder and decoder, BlazeFace: three to six times slower
	than the CPU alone on the M1). */
static bool
worth_offloading(const NeuralGraphData* graph, const bool* supported)
{
	double total = 0;
	double onDevice = 0;
	int32 partitions = 0;
	bool previous = false;
	for (int32 i = 0; i < graph->CountOperators(); i++) {
		double work = operator_work(graph, i);
		total += work;
		if (supported[i]) {
			onDevice += work;
			if (!previous)
				partitions++;
		}
		previous = supported[i];
	}
	return total <= 0 || (onDevice >= 0.8 * total && partitions <= 3);
}


static int
device_rank(const NeuralRosterData::Device* device, uint32 flags)
{
	// Lower is better. A neural processor is what the machine has for
	// this; a graphics processor is fast but takes power and is shared
	// with everything on screen.
	static const int kSpeedOrder[] = { 2, 1, 0 };
		// by neural_device_kind: CPU, GPU, NPU
	static const int kPowerOrder[] = { 1, 2, 0 };

	int kind = device->device.Kind();
	if (kind < 0 || kind > 2)
		kind = 0;
	const int* order = (flags & B_NEURAL_PREFER_LOW_POWER) != 0
		? kPowerOrder : kSpeedOrder;
	return order[kind] * 1000 - device->priority;
}


status_t
NeuralRosterData::GetDefaultDevice(BNeuralDevice* device, uint32 flags,
	const NeuralGraphData* graph)
{
	BAutolock locker(fLock);

	if ((flags & B_NEURAL_CPU_ONLY) != 0)
		return FindDevice(kNeuralCPUDeviceID, device);

	int32 opCount = graph != NULL ? graph->CountOperators() : 0;
	bool* supported = NULL;
	if (graph != NULL) {
		supported = (bool*)malloc(opCount > 0 ? opCount : 1);
		if (supported == NULL)
			return B_NO_MEMORY;
	}

	Device* best = NULL;
	int bestRank = 0;
	for (int32 i = 0; i < fDevices.CountItems(); i++) {
		Device* candidate = fDevices.ItemAt(i);
		bool preferred = fPreferredDevice.Length() > 0
			&& fPreferredDevice == candidate->device.ID();

		if (graph != NULL) {
			int32 count = GetSupportedOperators(candidate->device.ID(),
				graph, supported);
			if (count <= 0)
				continue;
			if ((flags & B_NEURAL_NO_FALLBACK) != 0 && count < opCount)
				continue;

			// Unasked, a device that is slower than the CPU on this model,
			// by measurement or by the look of the model, is passed over:
			// the CPU (which comes last) then does it.
			if (!preferred && candidate->backend != NULL
				&& (flags & B_NEURAL_NO_FALLBACK) == 0) {
				bool deviceFaster;
				if (GetSpeedVerdict(graph, candidate->device.ID(),
						&deviceFaster) == B_OK && !deviceFaster) {
					continue;
				}
				if (candidate->device.Kind() == B_NEURAL_DEVICE_GPU
					&& !worth_offloading(graph, supported)) {
					continue;
				}
			}
		}

		// what the user chose comes first when it can do the job
		if (preferred) {
			best = candidate;
			break;
		}

		int rank = device_rank(candidate, flags);
		if (best == NULL || rank < bestRank) {
			best = candidate;
			bestRank = rank;
		}
	}

	free(supported);

	if (best == NULL)
		return B_NEURAL_NO_DEVICE;

	*device = best->device;
	return B_OK;
}


bool
NeuralRosterData::IsPreferred(const char* id)
{
	BAutolock locker(fLock);
	return id != NULL && fPreferredDevice.Length() > 0
		&& fPreferredDevice == id;
}


// #pragma mark - speed verdicts


static inline uint64
fnv_add(uint64 hash, const void* data, size_t size)
{
	const uint8* bytes = (const uint8*)data;
	for (size_t i = 0; i < size; i++) {
		hash ^= bytes[i];
		hash *= 0x100000001b3ULL;
	}
	return hash;
}


/*!	A model as a number: its operators, the shapes and types of its
	tensors and a sample of every constant's bytes. Two files of the same
	network give the same number; a retrained one does not. */
static uint64
graph_fingerprint(const NeuralGraphData* graph)
{
	uint64 hash = 0xcbf29ce484222325ULL;
	for (int32 i = 0; i < graph->CountTensors(); i++) {
		const neural_graph_tensor& tensor = graph->Tensor(i);
		hash = fnv_add(hash, &tensor.type, sizeof(tensor.type));
		hash = fnv_add(hash, &tensor.rank, sizeof(tensor.rank));
		hash = fnv_add(hash, tensor.dimensions,
			sizeof(int32) * tensor.rank);
		if (tensor.data != NULL && tensor.size > 0) {
			hash = fnv_add(hash, &tensor.size, sizeof(tensor.size));
			size_t sample = tensor.size < 64 ? tensor.size : 64;
			hash = fnv_add(hash, tensor.data, sample);
			hash = fnv_add(hash,
				(const uint8*)tensor.data + tensor.size - sample, sample);
		}
	}
	for (int32 i = 0; i < graph->CountOperators(); i++) {
		const neural_graph_operator& op = graph->Operator(i);
		hash = fnv_add(hash, &op.code, sizeof(op.code));
		hash = fnv_add(hash, op.inputs, sizeof(int32) * op.input_count);
		hash = fnv_add(hash, op.outputs, sizeof(int32) * op.output_count);
	}
	return hash;
}


//! A device as a number: which one, its driver's version and its back end.
uint64
NeuralRosterData::_DeviceIdentity(const char* id)
{
	uint64 hash = fnv_add(0xcbf29ce484222325ULL, id, strlen(id));
	Device* device = _FindDevice(id);
	if (device != NULL) {
		const char* name = device->device.Name();
		hash = fnv_add(hash, name, strlen(name));
		// a new back end may be faster or slower: its file counts too
		struct stat st;
		if (device->backend != NULL
			&& stat(device->backend->path.String(), &st) == 0) {
			hash = fnv_add(hash, &st.st_size, sizeof(st.st_size));
			hash = fnv_add(hash, &st.st_mtime, sizeof(st.st_mtime));
		}
	}
	BMessage details;
	if (GetDeviceDetails(id, &details) == B_OK) {
		const char* driver = details.GetString("driver", "");
		const char* version = details.GetString("version", "");
		hash = fnv_add(hash, driver, strlen(driver));
		hash = fnv_add(hash, version, strlen(version));
	}
	return hash;
}


static status_t
speed_file_path(BPath& path, bool create)
{
	status_t status = find_directory(B_USER_CACHE_DIRECTORY, &path, create);
	if (status == B_OK)
		status = path.Append("neural");
	if (status == B_OK && create)
		create_directory(path.Path(), 0755);
	if (status == B_OK)
		status = path.Append("device_speed");
	return status;
}


/*!	The file has a line per model and device: the two numbers, the times
	of a run on the device and on the CPU (microseconds), the device. */
void
NeuralRosterData::_LoadSpeeds()
{
	if (fSpeedsLoaded)
		return;
	fSpeedsLoaded = true;

	BPath path;
	if (speed_file_path(path, false) != B_OK)
		return;
	FILE* file = fopen(path.Path(), "r");
	if (file == NULL)
		return;

	char line[256];
	while (fgets(line, sizeof(line), file) != NULL
		&& fSpeeds.CountItems() < 256) {
		unsigned long long model, device;
		long long deviceTime, cpuTime;
		char id[64];
		if (sscanf(line, "%llx %llx %lld %lld %63s", &model, &device,
				&deviceTime, &cpuTime, id) != 5) {
			continue;
		}
		Speed* speed = new(std::nothrow) Speed;
		if (speed == NULL)
			break;
		speed->model = model;
		speed->device = device;
		speed->device_time = deviceTime;
		speed->cpu_time = cpuTime;
		speed->id = id;
		if (!fSpeeds.AddItem(speed))
			delete speed;
	}
	fclose(file);
}


void
NeuralRosterData::_SaveSpeeds()
{
	BPath path;
	if (speed_file_path(path, true) != B_OK)
		return;
	BString temporary(path.Path());
	temporary << ".new";
	FILE* file = fopen(temporary.String(), "w");
	if (file == NULL)
		return;
	for (int32 i = 0; i < fSpeeds.CountItems(); i++) {
		const Speed* speed = fSpeeds.ItemAt(i);
		fprintf(file, "%016llx %016llx %lld %lld %s\n",
			(unsigned long long)speed->model,
			(unsigned long long)speed->device, (long long)speed->device_time,
			(long long)speed->cpu_time, speed->id.String());
	}
	bool written = fclose(file) == 0;
	if (written)
		rename(temporary.String(), path.Path());
	else
		unlink(temporary.String());
}


status_t
NeuralRosterData::GetSpeedVerdict(const NeuralGraphData* graph,
	const char* id, bool* _deviceFaster)
{
	BAutolock locker(fLock);
	if (!fCompareDevices)
		return B_NOT_ALLOWED;
	if (graph == NULL || id == NULL)
		return B_BAD_VALUE;

	_LoadSpeeds();
	uint64 model = graph_fingerprint(graph);
	uint64 device = 0;
	bool identified = false;
	for (int32 i = 0; i < fSpeeds.CountItems(); i++) {
		const Speed* speed = fSpeeds.ItemAt(i);
		if (speed->model != model || speed->id != id)
			continue;
		if (!identified) {
			device = _DeviceIdentity(id);
			identified = true;
		}
		if (speed->device != device)
			continue;
		*_deviceFaster = neural_device_wins(speed->device_time,
			speed->cpu_time);
		return B_OK;
	}
	return B_NAME_NOT_FOUND;
}


void
NeuralRosterData::SetSpeedVerdict(const NeuralGraphData* graph,
	const char* id, bigtime_t deviceTime, bigtime_t cpuTime)
{
	BAutolock locker(fLock);
	if (graph == NULL || id == NULL || strlen(id) >= 64)
		return;

	_LoadSpeeds();
	uint64 model = graph_fingerprint(graph);
	for (int32 i = fSpeeds.CountItems() - 1; i >= 0; i--) {
		Speed* speed = fSpeeds.ItemAt(i);
		if (speed->model == model && speed->id == id)
			delete fSpeeds.RemoveItemAt(i);
	}
	while (fSpeeds.CountItems() >= 255)
		delete fSpeeds.RemoveItemAt(0);

	Speed* speed = new(std::nothrow) Speed;
	if (speed == NULL)
		return;
	speed->model = model;
	speed->device = _DeviceIdentity(id);
	speed->device_time = deviceTime;
	speed->cpu_time = cpuTime;
	speed->id = id;
	if (!fSpeeds.AddItem(speed)) {
		delete speed;
		return;
	}
	_SaveSpeeds();
}


status_t
NeuralRosterData::StartWatching(const BMessenger& target)
{
	if (!target.IsValid())
		return B_BAD_VALUE;

	BAutolock locker(fLock);

	for (int32 i = 0; i < fWatchers.CountItems(); i++) {
		if (*fWatchers.ItemAt(i) == target)
			return B_OK;
	}

	BMessenger* watcher = new(std::nothrow) BMessenger(target);
	if (watcher == NULL || !fWatchers.AddItem(watcher)) {
		delete watcher;
		return B_NO_MEMORY;
	}

	if (fWatchLooper == NULL) {
		BLooper* looper = new(std::nothrow) BLooper("neural roster");
		NeuralWatchHandler* handler = new(std::nothrow) NeuralWatchHandler();
		if (looper == NULL || handler == NULL) {
			delete looper;
			delete handler;
			return B_OK;
				// the watcher still hears of Rescan()s
		}

		looper->AddHandler(handler);
		if (looper->Run() < 0)
			return B_OK;
		fWatchLooper = looper;

		BPathMonitor::StartWatching(kDeviceDirectory,
			B_WATCH_FILES_ONLY | B_WATCH_RECURSIVELY, BMessenger(handler));
	}

	return B_OK;
}


status_t
NeuralRosterData::StopWatching(const BMessenger& target)
{
	BAutolock locker(fLock);

	for (int32 i = 0; i < fWatchers.CountItems(); i++) {
		if (*fWatchers.ItemAt(i) == target) {
			delete fWatchers.RemoveItemAt(i);
			return B_OK;
		}
	}
	return B_NAME_NOT_FOUND;
}


}	// namespace BPrivate


using BPrivate::NeuralRosterData;


// #pragma mark - BNeuralDevice


BNeuralDevice::BNeuralDevice()
	:
	fKind(B_NEURAL_DEVICE_CPU),
	fFlags(0)
{
	memset(_reserved, 0, sizeof(_reserved));
}


BNeuralDevice::BNeuralDevice(const BNeuralDevice& other)
{
	memset(_reserved, 0, sizeof(_reserved));
	*this = other;
}


BNeuralDevice::~BNeuralDevice()
{
}


BNeuralDevice&
BNeuralDevice::operator=(const BNeuralDevice& other)
{
	fID = other.fID;
	fName = other.fName;
	fVendor = other.fVendor;
	fBackend = other.fBackend;
	fKind = other.fKind;
	fFlags = other.fFlags;
	return *this;
}


bool
BNeuralDevice::operator==(const BNeuralDevice& other) const
{
	return fID == other.fID;
}


bool
BNeuralDevice::operator!=(const BNeuralDevice& other) const
{
	return fID != other.fID;
}


bool
BNeuralDevice::IsValid() const
{
	return fID.Length() > 0;
}


bool
BNeuralDevice::IsAvailable() const
{
	return IsValid() && NeuralRosterData::Default()->IsAvailable(fID);
}


const char*
BNeuralDevice::ID() const
{
	return fID.String();
}


const char*
BNeuralDevice::Name() const
{
	return fName.String();
}


const char*
BNeuralDevice::Vendor() const
{
	return fVendor.String();
}


neural_device_kind
BNeuralDevice::Kind() const
{
	return fKind;
}


uint32
BNeuralDevice::Flags() const
{
	return fFlags;
}


const char*
BNeuralDevice::Backend() const
{
	return fBackend.String();
}


status_t
BNeuralDevice::GetInfo(BMessage* info) const
{
	if (info == NULL)
		return B_BAD_VALUE;
	if (!IsValid())
		return B_NO_INIT;
	return NeuralRosterData::Default()->GetDeviceDetails(fID, info);
}


int32
BNeuralDevice::CountSupportedOperators(const BNeuralModel& model) const
{
	if (!IsValid())
		return B_NO_INIT;
	if (model.InitCheck() != B_OK)
		return model.InitCheck();

	const BPrivate::NeuralGraphData* graph = model.fGraph;
	int32 count = graph->CountOperators();
	bool* supported = (bool*)malloc(count > 0 ? count : 1);
	if (supported == NULL)
		return B_NO_MEMORY;

	int32 result = NeuralRosterData::Default()->GetSupportedOperators(fID,
		graph, supported);
	free(supported);
	return result;
}


// #pragma mark - BNeuralRoster


BNeuralRoster::BNeuralRoster()
	:
	fData(NULL)
{
	memset(_reserved, 0, sizeof(_reserved));
}


BNeuralRoster::~BNeuralRoster()
{
}


/*static*/ BNeuralRoster*
BNeuralRoster::Default()
{
	static BNeuralRoster sRoster;
	return &sRoster;
}


int32
BNeuralRoster::CountDevices()
{
	return NeuralRosterData::Default()->CountDevices();
}


status_t
BNeuralRoster::GetDeviceAt(int32 index, BNeuralDevice* device)
{
	if (device == NULL)
		return B_BAD_VALUE;
	return NeuralRosterData::Default()->GetDeviceAt(index, device);
}


status_t
BNeuralRoster::FindDevice(const char* id, BNeuralDevice* device)
{
	if (id == NULL || device == NULL)
		return B_BAD_VALUE;
	return NeuralRosterData::Default()->FindDevice(id, device);
}


status_t
BNeuralRoster::GetDefaultDevice(BNeuralDevice* device, uint32 flags,
	const BNeuralModel* model)
{
	if (device == NULL)
		return B_BAD_VALUE;
	if (model != NULL && model->InitCheck() != B_OK)
		return model->InitCheck();

	return NeuralRosterData::Default()->GetDefaultDevice(device, flags,
		model != NULL ? model->fGraph : NULL);
}


status_t
BNeuralRoster::Rescan()
{
	return NeuralRosterData::Default()->Rescan();
}


status_t
BNeuralRoster::StartWatching(const BMessenger& target)
{
	return NeuralRosterData::Default()->StartWatching(target);
}


status_t
BNeuralRoster::StopWatching(const BMessenger& target)
{
	return NeuralRosterData::Default()->StopWatching(target);
}


// #pragma mark - BNeuralBackend, BNeuralProgram


BNeuralBackend::BNeuralBackend(image_id image)
	:
	fImage(image)
{
	memset(_reserved, 0, sizeof(_reserved));
}


BNeuralBackend::~BNeuralBackend()
{
}


void BNeuralBackend::_ReservedNeuralBackend1() {}
void BNeuralBackend::_ReservedNeuralBackend2() {}
void BNeuralBackend::_ReservedNeuralBackend3() {}
void BNeuralBackend::_ReservedNeuralBackend4() {}
void BNeuralBackend::_ReservedNeuralBackend5() {}
void BNeuralBackend::_ReservedNeuralBackend6() {}


BNeuralProgram::BNeuralProgram()
{
	memset(_reserved, 0, sizeof(_reserved));
}


BNeuralProgram::~BNeuralProgram()
{
}


bigtime_t
BNeuralProgram::LastDeviceTime() const
{
	return 0;
}


status_t
BNeuralProgram::RunWithChanges(void* const* tensors,
	const neural_input_change* changes)
{
	return Run(tensors);
}


/*!	RunWithChanges() took the place of the first reserved virtual: a back
	end built before has the old name in its tables, which is this, and
	runs as before. */
extern "C" status_t
_ZN14BNeuralProgram23_ReservedNeuralProgram1Ev(BNeuralProgram* program,
	void* const* tensors, const neural_input_change* changes)
{
	return program->Run(tensors);
}


void BNeuralProgram::_ReservedNeuralProgram2() {}
void BNeuralProgram::_ReservedNeuralProgram3() {}
void BNeuralProgram::_ReservedNeuralProgram4() {}
