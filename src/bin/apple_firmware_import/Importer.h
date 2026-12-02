/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef IMPORTER_H
#define IMPORTER_H


#include <stdint.h>

#include <string>
#include <vector>

#include "ByteReader.h"
#include "FirmwareArchive.h"


enum FirmwareKind {
	kNoFirmware = 0,
	kWifiFirmware,
		// "brcm/brcmfmac<chip>-pcie.apple,<board>...": the firmware, its
		// NVRAM files, the regulatory and the transmit power tables
	kBluetoothFirmware,
		// "brcm/brcmbt<chip>-apple,<board>...": the firmware and its
		// "PTB" table
	kAOPCalibration,
		// "apple/aop-als-cal.bin": the calibration of the ambient light
		// sensor behind the always-on processor (the archive has the one of
		// the Mac it was made on)
	kISPCalibration
		// "apple/isp_<module>_<revision>XX.dat": the calibration files
		// ("setfiles") of the camera modules the image signal processor
		// may find; small, all of them
};

#define FIRMWARE_KIND_COUNT	4


/*!	Whether the archive's file \a name is firmware of a Broadcom Wi-Fi or
	Bluetooth module of this machine: of a board in \a boardTypes (the
	device tree's "brcm,board-type" values, as "apple,santorini"), or of any
	board if the list is empty; or the light sensor's or the camera's
	calibration. \a
	_fileName is the name without directory.
*/
FirmwareKind firmware_kind(const std::string& name,
	const std::vector<std::string>& boardTypes, std::string& _fileName);


struct ImportOptions {
	std::vector<std::string>	boardTypes;
	std::string					wifiDirectory;
	std::string					bluetoothDirectory;
	std::string					aopDirectory;
	std::string					ispDirectory;
	bool						dryRun;
	bool						verbose;

	ImportOptions() : dryRun(false), verbose(false) {}
};

struct ImportResult {
	std::vector<std::string>	files;
		// the paths of what is installed now
	uint32_t					wifiFiles;
	uint32_t					bluetoothFiles;
	uint32_t					aopFiles;
	uint32_t					ispFiles;
	uint64_t					bytes;
	bool						hadWifiImage;
		// a Wi-Fi firmware image of this machine was there before: its
		// driver has been able to start
	std::vector<std::string>	skipped;
		// what was left out, and why
	std::string					error;

	ImportResult()
		: wifiFiles(0), bluetoothFiles(0), aopFiles(0), ispFiles(0), bytes(0),
		hadWifiImage(false) {}
};


/*!	Copies the machine's firmware files out of the archive. Each directory
	gets all of its files or, if something fails on the way, none of the new
	ones under their final names: a driver never finds half a set. The
	firmware image itself (".bin") is the last to appear.
*/
bool import_firmware(const FirmwareArchive& archive, ByteReader& reader,
	const ImportOptions& options, ImportResult& result);


/*!	What is written down after an import, to skip the next one: what the
	archive looked like and which files came out of it.
*/
std::string make_stamp(const std::string& archiveIdentity,
	const std::vector<std::string>& boardTypes,
	const std::vector<std::string>& files);

/*!	Whether the stamp in \a stampPath is of this archive and these boards,
	and every file it lists is still there.
*/
bool stamp_is_current(const std::string& stampPath,
	const std::string& archiveIdentity,
	const std::vector<std::string>& boardTypes);

bool write_file_atomically(const std::string& path, const void* data,
	size_t size);
bool make_directories(const std::string& path);


#endif	// IMPORTER_H
