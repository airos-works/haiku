/*
 * Distributed under the terms of the MIT License.
 */
#include "Bench.h"

#include <cpu_type.h>
#include <fs_info.h>
#include <image.h>
#include <system_revision.h>

#include <algorithm>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "BlendRows.h"
#include "ScaledReadback.h"


const Workload kWorkloads[] = {
	{ "render", "CPU", "Fractal, one thread", "Mpixel/s", false },
	{ "parallel", "CPU", "Fractal, parallel", "Mpixel/s", false },
	{ "sort", "CPU", "Integer sort", "Mkeys/s", false },
	{ "copy", "Memory", "8 MiB copy", "GiB/s", false },
	{ "chase", "Memory", "Dependent reads", "ns/read", true },
	{ "port", "Kernel", "Port write + read", "µs/pair", true },
	{ "select", "Kernel", "Poll writable pipe", "µs/call", true },
	{ "thread", "Kernel", "Start + join thread", "µs/pair", true },
	{ "blend", "Graphics", "Alpha blending", "Mpixel/s", false },
	{ "readback", "Graphics", "2× screen readback", "Mpixel/s", false },
	{ "stat", "Files", "File metadata", "µs/call", true },
	{ "read", "Files", "Cached file read", "MiB/s", false },
	{ "write", "Files", "Buffered file write", "MiB/s", false },
	{ "launch", "System", "Shell launch + exit", "ms/run", true },
};
const int kCount = sizeof(kWorkloads) / sizeof(kWorkloads[0]);


BenchRun::BenchRun()
	:
	quick(false),
	uptime(system_time()),
	started(time(NULL))
{
	system_info info = {};
	get_system_info(&info);
	cpus = std::max(1u, (unsigned)info.cpu_count);
	workers = std::min(32u, cpus);
	memoryMiB = info.max_pages * B_PAGE_SIZE / (1024 * 1024);
	usedMiB = info.used_pages * B_PAGE_SIZE / (1024 * 1024);
	kernel = info.kernel_name;
	revision = __get_haiku_revision();
	struct utsname name = {};
	uname(&name);
	arch = name.machine;
	char vendor[64] = {}, model[128] = {};
	get_cpu_type(vendor, sizeof(vendor), model, sizeof(model));
	cpu = std::string(vendor) + " " + model;
	fs_info fs;
	if (fs_stat_dev(dev_for_path("/tmp"), &fs) == B_OK)
		filesystem = fs.fsh_name;
}


static std::string
quoted(const std::string& input)
{
	std::string text = "\"";
	for (unsigned char c : input) {
		if (c == '"' || c == '\\')
			text += '\\';
		text += c < 32 ? ' ' : c;
	}
	return text + '"';
}


static std::string
number(double value)
{
	char buffer[64];
	snprintf(buffer, sizeof(buffer), "%.10g", value);
	return buffer;
}


std::string
BenchRun::JSON() const
{
	std::string text = "{\"schema\":1,\"profile\":";
	text += quick ? "\"quick\"" : "\"standard\"";
	text += ",\"started\":" + number(started) + ",\"uptime_s\":" + number(uptime / 1e6)
		+ ",\n\"arch\":" + quoted(arch) + ",\"cpu\":" + quoted(cpu)
		+ ",\"cpus\":" + number(cpus) + ",\"workers\":" + number(workers)
		+ ",\"memory_mib\":" + number(memoryMiB)
		+ ",\"used_mib\":" + number(usedMiB) + ",\"filesystem\":" + quoted(filesystem)
		+ ",\n\"kernel\":" + quoted(kernel) + ",\"revision\":" + quoted(revision)
		+ ",\"compiler\":" + quoted(__VERSION__) + ",\n\"results\":[";
	bool first = true;
	for (const Result& r : results) {
		const Workload& w = kWorkloads[r.index];
		text += first ? "\n" : ",\n";
		first = false;
		text += "{\"id\":" + quoted(w.id) + ",\"category\":" + quoted(w.category)
			+ ",\"name\":" + quoted(w.name) + ",\"unit\":" + quoted(w.unit)
			+ ",\"lower\":" + (w.lowerIsBetter ? "true" : "false")
			+ ",\"median\":" + number(r.median) + ",\"mad\":" + number(r.mad)
			+ ",\"samples\":[";
		for (size_t i = 0; i < r.samples.size(); i++)
			text += (i ? "," : "") + number(r.samples[i]);
		text += "]}";
	}
	return text + "\n]}\n";
}


namespace {


const int kWidth = 512;
const int kHeight = 384;
const size_t kBytes = 8 * 1024 * 1024;
const size_t kKeys = 32768;
const size_t kReads = 65536;

struct Tile {
	unsigned first, stride;
	uint32 sum;
};


static int32
render(void* data)
{
	Tile& tile = *(Tile*)data;
	uint32 sum = 0;
	for (unsigned y = tile.first; y < kHeight; y += tile.stride) {
		for (int x = 0; x < kWidth; x++) {
			double cx = x * (3.0 / kWidth) - 2;
			double cy = y * (2.25 / kHeight) - 1.125;
			double a = 0, b = 0;
			for (int i = 0; i < 64 && a * a + b * b <= 4; i++) {
				double next = a * a - b * b + cx;
				b = 2 * a * b + cy;
				a = next;
				sum++;
			}
		}
	}
	tile.sum = sum;
	return B_OK;
}


static int32
noop(void*)
{
	return B_OK;
}


static bool
start_thread(thread_id thread)
{
	if (thread < 0)
		return false;
	if (resume_thread(thread) == B_OK)
		return true;
	kill_thread(thread);
	return false;
}


static bool
join_thread(thread_id thread)
{
	status_t status;
	status_t error;
	do {
		error = wait_for_thread(thread, &status);
	} while (error == B_INTERRUPTED);
	return error == B_OK && status == B_OK;
}


static uint32
parallel_render(unsigned count)
{
	Tile tiles[32];
	thread_id threads[32];
	unsigned started = 0;
	for (unsigned i = 0; i < count; i++) {
		tiles[i] = { i, count, 0 };
		threads[i] = spawn_thread(render, "airBench renderer", B_NORMAL_PRIORITY, &tiles[i]);
		if (!start_thread(threads[i]))
			break;
		started++;
	}
	bool ok = started == count;
	uint32 sum = 0;
	for (unsigned i = 0; i < started; i++) {
		if (!join_thread(threads[i]))
			ok = false;
		sum += tiles[i].sum;
	}
	return ok ? sum : 0;
}


struct Fixture {
	Fixture()
		:
		source(kBytes / 4),
		target(kBytes / 4),
		position(0),
		port(-1),
		file(-1)
	{
		pipeFD[0] = pipeFD[1] = -1;
		uint32 seed = 42;
		for (uint32& word : source) {
			seed ^= seed << 13;
			seed ^= seed >> 17;
			seed ^= seed << 5;
			word = seed;
		}
	}

	~Fixture()
	{
		if (port >= 0)
			delete_port(port);
		if (pipeFD[0] >= 0) {
			close(pipeFD[0]);
			close(pipeFD[1]);
		}
		if (file >= 0)
			close(file);
	}

	std::vector<uint32> source, target;
	uint32 position;
	port_id port;
	int pipeFD[2];
	int file;
	volatile uint32 sink;
};


// Return work units, or zero on a functional failure. The timed loop calls
// the same operation for warm-up and all measured samples.
static double
batch(int test, Fixture& f, unsigned workers)
{
	uint32* src = f.source.data();
	uint32* dst = f.target.data();
	switch (test) {
		case 0:
		{
			Tile tile = { 0, 1, 0 };
			render(&tile);
			f.sink = tile.sum;
			return kWidth * kHeight / 1e6;
		}
		case 1:
			f.sink = parallel_render(workers);
			return f.sink != 0 ? kWidth * kHeight / 1e6 : 0;
		case 2:
			memcpy(dst, src, kKeys * 4);
			std::sort(dst, dst + kKeys);
			f.sink = dst[kKeys / 2];
			return kKeys / 1e6;
		case 3:
			memcpy(dst, src, kBytes);
			f.sink = dst[f.position++ % f.target.size()];
			return kBytes / 1073741824.0;
		case 4:
			for (size_t i = 0; i < kReads; i++)
				f.position = dst[f.position];
			f.sink = f.position;
			return kReads / 1000.0;
		case 5:
		{
			int32 code = 0;
			for (int i = 0; i < 64; i++) {
				if (write_port_etc(f.port, i, NULL, 0, B_RELATIVE_TIMEOUT, 0) != B_OK
					|| read_port_etc(f.port, &code, NULL, 0, B_RELATIVE_TIMEOUT, 0) != 0
					|| code != i)
					return 0;
			}
			return 64;
		}
		case 6:
			for (int i = 0; i < 64; i++) {
				fd_set set;
				FD_ZERO(&set);
				FD_SET(f.pipeFD[1], &set);
				timeval timeout = {};
				if (select(f.pipeFD[1] + 1, NULL, &set, NULL, &timeout) != 1)
					return 0;
			}
			return 64;
		case 7:
		{
			thread_id thread = spawn_thread(noop, "airBench thread", B_NORMAL_PRIORITY, NULL);
			return start_thread(thread) && join_thread(thread) ? 1 : 0;
		}
		case 8:
			BlendRows::BlendConstant((uint8*)dst, (const uint8*)src, 127, 512 * 512);
			f.sink = dst[512 * 512 - 1];
			return 512 * 512 / 1e6;
		case 9:
		{
			ScaledReadbackPixels pixels = { (const uint8*)src, 1024 * 4 };
			if (scaled_readback(pixels, 2, 0, 0, 512, 512, 0, 0, 1023, 1023, NULL,
					(uint8*)dst, 512 * 4) != B_OK)
				return 0;
			f.sink = dst[512 * 512 - 1];
			return 512 * 512 / 1e6;
		}
		case 10:
		{
			struct stat st;
			for (int i = 0; i < 32; i++) {
				if (stat("/boot/system/lib/libroot.so", &st) != 0)
					return 0;
			}
			return 32;
		}
		case 11:
			return pread(f.file, dst, 1024 * 1024, 0) == 1024 * 1024 ? 1 : 0;
		case 12:
			return pwrite(f.file, src, 1024 * 1024, 0) == 1024 * 1024 ? 1 : 0;
		case 13:
		{
			const char* args[] = { "/bin/sh", "-c", "exit 0", NULL };
			const char* environment[] = { "PATH=/bin", NULL };
			thread_id thread = load_image(3, args, environment);
			return start_thread(thread) && join_thread(thread)
				? 1000 : 0;
		}
	}
	return 0;
}


static bool
prepare(int test, Fixture& f)
{
	switch (test) {
		case 4:
			// Insert every element into one cycle in a reproducible random order.
			f.position = 0;
			f.target[0] = 0;
			for (size_t i = 1; i < f.target.size(); i++) {
				size_t previous = f.source[i] % i;
				f.target[i] = f.target[previous];
				f.target[previous] = i;
			}
			break;
		case 5:
			f.port = create_port(1, "airBench local port");
			return f.port >= 0;
		case 6:
			return pipe(f.pipeFD) == 0 && f.pipeFD[1] < FD_SETSIZE;
		case 11:
		case 12:
		{
			if (f.file >= 0)
				return true;
			char path[] = "/tmp/airbench-XXXXXX";
			f.file = mkstemp(path);
			return f.file >= 0 && unlink(path) == 0
				&& pwrite(f.file, f.source.data(), 1024 * 1024, 0) == 1024 * 1024;
		}
	}
	return true;
}


static double
median(std::vector<double> data)
{
	std::sort(data.begin(), data.end());
	return data[data.size() / 2];
}


} // namespace


status_t
Measure(BenchRun& run, int only, Progress progress, void* cookie)
{
	if (only < -1 || only >= kCount || run.workers == 0 || run.workers > 32)
		return B_BAD_VALUE;

	Fixture f;
	const int samples = run.quick ? 5 : 7;
	const bigtime_t duration = run.quick ? 15000 : 125000;
	run.results.clear();
	for (int i = 0; i < kCount; i++) {
		if (only != -1 && only != i)
			continue;
		if (progress != NULL && !progress(cookie, i, run))
			return B_CANCELED;
		if (!prepare(i, f) || batch(i, f, run.workers) <= 0)
			return B_ERROR;
		Result result = {};
		result.index = i;
		for (int n = 0; n < samples; n++) {
			double units = 0;
			bigtime_t start = system_time();
			bigtime_t elapsed;
			do {
				double work = batch(i, f, run.workers);
				if (work <= 0)
					return B_ERROR;
				units += work;
				elapsed = system_time() - start;
			} while (elapsed < duration);
			double value = kWorkloads[i].lowerIsBetter ? elapsed / units : units * 1e6 / elapsed;
			result.samples.push_back(value);
		}
		result.median = median(result.samples);
		std::vector<double> deviations;
		for (double value : result.samples)
			deviations.push_back(fabs(value - result.median));
		result.mad = median(deviations);
		run.results.push_back(result);
	}
	return B_OK;
}
