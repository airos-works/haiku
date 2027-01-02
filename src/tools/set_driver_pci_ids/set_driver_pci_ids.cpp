/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Collect PCI and USB tables from a legacy driver for the kernel's hardware
	check. See driver_pci_ids.h and driver_usb_ids.h.
*/


#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include <fs_attr.h>
#include <TypeConstants.h>

#include <driver_pci_ids.h>
#include <driver_usb_ids.h>


// The parts of ELF that are needed. Only 64 bit, little endian files are read;
// other drivers get no attribute, that is, they are always loaded.

struct ElfHeader {
	uint8_t		ident[16];
	uint16_t	type;
	uint16_t	machine;
	uint32_t	version;
	uint64_t	entry;
	uint64_t	programHeaderOffset;
	uint64_t	sectionHeaderOffset;
	uint32_t	flags;
	uint16_t	headerSize;
	uint16_t	programHeaderSize;
	uint16_t	programHeaderCount;
	uint16_t	sectionHeaderSize;
	uint16_t	sectionCount;
	uint16_t	stringSection;
};

struct ElfSection {
	uint32_t	name;
	uint32_t	type;
	uint64_t	flags;
	uint64_t	address;
	uint64_t	offset;
	uint64_t	size;
	uint32_t	link;
	uint32_t	info;
	uint64_t	alignment;
	uint64_t	entrySize;
};

struct ElfSymbol {
	uint32_t	name;
	uint8_t		info;
	uint8_t		other;
	uint16_t	section;
	uint64_t	value;
	uint64_t	size;
};

struct ElfRela {
	uint64_t	offset;
	uint64_t	info;
	int64_t		addend;
};

enum {
	kTypeNoBits			= 8,
	kTypeRela			= 4,
	kFlagAllocated		= 2,

	kMachineX86_64		= 62,
	kMachineARM64		= 183,
	kMachineRISCV		= 243
};

// driver_pci_ids_table as it is in the file
struct Table {
	uint32_t	magic;
	uint32_t	entrySize;
	uint64_t	format;
	uint64_t	entries;
	uint64_t	count;
};


static const char* sPath;


static void
fail(const char* message)
{
	fprintf(stderr, "set_driver_pci_ids: %s: %s\n", sPath, message);
	exit(1);
}


class Driver {
public:
	Driver(const std::vector<uint8_t>& file)
		:
		fFile(file)
	{
		const ElfHeader* header = _At<ElfHeader>(0);
		if (header->sectionHeaderSize != sizeof(ElfSection))
			fail("unexpected section header size");
		fMachine = header->machine;
		fSections = _At<ElfSection>(header->sectionHeaderOffset,
			header->sectionCount);
		fSectionCount = header->sectionCount;
		if (header->stringSection >= fSectionCount)
			fail("no section names");
		fNames = &fSections[header->stringSection];
	}

	const ElfSection* FindSection(const char* name) const
	{
		for (size_t i = 0; i < fSectionCount; i++) {
			if (_String(fNames->offset + fSections[i].name) == name)
				return &fSections[i];
		}
		return NULL;
	}

	const uint8_t* DataAt(uint64_t address, uint64_t size) const
	{
		return _At<uint8_t>(_OffsetFor(address, size), size);
	}

	std::string StringAt(uint64_t address) const
	{
		return _String(_OffsetFor(address, 1));
	}

	/*!	Returns the value of the pointer at \a address, as the relocations
		will set it for an image loaded at 0.
	*/
	uint64_t PointerAt(uint64_t address) const
	{
		for (size_t i = 0; i < fSectionCount; i++) {
			const ElfSection& section = fSections[i];
			if (section.type != kTypeRela
				|| (section.flags & kFlagAllocated) == 0) {
				continue;
			}

			const size_t count = section.size / sizeof(ElfRela);
			const ElfRela* relocations
				= _At<ElfRela>(section.offset, count);
			for (size_t k = 0; k < count; k++) {
				if (relocations[k].offset == address)
					return _Resolve(section, relocations[k]);
			}
		}

		fail("a pointer of a table has no relocation");
		return 0;
	}

private:
	template<typename Type>
	const Type* _At(uint64_t offset, uint64_t count = 1) const
	{
		if (offset > fFile.size()
			|| count > (fFile.size() - offset) / sizeof(Type)) {
			fail("file is too short");
		}
		return (const Type*)(&fFile[0] + offset);
	}

	std::string _String(uint64_t offset) const
	{
		if (offset >= fFile.size())
			fail("file is too short");
		const char* string = (const char*)&fFile[0] + offset;
		return std::string(string, strnlen(string, fFile.size() - offset));
	}

	uint64_t _OffsetFor(uint64_t address, uint64_t size) const
	{
		for (size_t i = 0; i < fSectionCount; i++) {
			const ElfSection& section = fSections[i];
			if ((section.flags & kFlagAllocated) != 0
				&& section.type != kTypeNoBits && address >= section.address
				&& address - section.address < section.size
				&& size <= section.size - (address - section.address)) {
				return section.offset + (address - section.address);
			}
		}

		fail("a table is not in the data of the file");
		return 0;
	}

	uint64_t _Resolve(const ElfSection& section,
		const ElfRela& relocation) const
	{
		const uint32_t type = (uint32_t)relocation.info;
		const uint32_t symbolIndex = (uint32_t)(relocation.info >> 32);

		uint32_t relative;
		uint32_t absolute;
		switch (fMachine) {
			case kMachineX86_64:
				relative = 8;
				absolute = 1;
				break;
			case kMachineARM64:
				relative = 1027;
				absolute = 257;
				break;
			case kMachineRISCV:
				relative = 3;
				absolute = 2;
				break;
			default:
				fail("unknown architecture");
				return 0;
		}

		if (type == relative)
			return relocation.addend;
		if (type != absolute || section.link >= fSectionCount)
			fail("unexpected relocation in a table");

		const ElfSection& symbols = fSections[section.link];
		if (symbolIndex >= symbols.size / sizeof(ElfSymbol))
			fail("invalid symbol index");
		const ElfSymbol* symbol
			= _At<ElfSymbol>(symbols.offset, symbolIndex + 1) + symbolIndex;
		if (symbol->section == 0)
			fail("a table is not in this file");
		return symbol->value + relocation.addend;
	}

private:
	const std::vector<uint8_t>&	fFile;
	uint16_t					fMachine;
	const ElfSection*			fSections;
	size_t						fSectionCount;
	const ElfSection*			fNames;
};


/*!	Where to find a value in an entry, or the value for all entries. */
struct Field {
	Field()
		:
		size(0),
		offset(0),
		shift(0),
		half(false),
		constant(0),
		valid(false)
	{
	}

	uint32_t Get(const uint8_t* entry) const
	{
		if (size == 0)
			return constant;

		uint32_t value = 0;
		memcpy(&value, entry + offset, size);
		return (value >> shift) & (shift != 0 || half ? 0xffff : 0xffffffff);
	}

	size_t		size;
	size_t		offset;
	int			shift;
	bool		half;
	uint32_t	constant;
	bool		valid;
};


static void
parse_format(const std::string& format, size_t entrySize, Field& vendor,
	Field& device)
{
	size_t offset = 0;
	size_t position = 0;
	while (position < format.length()) {
		size_t end = std::min(format.find(';', position), format.length());
		std::string item = format.substr(position, end - position);
		position = end + 1;
		if (item.empty())
			continue;

		const size_t colon = item.find(':');
		if (colon == std::string::npos)
			fail("invalid format of a table");
		const std::string type = item.substr(0, colon);
		const std::string name = item.substr(colon + 1);

		if (type == "T") {
			const size_t equals = name.find('=');
			if (equals == std::string::npos)
				fail("invalid constant in the format of a table");
			Field field;
			field.constant = strtoul(name.c_str() + equals + 1, NULL, 0);
			field.valid = true;
			if (name.compare(0, equals, "vendor") == 0)
				vendor = field;
			else if (name.compare(0, equals, "device") == 0)
				device = field;
			continue;
		}

		size_t size;
		if (type == "U8" || type == "V8")
			size = 1;
		else if (type == "U16" || type == "V16" || type == "G16"
			|| type == "L16" || type == "M16")
			size = 2;
		else if (type == "U32" || type == "V32" || type == "W32")
			size = 4;
		else if (type == "D" || type == "Z" || type == "P")
			size = 8;
		else {
			fail("unknown type in the format of a table");
			return;
		}

		offset = (offset + size - 1) / size * size;
		if (offset + size > entrySize)
			fail("the format of a table does not fit its entries");

		Field field;
		field.size = size;
		field.offset = offset;
		field.valid = true;
		offset += size;

		if (type == "W32") {
			// two IDs in one value, the first one is the lower half
			if (name != "vendor/device")
				continue;
			field.half = true;
			vendor = field;
			field.shift = 16;
			device = field;
		} else if (name == "vendor" || name == "device") {
			if (size != 2 && size != 4)
				fail("unexpected size of an ID");
			field.half = false;
			(name == "vendor" ? vendor : device) = field;
		}
	}

	if (!vendor.valid || !device.valid)
		fail("a table has no vendor or device IDs");
}


static bool
operator<(const driver_pci_id& a, const driver_pci_id& b)
{
	return a.vendor != b.vendor ? a.vendor < b.vendor : a.device < b.device;
}


static bool
operator==(const driver_pci_id& a, const driver_pci_id& b)
{
	return a.vendor == b.vendor && a.device == b.device;
}


// usb_support_descriptor in a little-endian 64-bit driver.
struct UsbId {
	uint8_t deviceClass, subclass, protocol, padding;
	uint16_t vendor, product;
};


static void
collect_usb(const Driver& driver, std::vector<UsbId>& usb)
{
	const ElfSection* section = driver.FindSection(DRIVER_USB_IDS_SECTION);
	if (section == NULL || section->size == 0 || section->size % sizeof(Table) != 0)
		fail("does not declare any USB IDs");

	for (uint64_t offset = 0; offset < section->size; offset += sizeof(Table)) {
		const uint64_t address = section->address + offset;
		Table table;
		memcpy(&table, driver.DataAt(address, sizeof(Table)), sizeof(Table));
		if (table.magic != DRIVER_PCI_IDS_MAGIC || table.entrySize == 0
			|| table.count == 0 || table.count > DRIVER_USB_IDS_MAX) {
			fail("invalid USB table");
		}
		const std::string format = driver.StringAt(driver.PointerAt(
			address + offsetof(Table, format)));
		const uint8_t* entries = driver.DataAt(driver.PointerAt(
			address + offsetof(Table, entries)), table.count * table.entrySize);
		Field vendor, product;
		if (format == "native") {
			if (table.entrySize != sizeof(UsbId))
				fail("invalid USB descriptor size");
		} else if (format == "freebsd") {
			if (table.entrySize != 32)
				fail("invalid FreeBSD USB ID size");
		} else
			parse_format(format, table.entrySize, vendor, product);

		for (size_t i = 0; i < table.count; i++) {
			const uint8_t* entry = entries + i * table.entrySize;
			UsbId id = {};
			if (format == "native")
				memcpy(&id, entry, sizeof(id));
			else if (format == "freebsd") {
				// usb_device_id starts with match flags, vendor and product.
				// Additional constraints can only narrow the driver's match.
				if ((entry[0] & 3) != 3)
					fail("FreeBSD USB entry without vendor and product");
				memcpy(&id.vendor, entry + 2, 2);
				memcpy(&id.product, entry + 4, 2);
			} else {
				id.vendor = vendor.Get(entry);
				id.product = product.Get(entry);
			}
			usb.push_back(id);
		}
	}
}


static void
write_usb(int fd, const std::vector<UsbId>& usb,
	const std::vector<driver_pci_id>& pci, uint32 flags)
{
	if (usb.empty() || usb.size() + pci.size() > DRIVER_USB_IDS_MAX)
		fail("invalid number of USB and PCI IDs");
	driver_usb_ids_header header = {DRIVER_USB_IDS_MAGIC, flags, (uint16)usb.size(),
		(uint16)pci.size()};
	size_t usbBytes = usb.size() * sizeof(UsbId);
	size_t pciBytes = pci.size() * sizeof(driver_pci_id);
	std::vector<uint8_t> data(sizeof(header) + usbBytes + pciBytes);
	memcpy(&data[0], &header, sizeof(header));
	memcpy(&data[sizeof(header)], &usb[0], usbBytes);
	if (pciBytes != 0)
		memcpy(&data[sizeof(header) + usbBytes], &pci[0], pciBytes);
	fs_remove_attr(fd, DRIVER_PCI_IDS_ATTRIBUTE);
	fs_remove_attr(fd, DRIVER_USB_IDS_ATTRIBUTE);
	if (fs_write_attr(fd, DRIVER_USB_IDS_ATTRIBUTE, B_RAW_TYPE, 0, &data[0],
			data.size()) != (ssize_t)data.size()) {
		fail("could not write USB IDs");
	}
}


int
main(int argc, char** argv)
{
	const bool print = argc == 3 && strcmp(argv[1], "-p") == 0;
	const bool usbOnly = argc == 3 && strcmp(argv[1], "-u") == 0;
	const bool sdio = argc == 3 && strcmp(argv[1], "-s") == 0;
	const bool both = sdio || (argc == 3 && strcmp(argv[1], "-b") == 0);
	if (argc != 2 && !print && !usbOnly && !both) {
		fprintf(stderr, "usage: %s [-p | -u | -b | -s] <driver>\n"
			"Puts the PCI IDs the driver declares in an attribute, or only "
			"prints them (-p). Use -u for USB, -b for USB and PCI, -s for USB, "
			"PCI and SDIO.\n", argv[0]);
		return 1;
	}
	sPath = argv[argc - 1];

	// read the file
	int fd = open(sPath, print ? O_RDONLY : O_RDWR);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0)
		fail(strerror(errno));

	std::vector<uint8_t> file(st.st_size);
	for (size_t done = 0; done < file.size();) {
		ssize_t bytesRead = read(fd, &file[done], file.size() - done);
		if (bytesRead <= 0)
			fail("could not read the file");
		done += bytesRead;
	}

	if (file.size() < sizeof(ElfHeader) || memcmp(&file[0], "\177ELF", 4) != 0)
		fail("not an ELF file");
	if (file[4] != 2 || file[5] != 1)
		return 0;

	// collect the IDs
	Driver driver(file);
	std::vector<UsbId> usb;
	if (usbOnly || both) {
		collect_usb(driver, usb);
		if (usbOnly) {
			write_usb(fd, usb, std::vector<driver_pci_id>(), 0);
			return 0;
		}
	}

	const ElfSection* section = driver.FindSection(DRIVER_PCI_IDS_SECTION);
	if (section == NULL || section->size == 0
		|| section->size % sizeof(Table) != 0) {
		fail("does not declare any PCI IDs");
	}

	std::vector<driver_pci_id> ids;
	for (uint64_t offset = 0; offset < section->size;
			offset += sizeof(Table)) {
		const uint64_t address = section->address + offset;
		Table table;
		memcpy(&table, driver.DataAt(address, sizeof(Table)), sizeof(Table));
		if (table.magic != DRIVER_PCI_IDS_MAGIC || table.entrySize == 0
			|| table.count == 0 || table.count > 0xffff) {
			fail("invalid table");
		}

		Field vendor;
		Field device;
		parse_format(driver.StringAt(driver.PointerAt(
			address + offsetof(Table, format))), table.entrySize, vendor,
			device);

		const uint8_t* entries = driver.DataAt(driver.PointerAt(
			address + offsetof(Table, entries)), table.count * table.entrySize);
		for (uint64_t i = 0; i < table.count; i++) {
			const uint8_t* entry = entries + i * table.entrySize;
			const uint32_t vendorID = vendor.Get(entry);
			const uint32_t deviceID = device.Get(entry);
			if (vendorID == 0 && deviceID == 0) {
				// the end of the table
				continue;
			}
			if (vendorID == 0 || (vendorID > 0xffff && vendorID != ~(uint32)0)
				|| (deviceID > 0xffff && deviceID != ~(uint32)0)) {
				fail("invalid ID in a table");
			}

			driver_pci_id id;
			id.vendor = vendorID;
			id.device = deviceID;
			ids.push_back(id);
		}
	}

	if (ids.empty())
		fail("the tables are empty");
	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

	if (both) {
		write_usb(fd, usb, ids, sdio ? DRIVER_CHECK_MMC : 0);
		return 0;
	}

	if (print) {
		for (size_t i = 0; i < ids.size(); i++)
			printf("%04x:%04x\n", ids[i].vendor, ids[i].device);
		return 0;
	}

	const size_t size = ids.size() * sizeof(driver_pci_id);
	fs_remove_attr(fd, DRIVER_PCI_IDS_ATTRIBUTE);
	if (fs_write_attr(fd, DRIVER_PCI_IDS_ATTRIBUTE, B_RAW_TYPE, 0, &ids[0],
			size) != (ssize_t)size) {
		fail("could not write the attribute");
	}
	return 0;
}
