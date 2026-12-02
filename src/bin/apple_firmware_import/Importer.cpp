/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Importer.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>


static const uint64_t kMaxFileSize = 64 * 1024 * 1024;
static const char* const kStagingName = ".import";
static const char* const kStampHeader = "apple_firmware_import 3";
	// 2: with the light sensor's calibration, 3: with the camera's (an
	// import of an earlier version left them out, and is done again)
static const char* const kAOPCalibrationName = "apple/aop-als-cal.bin";


static bool
starts_with(const std::string& string, const char* prefix)
{
	return string.compare(0, strlen(prefix), prefix) == 0;
}


static bool
ends_with(const std::string& string, const char* suffix)
{
	size_t length = strlen(suffix);
	return string.length() >= length
		&& string.compare(string.length() - length, length, suffix) == 0;
}


FirmwareKind
firmware_kind(const std::string& name,
	const std::vector<std::string>& boardTypes, std::string& _fileName)
{
	if (name == kAOPCalibrationName) {
		_fileName = name.substr(name.find('/') + 1);
		return kAOPCalibration;
	}
	if (starts_with(name, "apple/isp_") && ends_with(name, ".dat")) {
		std::string fileName = name.substr(6);
		if (fileName.find('/') != std::string::npos)
			return kNoFirmware;
		_fileName = fileName;
		return kISPCalibration;
	}
	if (!starts_with(name, "brcm/"))
		return kNoFirmware;
	std::string fileName = name.substr(5);
	if (fileName.empty() || fileName.find('/') != std::string::npos
		|| fileName[0] == '.') {
		return kNoFirmware;
	}

	FirmwareKind kind;
	if (starts_with(fileName, "brcmfmac"))
		kind = kWifiFirmware;
	else if (starts_with(fileName, "brcmbt"))
		kind = kBluetoothFirmware;
	else
		return kNoFirmware;

	if (!boardTypes.empty()) {
		// "...apple,santorini-RASP-m.txt", "...apple,santorini.bin":
		// the board's name ends at the next '-' or '.'
		size_t start = fileName.find("apple,");
		if (start == std::string::npos)
			return kNoFirmware;
		size_t end = fileName.find_first_of("-.", start);
		if (end == std::string::npos)
			return kNoFirmware;
		std::string board = fileName.substr(start, end - start);
		if (std::find(boardTypes.begin(), boardTypes.end(), board)
				== boardTypes.end()) {
			return kNoFirmware;
		}
	}

	_fileName = fileName;
	return kind;
}


bool
make_directories(const std::string& path)
{
	for (size_t i = 1; i <= path.length(); i++) {
		if (i < path.length() && path[i] != '/')
			continue;
		std::string part = path.substr(0, i);
		if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST)
			return false;
	}
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}


static bool
write_file(const std::string& path, const void* _data, size_t size)
{
	int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return false;

	const uint8_t* data = (const uint8_t*)_data;
	bool ok = true;
	while (ok && size > 0) {
		ssize_t written = write(fd, data, size);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			ok = false;
		else {
			data += written;
			size -= written;
		}
	}
	if (ok && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS)
		ok = false;
	if (close(fd) != 0)
		ok = false;
	if (!ok)
		unlink(path.c_str());
	return ok;
}


bool
write_file_atomically(const std::string& path, const void* data, size_t size)
{
	std::string temporary = path + ".tmp";
	if (!write_file(temporary, data, size))
		return false;
	if (rename(temporary.c_str(), path.c_str()) != 0) {
		unlink(temporary.c_str());
		return false;
	}
	return true;
}


/*!	Removes the staging directory and what an earlier run left in it. */
static void
remove_staging(const std::string& staging)
{
	DIR* directory = opendir(staging.c_str());
	if (directory == NULL)
		return;
	while (struct dirent* entry = readdir(directory)) {
		if (strcmp(entry->d_name, ".") == 0
			|| strcmp(entry->d_name, "..") == 0) {
			continue;
		}
		unlink((staging + "/" + entry->d_name).c_str());
	}
	closedir(directory);
	rmdir(staging.c_str());
}


namespace {

struct Item {
	FirmwareKind					kind;
	std::string						fileName;
	const FirmwareArchive::Entry*	data;
};

/*!	The firmware image is what a driver asks for first: it comes last. */
struct ImageLast {
	bool operator()(const Item& a, const Item& b) const
	{
		bool aImage = ends_with(a.fileName, ".bin");
		bool bImage = ends_with(b.fileName, ".bin");
		if (aImage != bImage)
			return bImage;
		return a.fileName < b.fileName;
	}
};

}	// namespace


bool
import_firmware(const FirmwareArchive& archive, ByteReader& reader,
	const ImportOptions& options, ImportResult& result)
{
	std::vector<Item> items;
	const std::vector<FirmwareArchive::Entry>& entries = archive.Entries();
	for (size_t i = 0; i < entries.size(); i++) {
		Item item;
		item.kind = firmware_kind(entries[i].name, options.boardTypes,
			item.fileName);
		if (item.kind == kNoFirmware)
			continue;
		if ((item.kind == kWifiFirmware && options.wifiDirectory.empty())
			|| (item.kind == kBluetoothFirmware
				&& options.bluetoothDirectory.empty())
			|| (item.kind == kAOPCalibration
				&& options.aopDirectory.empty())
			|| (item.kind == kISPCalibration
				&& options.ispDirectory.empty())) {
			continue;
		}

		// One odd file is no reason to leave the machine without Wi-Fi.
		item.data = archive.Resolve(entries[i]);
		if (item.data == NULL) {
			result.skipped.push_back("\"" + entries[i].name
				+ "\" is a link to a file the archive does not have");
			continue;
		}
		if (item.data->size == 0 || item.data->size > kMaxFileSize) {
			result.skipped.push_back("\"" + entries[i].name
				+ "\" is empty or too large to be firmware");
			continue;
		}
		items.push_back(item);
	}
	std::sort(items.begin(), items.end(), ImageLast());

	const std::string directories[FIRMWARE_KIND_COUNT] = {
		options.wifiDirectory, options.bluetoothDirectory,
		options.aopDirectory, options.ispDirectory
	};
	const FirmwareKind kinds[FIRMWARE_KIND_COUNT] = { kWifiFirmware,
		kBluetoothFirmware, kAOPCalibration, kISPCalibration };
	struct Counter {
		static void Count(ImportResult& result, FirmwareKind kind)
		{
			if (kind == kWifiFirmware)
				result.wifiFiles++;
			else if (kind == kBluetoothFirmware)
				result.bluetoothFiles++;
			else if (kind == kAOPCalibration)
				result.aopFiles++;
			else
				result.ispFiles++;
		}
	};

	for (size_t i = 0; i < items.size(); i++) {
		struct stat st;
		if (items[i].kind == kWifiFirmware
			&& ends_with(items[i].fileName, ".bin")
			&& stat((options.wifiDirectory + "/" + items[i].fileName).c_str(),
				&st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
			result.hadWifiImage = true;
		}
	}

	if (options.dryRun) {
		for (size_t i = 0; i < items.size(); i++) {
			const std::string& directory = directories[items[i].kind - 1];
			result.files.push_back(directory + "/" + items[i].fileName);
			result.bytes += items[i].data->size;
			Counter::Count(result, items[i].kind);
		}
		return true;
	}

	// Everything goes into a directory next to its place first (the same
	// volume), and only when all of it is there do the files get their
	// names.
	bool ok = true;
	for (int d = 0; d < FIRMWARE_KIND_COUNT && ok; d++) {
		bool any = false;
		for (size_t i = 0; i < items.size() && !any; i++)
			any = items[i].kind == kinds[d];
		if (!any)
			continue;

		std::string staging = directories[d] + "/" + kStagingName;
		remove_staging(staging);
		if (!make_directories(staging)) {
			result.error = "cannot create \"" + staging + "\": "
				+ strerror(errno);
			ok = false;
			break;
		}

		std::vector<uint8_t> data;
		for (size_t i = 0; i < items.size() && ok; i++) {
			if (items[i].kind != kinds[d])
				continue;
			data.resize(items[i].data->size);
			if (!reader.ReadAt(items[i].data->offset, data.data(),
					data.size())) {
				result.error = "cannot read \"" + items[i].fileName
					+ "\" from the archive";
				ok = false;
			} else if (!write_file(staging + "/" + items[i].fileName,
					data.data(), data.size())) {
				result.error = "cannot write \"" + staging + "/"
					+ items[i].fileName + "\": " + strerror(errno);
				ok = false;
			}
		}
	}

	for (size_t i = 0; i < items.size() && ok; i++) {
		const std::string& directory = directories[items[i].kind - 1];
		std::string from = directory + "/" + kStagingName + "/"
			+ items[i].fileName;
		std::string to = directory + "/" + items[i].fileName;
		if (rename(from.c_str(), to.c_str()) != 0) {
			result.error = "cannot move \"" + from + "\": " + strerror(errno);
			ok = false;
			break;
		}
		result.files.push_back(to);
		result.bytes += items[i].data->size;
		Counter::Count(result, items[i].kind);
	}

	for (int d = 0; d < FIRMWARE_KIND_COUNT; d++) {
		if (!directories[d].empty())
			remove_staging(directories[d] + "/" + kStagingName);
	}
	return ok;
}


//	#pragma mark - stamp


std::string
make_stamp(const std::string& archiveIdentity,
	const std::vector<std::string>& boardTypes,
	const std::vector<std::string>& files)
{
	std::string stamp = kStampHeader;
	stamp += "\narchive " + archiveIdentity + "\nboards";
	for (size_t i = 0; i < boardTypes.size(); i++)
		stamp += " " + boardTypes[i];
	stamp += "\n";
	for (size_t i = 0; i < files.size(); i++)
		stamp += "file " + files[i] + "\n";
	return stamp;
}


bool
stamp_is_current(const std::string& stampPath,
	const std::string& archiveIdentity,
	const std::vector<std::string>& boardTypes)
{
	FILE* file = fopen(stampPath.c_str(), "r");
	if (file == NULL)
		return false;
	std::string contents;
	char buffer[4096];
	size_t bytesRead;
	while ((bytesRead = fread(buffer, 1, sizeof(buffer), file)) > 0) {
		contents.append(buffer, bytesRead);
		if (contents.length() > 4 * 1024 * 1024)
			break;
	}
	fclose(file);

	std::string expected = make_stamp(archiveIdentity, boardTypes,
		std::vector<std::string>());
	if (contents.compare(0, expected.length(), expected) != 0)
		return false;

	// the files it names have to be there still
	uint32_t count = 0;
	size_t start = expected.length();
	while (start < contents.length()) {
		size_t end = contents.find('\n', start);
		if (end == std::string::npos)
			return false;
				// cut off: the stamp was not written to its end
		std::string line = contents.substr(start, end - start);
		start = end + 1;
		if (!starts_with(line, "file "))
			return false;
		struct stat st;
		if (stat(line.c_str() + 5, &st) != 0 || !S_ISREG(st.st_mode)
			|| st.st_size == 0) {
			return false;
		}
		count++;
	}
	return count > 0;
}
