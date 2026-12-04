/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * nvram: prints the variables of an Apple Silicon Mac's NVRAM, which
 * /dev/misc/apple_nvram (apple_nvram) reads from the SPI flash. Read only:
 * there is no way to change a variable, here or in the driver.
 *
 * The formats are those Asahi Linux' apple-nvram crate reads (MIT,
 * github.com/WhatAmISupposedToPutHere/asahi-nvram: v3.rs, v1v2.rs), after
 * Apple's IONVRAMV3Handler (xnu): version 3, banks of 64 KiB, each a store
 * header "3VVN" and records of variables, the bank of the highest
 * generation the current one; versions 1 and 2, CHRP partitions "common"
 * and "system" of "name=value" strings in a bank of the name "nvram".
 */


#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <SupportDefs.h>


static const char* kDevice = "/dev/misc/apple_nvram";

// Variables that hold keys (macOS' saved Wi-Fi networks with their
// passwords, the Bluetooth link keys): their values are never printed.
static const char* kSecretVariables[] = {
	"preferred-networks",
	"current-network",
	"BluetoothUHEDevices",
	"BluetoothInfo",
};


struct Variable {
	bool			system;
	std::string		name;
	std::string		value;
};


static uint32
read32(const uint8* p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32)p[3] << 24);
}


static uint16
read16(const uint8* p)
{
	return p[0] | (p[1] << 8);
}


static uint32
crc32(const uint8* data, size_t length)
{
	uint32 crc = 0xffffffff;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320 & (0 - (crc & 1)));
	}
	return ~crc;
}


static uint32
adler32(const uint8* data, size_t length)
{
	uint32 a = 1, b = 0;
	for (size_t i = 0; i < length; i++) {
		a = (a + data[i]) % 65521;
		b = (b + a) % 65521;
	}
	return (b << 16) | a;
}


//	#pragma mark - version 3


static const size_t kV3BankSize = 0x10000;
static const size_t kV3StoreHeaderSize = 24;
static const size_t kV3VariableHeaderSize = 36;
static const uint16 kV3VariableData = 0x55aa;
static const uint8 kV3VariableAdded = 0x7f;
static const uint8 kAppleSystemGuid[16] = {
	0x40, 0xa0, 0xdd, 0xd2, 0x77, 0xf8, 0x43, 0x92,
	0xb4, 0xa3, 0x1e, 0x73, 0x04, 0x20, 0x65, 0x16 };


struct V3Bank {
	bool			valid;
	bool			empty;
	uint32			generation;
	std::vector<Variable> variables;
};


static V3Bank
parse_v3_bank(const uint8* bank, size_t size)
{
	V3Bank result = { false, false, 0, {} };
	if (memcmp(bank, "3VVN", 4) != 0 || bank[14] != 1) {
		result.empty = true;
		for (size_t i = 0; i < size; i++) {
			if (bank[i] != 0xff) {
				result.empty = false;
				break;
			}
		}
		return result;
	}
	size_t storeSize = read32(bank + 4);
	if (storeSize > size)
		storeSize = size;
	result.generation = read32(bank + 8);

	size_t offset = kV3StoreHeaderSize;
	while (offset + kV3VariableHeaderSize < storeSize) {
		const uint8* header = bank + offset;
		bool empty = true;
		for (size_t i = 0; i < kV3VariableHeaderSize; i++) {
			if (header[i] != 0 && header[i] != 0xff) {
				empty = false;
				break;
			}
		}
		if (empty)
			break;
		if (read16(header) != kV3VariableData)
			break;
		uint8 state = header[2];
		uint32 nameSize = read32(header + 8);
		uint32 dataSize = read32(header + 12);
		const uint8* guid = header + 16;
		uint32 crc = read32(header + 32);
		if (nameSize == 0
			|| offset + kV3VariableHeaderSize + (uint64)nameSize + dataSize
				> storeSize) {
			break;
		}
		const uint8* name = header + kV3VariableHeaderSize;
		const uint8* data = name + nameSize;
		if (crc32(data, dataSize) != crc)
			return result;
		if (state == kV3VariableAdded) {
			Variable variable;
			variable.system = memcmp(guid, kAppleSystemGuid, 16) == 0;
			variable.name.assign((const char*)name, strnlen(
				(const char*)name, nameSize));
			variable.value.assign((const char*)data, dataSize);
			// a later record of the same name is newer
			for (size_t i = 0; i < result.variables.size(); i++) {
				if (result.variables[i].name == variable.name
					&& result.variables[i].system == variable.system) {
					result.variables.erase(result.variables.begin() + i);
					break;
				}
			}
			result.variables.push_back(variable);
		}
		offset += kV3VariableHeaderSize + nameSize + dataSize;
	}
	result.valid = true;
	return result;
}


static bool
parse_v3(const uint8* data, size_t size, std::vector<Variable>& variables,
	bool verbose)
{
	int active = -1;
	uint32 maxGeneration = 0;
	std::vector<V3Bank> banks;
	for (size_t offset = 0; offset + kV3BankSize <= size;
			offset += kV3BankSize) {
		banks.push_back(parse_v3_bank(data + offset, kV3BankSize));
		const V3Bank& bank = banks.back();
		if (bank.valid && (active < 0 || bank.generation > maxGeneration)) {
			active = banks.size() - 1;
			maxGeneration = bank.generation;
		}
	}
	if (active < 0)
		return false;
	if (verbose) {
		for (size_t i = 0; i < banks.size(); i++) {
			printf("# bank %zu: %s", i, banks[i].valid ? "" : banks[i].empty
				? "empty\n" : "not readable\n");
			if (banks[i].valid) {
				printf("generation %" B_PRIu32 ", %zu variables%s\n",
					banks[i].generation, banks[i].variables.size(),
					(int)i == active ? " (current)" : "");
			}
		}
	}
	variables = banks[active].variables;
	return true;
}


//	#pragma mark - versions 1 and 2


static uint8
chrp_checksum(const uint8* header)
{
	// the bytes of the header but the checksum, added with end-around carry
	uint32 sum = header[0];
	for (int i = 2; i < 16; i++) {
		sum += header[i];
		sum = (sum & 0xff) + (sum >> 8);
	}
	return (uint8)sum;
}


static bool
parse_chrp_section(const uint8* section, size_t available, bool& _system,
	std::vector<Variable>& variables, size_t& _size)
{
	if (available < 16 || chrp_checksum(section) != section[1])
		return false;
	_size = (size_t)read16(section + 2) * 16;
	if (_size < 16 || _size > available)
		return false;
	char name[13] = {};
	memcpy(name, section + 4, 12);
	if (strcmp(name, "common") == 0)
		_system = false;
	else if (strcmp(name, "system") == 0)
		_system = true;
	else
		return false;

	const uint8* p = section + 16;
	const uint8* end = section + _size;
	while (p < end) {
		const uint8* zero = (const uint8*)memchr(p, 0, end - p);
		if (zero == NULL || zero == p)
			break;
		const uint8* equals = (const uint8*)memchr(p, '=', zero - p);
		if (equals == NULL)
			break;
		Variable variable;
		variable.system = _system;
		variable.name.assign((const char*)p, equals - p);
		// 0xff n: n & 0x7f bytes of 0 (or of 0xff with bit 7)
		for (const uint8* v = equals + 1; v < zero; v++) {
			if (*v == 0xff && v + 1 < zero) {
				uint8 count = v[1];
				variable.value.append(count & 0x7f,
					(count & 0x80) != 0 ? '\xff' : '\0');
				v++;
			} else
				variable.value.push_back((char)*v);
		}
		variables.push_back(variable);
		p = zero + 1;
	}
	return true;
}


static bool
parse_v1v2(const uint8* data, size_t size, std::vector<Variable>& variables,
	bool verbose)
{
	// banks of 8 KiB or more; the one of the highest generation
	int best = -1;
	uint32 bestGeneration = 0;
	std::vector<Variable> bestVariables;
	for (size_t bankSize = 0x2000; bankSize <= 0x10000 && best < 0;
			bankSize *= 2) {
		for (size_t offset = 0; offset + bankSize <= size;
				offset += bankSize) {
			const uint8* bank = data + offset;
			char name[13] = {};
			memcpy(name, bank + 4, 12);
			if (chrp_checksum(bank) != bank[1] || strcmp(name, "nvram") != 0)
				continue;
			std::vector<Variable> bankVariables;
			size_t firstSize, secondSize;
			bool firstSystem, secondSystem;
			if (!parse_chrp_section(bank + 32, bankSize - 32, firstSystem,
					bankVariables, firstSize)
				|| !parse_chrp_section(bank + 32 + firstSize,
					bankSize - 32 - firstSize, secondSystem, bankVariables,
					secondSize)
				|| firstSystem == secondSystem) {
				continue;
			}
			if (adler32(bank + 20, 12 + firstSize + secondSize)
					!= read32(bank + 16)) {
				continue;
			}
			uint32 generation = read32(bank + 20);
			if (verbose) {
				printf("# bank at %#zx: version 1/2, generation %" B_PRIu32
					", %zu variables\n", offset, generation,
					bankVariables.size());
			}
			if (best < 0 || generation > bestGeneration) {
				best = offset / bankSize;
				bestGeneration = generation;
				bestVariables = bankVariables;
			}
		}
	}
	if (best < 0)
		return false;
	variables = bestVariables;
	return true;
}


//	#pragma mark -


static std::string
printable(const std::string& value, bool hex)
{
	std::string result;
	char buffer[8];
	for (size_t i = 0; i < value.size(); i++) {
		uint8 c = (uint8)value[i];
		if (!hex && c >= 0x20 && c < 0x7f && c != '%')
			result.push_back((char)c);
		else {
			snprintf(buffer, sizeof(buffer), "%%%02x", c);
			result += buffer;
		}
	}
	return result;
}


static std::string
shown(const Variable& variable, bool hex)
{
	for (size_t i = 0; i < sizeof(kSecretVariables) / sizeof(char*); i++) {
		if (variable.name == kSecretVariables[i]) {
			char text[64];
			snprintf(text, sizeof(text), "<%zu bytes of keys, not shown>",
				variable.value.size());
			return text;
		}
	}
	return printable(variable.value, hex);
}


static void
usage(int status)
{
	fprintf(status == 0 ? stdout : stderr,
		"usage: nvram [-p] [-x] [-v] [-f file] [name...]\n"
		"Prints the variables of the Mac's NVRAM (read only: nothing can be "
		"changed). The values of those that hold keys (saved Wi-Fi networks, "
		"Bluetooth pairings) are not shown.\n"
		"  -p        all variables (the default without names)\n"
		"  -x        values as hexadecimal escapes only\n"
		"  -v        the banks and each variable's kind (common or system)\n"
		"  -f file   read a saved copy of the NVRAM partition instead of %s\n"
		"  name      print only these variables (\"system:name\" for a "
		"system one)\n", kDevice);
	exit(status);
}


int
main(int argc, char** argv)
{
	bool hex = false;
	bool verbose = false;
	const char* path = kDevice;
	int option;
	while ((option = getopt(argc, argv, "pxvf:h")) != -1) {
		switch (option) {
			case 'p':
				break;
			case 'x':
				hex = true;
				break;
			case 'v':
				verbose = true;
				break;
			case 'f':
				path = optarg;
				break;
			case 'h':
				usage(0);
			default:
				usage(1);
		}
	}

	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "nvram: %s: %s\n", path, strerror(errno));
		return 1;
	}
	std::vector<uint8> data;
	uint8 buffer[65536];
	ssize_t bytesRead;
	while ((bytesRead = read(fd, buffer, sizeof(buffer))) > 0)
		data.insert(data.end(), buffer, buffer + bytesRead);
	close(fd);
	if (bytesRead < 0) {
		fprintf(stderr, "nvram: reading %s: %s\n", path, strerror(errno));
		return 1;
	}

	std::vector<Variable> variables;
	if (!parse_v3(data.data(), data.size(), variables, verbose)
		&& !parse_v1v2(data.data(), data.size(), variables, verbose)) {
		fprintf(stderr, "nvram: %s holds no NVRAM this tool knows (%zu "
			"bytes)\n", path, data.size());
		return 1;
	}

	int status = 0;
	if (optind >= argc) {
		for (size_t i = 0; i < variables.size(); i++) {
			const Variable& variable = variables[i];
			printf("%s%s\t%s\n", verbose ? (variable.system ? "system:"
					: "common:") : "", variable.name.c_str(),
				shown(variable, hex).c_str());
		}
		return 0;
	}
	for (int i = optind; i < argc; i++) {
		const char* name = argv[i];
		bool system = false;
		bool anyKind = true;
		if (strncmp(name, "system:", 7) == 0) {
			name += 7;
			system = true;
			anyKind = false;
		} else if (strncmp(name, "common:", 7) == 0) {
			name += 7;
			anyKind = false;
		}
		bool found = false;
		for (size_t j = 0; j < variables.size(); j++) {
			const Variable& variable = variables[j];
			if (variable.name == name
				&& (anyKind || variable.system == system)) {
				printf("%s\t%s\n", argv[i], shown(variable, hex).c_str());
				found = true;
				break;
			}
		}
		if (!found) {
			fprintf(stderr, "nvram: %s: no such variable\n", argv[i]);
			status = 1;
		}
	}
	return status;
}
