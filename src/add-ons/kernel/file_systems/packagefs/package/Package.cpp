/*
 * Copyright 2009-2014, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */


#include "Package.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <package/hpkg/ErrorOutput.h>
#include <package/hpkg/PackageDataReader.h>
#include <package/hpkg/PackageEntry.h>
#include <package/hpkg/PackageEntryAttribute.h>

#include <AutoDeleter.h>
#include <AutoDeleterPosix.h>
#include <FdIO.h>
#include <package/PackagesDirectoryDefs.h>
#include <package/hpkg/PackageFileHeapReader.h>
#include <package/hpkg/PackageReaderImpl.h>
#include <util/AutoLock.h>

#include <team.h>

#include "CachedDataReader.h"
#include "DebugSupport.h"
#include "PackageDirectory.h"
#include "PackageFile.h"
#include "PackagesDirectory.h"
#include "PackageSettings.h"
#include "PackageSymlink.h"
#include "Version.h"
#include "Volume.h"


using namespace BPackageKit;

using BPackageKit::BHPKG::BErrorOutput;
using BPackageKit::BHPKG::BFDDataReader;
using BPackageKit::BHPKG::BPackageInfoAttributeValue;
using BPackageKit::BHPKG::BPackageVersionData;
using BPackageKit::BHPKG::BPrivate::PackageFileHeapReader;

// current format version types
typedef BPackageKit::BHPKG::BPackageContentHandler BPackageContentHandler;
typedef BPackageKit::BHPKG::BPackageEntry BPackageEntry;
typedef BPackageKit::BHPKG::BPackageEntryAttribute BPackageEntryAttribute;
typedef BPackageKit::BHPKG::BPrivate::PackageReaderImpl PackageReaderImpl;


// A directory with fewer nodes below it is not worth leaving out of a
// volume's node tree (Volume::_LoadStub()).
static const uint32 kMinStubNodeCount = 64;

// Nor is one higher up: the directories right below the top level
// (documentation/packages, data/fonts, lib/python3.12) are often shared by
// several packages, and one another package provides has to be read again
// from the package file when the volume adds the packages.
static const int32 kMinStubDepth = 2;


const char* const kArchitectureNames[B_PACKAGE_ARCHITECTURE_ENUM_COUNT] = {
	"any",
	"x86",
	"x86_gcc2",
	"source",
	"x86_64",
	"ppc",
	"arm",
	"m68k",
	"sparc",
	"arm64",
	"riscv64"
};


// #pragma mark - LoaderErrorOutput


struct Package::LoaderErrorOutput : BErrorOutput {
	LoaderErrorOutput(Package* package)
		:
		fPackage(package)
	{
	}

	virtual void PrintErrorVarArgs(const char* format, va_list args)
	{
		ERRORV(format, args);
	}

private:
	Package*	fPackage;
};


// #pragma mark - LoaderContentHandler


/*!	Loads the package's entries into package nodes. Loading the whole
	package, it can leave directories out: those at least kMinStubDepth
	levels down, with at least kMinStubNodeCount nodes below them and none of
	them with an attribute an index of the volume is made of (an
	application's BEOS:APP_SIG: that index is complete from the start, and the
	roster finds applications through it). Their children are dropped as soon
	as they are loaded, so that the next ones reuse the memory, and the
	package records them (Package::IsUnloadedDirectory()). Constructed with a
	list of such directories, the handler loads only what is below them
	instead, following the entries on the way to them. Both ways create the
	very same nodes, package settings included, since both see every entry of
	the package in the same order.
*/
struct Package::LoaderContentHandler : BPackageContentHandler {
	LoaderContentHandler(Package* package, const PackageSettings& settings,
		bool leaveOutDirectories, bool rebuilding)
		:
		fPackage(package),
		fSettings(settings),
		fSettingsItem(rebuilding ? settings.PackageItemFor(package->Name()) : NULL),
		fLastSettingsEntry(NULL),
		fLastSettingsEntryEntry(NULL),
		fFillDirectories(NULL),
		fFillDirectoryCount(0),
		fFillEntry(NULL),
		fFilledDirectoryCount(0),
		fFrames(NULL),
		fFrameCount(0),
		fFrameCapacity(0),
		fLeaveOutDirectories(leaveOutDirectories),
		fRebuilding(rebuilding),
		fDeferredDepth(-1),
		fNeedRebuild(false),
		fLeftOut(NULL),
		fLeftOutCount(0),
		fLeftOutCapacity(0),
		fErrorOccurred(false)
	{
	}

	LoaderContentHandler(Package* package, const PackageSettings& settings,
		const DirectoryInfo* fillDirectories, int32 fillDirectoryCount)
		:
		fPackage(package),
		fSettings(settings),
		fSettingsItem(settings.PackageItemFor(package->Name())),
		fLastSettingsEntry(NULL),
		fLastSettingsEntryEntry(NULL),
		fFillDirectories(fillDirectories),
		fFillDirectoryCount(fillDirectoryCount),
		fFillEntry(NULL),
		fFilledDirectoryCount(0),
		fFrames(NULL),
		fFrameCount(0),
		fFrameCapacity(0),
		fLeaveOutDirectories(false),
		fRebuilding(false),
		fDeferredDepth(-1),
		fNeedRebuild(false),
		fLeftOut(NULL),
		fLeftOutCount(0),
		fLeftOutCapacity(0),
		fErrorOccurred(false)
	{
	}

	~LoaderContentHandler()
	{
		free(fFrames);
		Package::_FreeDirectoryInfos(fLeftOut, fLeftOutCount);
		free(fLeftOut);
	}

	status_t Init()
	{
		return B_OK;
	}

	bool NeedsRebuild() const
	{
		return fNeedRebuild;
	}

	int32 CountFilledDirectories() const
	{
		return fFilledDirectoryCount;
	}

	void DetachLeftOutDirectories(DirectoryInfo*& _directories,
		int32& _count)
	{
		_directories = fLeftOut;
		_count = fLeftOutCount;
		fLeftOut = NULL;
		fLeftOutCount = 0;
		fLeftOutCapacity = 0;
	}

	virtual status_t HandleEntry(BPackageEntry* entry)
	{
		if (fFillDirectories == NULL) {
			status_t error = _PushFrame();
			if (error != B_OK)
				RETURN_ERROR(error);
		}

		if (fErrorOccurred
			|| (fLastSettingsEntry != NULL
				&& fLastSettingsEntry->IsBlocked())) {
			return B_OK;
		}

		// When filling directories, the entries outside of them are only
		// followed on the way to them.
		bool following = fFillDirectories != NULL && fFillEntry == NULL;

		// Once a directory is big enough for a stub, we still need the
		// names of its immediate children. For deeper entries just count
		// the nodes, checking settings, types and indexed attributes as usual.
		int32 depth = fFrameCount - 1;
		if (fLeaveOutDirectories && !fRebuilding && fDeferredDepth < 0
			&& depth >= kMinStubDepth + 2 && _CanLeaveOut(fFrames[depth - 2])) {
			fDeferredDepth = depth - 2;
		}
		bool counting = _CountOnly();
		PackageDirectory* parentDir = NULL;
		if (counting) {
			if (!fFrames[depth - 1].isDirectory)
				RETURN_ERROR(B_BAD_DATA);
		} else if (entry->Parent() != NULL && !following) {
			parentDir = dynamic_cast<PackageDirectory*>(
				(PackageNode*)entry->Parent()->UserToken());
			if (parentDir == NULL)
				RETURN_ERROR(B_BAD_DATA);
		}

		if (fSettingsItem != NULL
			&& (entry->Parent() == NULL
				|| entry->Parent() == fLastSettingsEntryEntry)) {
			PackageSettingsItem::Entry* settingsEntry
				= fSettingsItem->FindEntry(fLastSettingsEntry, entry->Name());
			if (settingsEntry != NULL) {
				fLastSettingsEntry = settingsEntry;
				fLastSettingsEntryEntry = entry;
				if (fLastSettingsEntry->IsBlocked())
					return B_OK;
			}
		}

		if (following)
			return _FollowToFillDirectory(entry);

		// get the file mode -- filter out write permissions
		mode_t mode = entry->Mode() & ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH);

		if (counting) {
			if (!S_ISREG(mode) && !S_ISLNK(mode) && !S_ISDIR(mode))
				RETURN_ERROR(B_BAD_DATA);
			fFrames[depth].included = true;
			fFrames[depth].isDirectory = S_ISDIR(mode);
			return B_OK;
		}

		// create the package node
		PackageNode* node;
		if (S_ISREG(mode)) {
			// file
			node = new PackageFile(fPackage, mode,
				PackageData(entry->Data()));
		} else if (S_ISLNK(mode)) {
			// symlink
			String path;
			if (!path.SetTo(entry->SymlinkPath()))
				RETURN_ERROR(B_NO_MEMORY);

			PackageSymlink* symlink = new PackageSymlink(fPackage, mode);
			if (symlink == NULL)
				RETURN_ERROR(B_NO_MEMORY);

			symlink->SetSymlinkPath(path);
			node = symlink;
		} else if (S_ISDIR(mode)) {
			// directory
			node = new PackageDirectory(fPackage, mode);
		} else
			RETURN_ERROR(B_BAD_DATA);

		if (node == NULL)
			RETURN_ERROR(B_NO_MEMORY);
		BReference<PackageNode> nodeReference(node, true);

		String entryName;
		if (!entryName.SetTo(entry->Name()))
			RETURN_ERROR(B_NO_MEMORY);

		status_t error = node->Init(parentDir, entryName);
		if (error != B_OK)
			RETURN_ERROR(error);

		node->SetModifiedTime(entry->ModifiedTime());

		// add it to the parent directory
		if (parentDir != NULL)
			parentDir->AddChild(node);
		else
			fPackage->AddNode(node);

		entry->SetUserToken(node);

		if (fFillDirectories == NULL) {
			Frame& frame = fFrames[fFrameCount - 1];
			frame.included = true;
			frame.directory = dynamic_cast<PackageDirectory*>(node);
			frame.isDirectory = frame.directory != NULL;
		}

		return B_OK;
	}

	virtual status_t HandleEntryAttribute(BPackageEntry* entry,
		BPackageEntryAttribute* attribute)
	{
		if (fErrorOccurred
			|| (fLastSettingsEntry != NULL
				&& fLastSettingsEntry->IsBlocked())) {
			return B_OK;
		}

		// A directory to fill has its own attributes already.
		if (fFillDirectories != NULL
			&& (fFillEntry == NULL || entry == fFillEntry)) {
			return B_OK;
		}

		if (_CountOnly()) {
			StringKey name(attribute->Name());
			if (fPackage->Volume()->FindIndex(name) != NULL)
				fFrames[fFrameCount - 1].hasIndexedAttribute = true;
			return B_OK;
		}

		PackageNode* node = (PackageNode*)entry->UserToken();

		String name;
		if (!name.SetTo(attribute->Name()))
			RETURN_ERROR(B_NO_MEMORY);

		PackageNodeAttribute* nodeAttribute = new
			PackageNodeAttribute(attribute->Type(),
			PackageData(attribute->Data()));
		if (nodeAttribute == NULL)
			RETURN_ERROR(B_NO_MEMORY)

		nodeAttribute->Init(name);
		node->AddAttribute(nodeAttribute);

		if (fFillDirectories == NULL && fFrameCount > 0
			&& fPackage->Volume()->FindIndex(StringKey(name)) != NULL) {
			fFrames[fFrameCount - 1].hasIndexedAttribute = true;
		}

		return B_OK;
	}

	virtual status_t HandleEntryDone(BPackageEntry* entry)
	{
		if (entry == fLastSettingsEntryEntry) {
			fLastSettingsEntryEntry = entry->Parent();
			fLastSettingsEntry = fLastSettingsEntry->Parent();
		}

		if (fFillDirectories != NULL) {
			if (entry == fFillEntry) {
				fFillEntry = NULL;
				fFilledDirectoryCount++;
			}
			return B_OK;
		}

		_PopFrame();
		return B_OK;
	}

	virtual status_t HandlePackageAttribute(
		const BPackageInfoAttributeValue& value)
	{
		// The package attributes are there already when rereading the tree.
		if (fFillDirectories != NULL || fRebuilding)
			return B_OK;

		switch (value.attributeID) {
			case B_PACKAGE_INFO_NAME:
			{
				String name;
				if (!name.SetTo(value.string))
					return B_NO_MEMORY;
				fPackage->SetName(name);

				fSettingsItem = fSettings.PackageItemFor(fPackage->Name());

				return B_OK;
			}

			case B_PACKAGE_INFO_INSTALL_PATH:
			{
				String path;
				if (!path.SetTo(value.string))
					return B_NO_MEMORY;
				fPackage->SetInstallPath(path);
				return B_OK;
			}

			case B_PACKAGE_INFO_VERSION:
			{
				::Version* version;
				status_t error = Version::Create(value.version.major,
					value.version.minor, value.version.micro,
					value.version.preRelease, value.version.revision, version);
				if (error != B_OK)
					RETURN_ERROR(error);

				fPackage->SetVersion(version);
				break;
			}

			case B_PACKAGE_INFO_FLAGS:
				fPackage->SetFlags(value.unsignedInt);
				break;

			case B_PACKAGE_INFO_ARCHITECTURE:
				if (value.unsignedInt >= B_PACKAGE_ARCHITECTURE_ENUM_COUNT)
					RETURN_ERROR(B_BAD_VALUE);

				fPackage->SetArchitecture(
					(BPackageArchitecture)value.unsignedInt);
				break;

			case B_PACKAGE_INFO_PROVIDES:
			{
				// create a version object, if a version is specified
				::Version* version = NULL;
				if (value.resolvable.haveVersion) {
					const BPackageVersionData& versionInfo
						= value.resolvable.version;
					status_t error = Version::Create(versionInfo.major,
						versionInfo.minor, versionInfo.micro,
						versionInfo.preRelease, versionInfo.revision, version);
					if (error != B_OK)
						RETURN_ERROR(error);
				}
				ObjectDeleter< ::Version> versionDeleter(version);

				// create a version object, if a compatible version is specified
				::Version* compatibleVersion = NULL;
				if (value.resolvable.haveCompatibleVersion) {
					const BPackageVersionData& versionInfo
						= value.resolvable.compatibleVersion;
					status_t error = Version::Create(versionInfo.major,
						versionInfo.minor, versionInfo.micro,
						versionInfo.preRelease, versionInfo.revision,
						compatibleVersion);
					if (error != B_OK)
						RETURN_ERROR(error);
				}
				ObjectDeleter< ::Version> compatibleVersionDeleter(
					compatibleVersion);

				// create the resolvable
				Resolvable* resolvable = new(std::nothrow) Resolvable(fPackage);
				if (resolvable == NULL)
					RETURN_ERROR(B_NO_MEMORY);
				ObjectDeleter<Resolvable> resolvableDeleter(resolvable);

				status_t error = resolvable->Init(value.resolvable.name,
					versionDeleter.Detach(), compatibleVersionDeleter.Detach());
				if (error != B_OK)
					RETURN_ERROR(error);

				fPackage->AddResolvable(resolvableDeleter.Detach());

				break;
			}

			case B_PACKAGE_INFO_REQUIRES:
			{
				// create the dependency
				Dependency* dependency = new(std::nothrow) Dependency(fPackage);
				if (dependency == NULL)
					RETURN_ERROR(B_NO_MEMORY);
				ObjectDeleter<Dependency> dependencyDeleter(dependency);

				status_t error = dependency->Init(
					value.resolvableExpression.name);
				if (error != B_OK)
					RETURN_ERROR(error);

				// create a version object, if a version is specified
				::Version* version = NULL;
				if (value.resolvableExpression.haveOpAndVersion) {
					const BPackageVersionData& versionInfo
						= value.resolvableExpression.version;
					status_t error = Version::Create(versionInfo.major,
						versionInfo.minor, versionInfo.micro,
						versionInfo.preRelease, versionInfo.revision, version);
					if (error != B_OK)
						RETURN_ERROR(error);

					dependency->SetVersionRequirement(
						value.resolvableExpression.op, version);
				}

				fPackage->AddDependency(dependencyDeleter.Detach());

				break;
			}

			default:
				break;
		}

		return B_OK;
	}

	virtual void HandleErrorOccurred()
	{
		fErrorOccurred = true;
	}

private:
	// what is known of an entry being loaded and the entries below it
	struct Frame {
		PackageDirectory*	directory;
			// the entry's node, if it is a directory
		uint32				nodeCount;
			// the nodes below the entry so far, including deferred nodes
		bool				included;
			// the entry wasn't blocked by package settings
		bool				isDirectory;
			// also known for entries for which we didn't make a node
		bool				hasIndexedAttribute;
			// the entry or one below it has an attribute the volume indexes
		int32				firstLeftOut;
			// the directories below the entry that were left out start here
	};

private:
	status_t _PushFrame()
	{
		if (fFrameCount == fFrameCapacity) {
			int32 capacity = fFrameCapacity > 0 ? fFrameCapacity * 2 : 32;
			Frame* frames = (Frame*)realloc(fFrames,
				capacity * sizeof(Frame));
			if (frames == NULL)
				return B_NO_MEMORY;
			fFrames = frames;
			fFrameCapacity = capacity;
		}

		Frame& frame = fFrames[fFrameCount++];
		frame.directory = NULL;
		frame.nodeCount = 0;
		frame.included = false;
		frame.isDirectory = false;
		frame.hasIndexedAttribute = false;
		frame.firstLeftOut = fLeftOutCount;
		return B_OK;
	}

	bool _CountOnly() const
	{
		return fDeferredDepth >= 0 && fFrameCount - 1 >= fDeferredDepth + 2;
	}

	bool _CanLeaveOut(const Frame& frame) const
	{
		return frame.directory != NULL && !frame.hasIndexedAttribute
			&& frame.nodeCount >= kMinStubNodeCount
			&& (fPackage->Flags() & BPackageKit::B_PACKAGE_FLAG_SYSTEM_PACKAGE)
				== 0;
	}

	void _PopFrame()
	{
		if (fFrameCount == 0)
			return;

		Frame frame = fFrames[--fFrameCount];
		if (!frame.included || fFrameCount == 0) {
			// nothing to count, or nobody to count it for
			return;
		}

		// fFrameCount is the depth of the entry now. A deferred directory
		// will be read back as a whole, so don't make stubs within it.
		bool leftOut = fLeaveOutDirectories && fFrameCount >= kMinStubDepth
			&& (fDeferredDepth < 0 || fDeferredDepth == fFrameCount)
			&& _CanLeaveOut(frame) && _LeaveOut(frame);
		if (fDeferredDepth == fFrameCount) {
			if (!leftOut)
				fNeedRebuild = true;
			fDeferredDepth = -1;
		}

		Frame& parent = fFrames[fFrameCount - 1];
		parent.nodeCount += 1 + frame.nodeCount;
		if (frame.hasIndexedAttribute)
			parent.hasIndexedAttribute = true;
	}

	/*!	Drops the children of the frame's directory and records it, with
		the children's names: a volume tells those watching the directory
		that they are gone, when the package goes before anyone looked into
		it (Volume::_DropStub()). The directories left out below it go with
		them: the volume loads a directory's contents as a whole.
		Running out of memory is not a reason to fail: the directory just
		stays loaded then.
	*/
	bool _LeaveOut(const Frame& frame)
	{
		size_t namesSize = 0;
		uint32 childCount = 0;
		for (PackageNode* child = frame.directory->FirstChild();
				child != NULL; child = frame.directory->NextChild(child)) {
			namesSize += strlen(child->Name()) + 1;
			childCount++;
		}

		char* names = (char*)malloc(namesSize > 0 ? namesSize : 1);
		if (names == NULL)
			return false;

		char* name = names;
		for (PackageNode* child = frame.directory->FirstChild();
				child != NULL; child = frame.directory->NextChild(child)) {
			size_t size = strlen(child->Name()) + 1;
			memcpy(name, child->Name().Data(), size);
			name += size;
		}

		int32 index = frame.firstLeftOut;
		if (index == fLeftOutCapacity) {
			// (nothing was left out below the directory then)
			int32 capacity = fLeftOutCapacity > 0 ? fLeftOutCapacity * 2 : 8;
			DirectoryInfo* directories = (DirectoryInfo*)realloc(fLeftOut,
				capacity * sizeof(DirectoryInfo));
			if (directories == NULL) {
				free(names);
				return false;
			}
			fLeftOut = directories;
			fLeftOutCapacity = capacity;
		}

		Package::_FreeDirectoryInfos(fLeftOut + index, fLeftOutCount - index);
		fLeftOutCount = index + 1;
		DirectoryInfo& info = fLeftOut[index];
		info.directory = frame.directory;
		info.nodeCount = frame.nodeCount;
		info.childNames = names;
		info.childCount = childCount;
		frame.directory->RemoveAllChildren();
		return true;
	}

	/*!	Sets the user token of an entry that is on the way to one of the
		directories to fill to the node it has already, and starts filling
		when it is one of them.
	*/
	status_t _FollowToFillDirectory(BPackageEntry* entry)
	{
		PackageNode* parent = NULL;
		if (entry->Parent() != NULL) {
			parent = (PackageNode*)entry->Parent()->UserToken();
			if (parent == NULL)
				return B_OK;
		}

		for (int32 i = 0; i < fFillDirectoryCount; i++) {
			// the directory's ancestor (or itself) in the parent
			PackageNode* node = fFillDirectories[i].directory;
			while (node != NULL && node->Parent() != parent)
				node = node->Parent();

			if (node == NULL || strcmp(node->Name(), entry->Name()) != 0)
				continue;

			entry->SetUserToken(node);
			if (node == fFillDirectories[i].directory)
				fFillEntry = entry;
			break;
		}

		return B_OK;
	}

private:
	Package*					fPackage;
	const PackageSettings&		fSettings;
	const PackageSettingsItem*	fSettingsItem;
	PackageSettingsItem::Entry*	fLastSettingsEntry;
	const BPackageEntry*		fLastSettingsEntryEntry;
	const DirectoryInfo*		fFillDirectories;
	int32						fFillDirectoryCount;
	const BPackageEntry*		fFillEntry;
	int32						fFilledDirectoryCount;
	Frame*						fFrames;
	int32						fFrameCount;
	int32						fFrameCapacity;
	bool						fLeaveOutDirectories;
	bool						fRebuilding;
	int32						fDeferredDepth;
	bool						fNeedRebuild;
	DirectoryInfo*				fLeftOut;
	int32						fLeftOutCount;
	int32						fLeftOutCapacity;
	bool						fErrorOccurred;
};


// #pragma mark - HeapReader


struct Package::HeapReader {
	virtual ~HeapReader()
	{
	}

	virtual void UpdateFD(int fd) = 0;

	virtual status_t CreateDataReader(const PackageData& data,
		BAbstractBufferedDataReader*& _reader) = 0;
};


// #pragma mark - HeapReaderV2


struct Package::HeapReaderV2 : public HeapReader, public CachedDataReader,
	private BErrorOutput, private BFdIO {
public:
	HeapReaderV2()
		:
		fHeapReader(NULL)
	{
	}

	~HeapReaderV2()
	{
		delete fHeapReader;
	}

	status_t Init(const PackageFileHeapReader* heapReader, int fd)
	{
		fHeapReader = heapReader->Clone();
		if (fHeapReader == NULL)
			return B_NO_MEMORY;

		BFdIO::SetTo(fd, false);

		fHeapReader->SetErrorOutput(this);
		fHeapReader->SetFile(this);

		status_t error = CachedDataReader::Init(fHeapReader,
			fHeapReader->UncompressedHeapSize());
		if (error != B_OK)
			return error;

		return B_OK;
	}

	virtual void UpdateFD(int fd)
	{
		BFdIO::SetTo(fd, false);
	}

	virtual status_t CreateDataReader(const PackageData& data,
		BAbstractBufferedDataReader*& _reader)
	{
		return BPackageKit::BHPKG::BPackageDataReaderFactory()
			.CreatePackageDataReader(this, data.DataV2(), _reader);
	}

private:
	// BErrorOutput

	virtual void PrintErrorVarArgs(const char* format, va_list args)
	{
		ERRORV(format, args);
	}

private:
	PackageFileHeapReader*	fHeapReader;
};


// #pragma mark - Package


struct Package::CachingPackageReader : public PackageReaderImpl {
	CachingPackageReader(BErrorOutput* errorOutput)
		:
		PackageReaderImpl(errorOutput),
		fCachedHeapReader(NULL),
		fFD(-1)
	{
	}

	~CachingPackageReader()
	{
	}

	status_t Init(int fd, bool keepFD, uint32 flags)
	{
		fFD = fd;
		return PackageReaderImpl::Init(fd, keepFD, flags);
	}

	virtual status_t CreateCachedHeapReader(
		PackageFileHeapReader* rawHeapReader,
		BAbstractBufferedDataReader*& _cachedReader)
	{
		fCachedHeapReader = new(std::nothrow) HeapReaderV2;
		if (fCachedHeapReader == NULL)
			RETURN_ERROR(B_NO_MEMORY);

		status_t error = fCachedHeapReader->Init(rawHeapReader, fFD);
		if (error != B_OK)
			RETURN_ERROR(error);

		_cachedReader = fCachedHeapReader;
		return B_OK;
	}

	HeapReaderV2* DetachCachedHeapReader()
	{
		PackageFileHeapReader* rawHeapReader;
		DetachHeapReader(rawHeapReader);

		// We don't need the raw heap reader anymore, since the cached reader
		// is not a wrapper around it, but completely independent from it.
		delete rawHeapReader;

		HeapReaderV2* cachedHeapReader = fCachedHeapReader;
		fCachedHeapReader = NULL;
		return cachedHeapReader;
	}

private:
	HeapReaderV2*	fCachedHeapReader;
	int				fFD;
};


// #pragma mark - Package


Package::Package(::Volume* volume, PackagesDirectory* directory, dev_t deviceID,
	ino_t nodeID)
	:
	fVolume(volume),
	fPackagesDirectory(directory),
	fFileName(),
	fName(),
	fInstallPath(),
	fVersionedName(),
	fVersion(NULL),
	fFlags(0),
	fArchitecture(B_PACKAGE_ARCHITECTURE_ENUM_COUNT),
	fLinkDirectory(NULL),
	fFD(-1),
	fOpenCount(0),
	fHeapReader(NULL),
	fNodeID(nodeID),
	fDeviceID(deviceID),
	fFileModifiedTime(),
	fUnloadedDirectories(NULL),
	fUnloadedDirectoryCount(0)
{
	mutex_init(&fLock, "packagefs package");

	fPackagesDirectory->AcquireReference();
}


Package::~Package()
{
	_FreeDirectoryInfos(fUnloadedDirectories, fUnloadedDirectoryCount);
	free(fUnloadedDirectories);
	delete fHeapReader;

	while (PackageNode* node = fNodes.RemoveHead())
		node->ReleaseReference();

	while (Resolvable* resolvable = fResolvables.RemoveHead())
		delete resolvable;

	while (Dependency* dependency = fDependencies.RemoveHead())
		delete dependency;

	delete fVersion;

	fPackagesDirectory->ReleaseReference();

	mutex_destroy(&fLock);
}


status_t
Package::Init(const char* fileName)
{
	if (!fFileName.SetTo(fileName))
		RETURN_ERROR(B_NO_MEMORY);

	return B_OK;
}


/*!	Loads the package's entries. With \a leaveOutDirectories, the contents of
	large directories that hold no application are not kept in memory, but
	read again from the package file when they are needed
	(LoadUnloadedDirectories()).
*/
status_t
Package::Load(const PackageSettings& settings, bool leaveOutDirectories)
{
	status_t error = _Load(settings, leaveOutDirectories);
	if (error != B_OK)
		return error;

	if (!_InitVersionedName())
		RETURN_ERROR(B_NO_MEMORY);

	return B_OK;
}


void
Package::SetName(const String& name)
{
	fName = name;
}


void
Package::SetInstallPath(const String& installPath)
{
	fInstallPath = installPath;
}


void
Package::SetVersion(::Version* version)
{
	if (fVersion != NULL)
		delete fVersion;

	fVersion = version;
}


const char*
Package::ArchitectureName() const
{
	if (fArchitecture < 0
		|| fArchitecture >= B_PACKAGE_ARCHITECTURE_ENUM_COUNT) {
		return NULL;
	}

	return kArchitectureNames[fArchitecture];
}


void
Package::AddNode(PackageNode* node)
{
	fNodes.Add(node);
	node->AcquireReference();
}


void
Package::AddResolvable(Resolvable* resolvable)
{
	fResolvables.Add(resolvable);
}


void
Package::AddDependency(Dependency* dependency)
{
	fDependencies.Add(dependency);
}


/*!	Opens the package file, or adds to the count of its users.
	With \a cached its data go through the file cache, for loading the package.
	Otherwise they do not, and what the cache has of the file is dropped: the
	unpacked data are cached already, and need the memory more.
*/
int
Package::Open(bool cached)
{
	MutexLocker locker(fLock);
	if (fOpenCount > 0) {
		fOpenCount++;
		return fFD;
	}

	// open the file
	fFD = openat(fPackagesDirectory->DirectoryFD(), fFileName,
		O_RDONLY | (cached ? 0 : O_NOCACHE));
	if (fFD < 0) {
		status_t error = errno;
		fFD = _OpenMovedFile();
		if (fFD < 0) {
			ERROR("Failed to open package file \"%s\": %s\n",
				fFileName.Data(), strerror(error));
			return error;
		}
	}

	// stat it to verify that it's still the same file
	struct stat st;
	if (fstat(fFD, &st) < 0) {
		ERROR("Failed to stat package file \"%s\": %s\n", fFileName.Data(),
			strerror(errno));
		close(fFD);
		fFD = -1;
		return errno;
	}

	if (st.st_dev != fDeviceID || st.st_ino != fNodeID) {
		// another file of the same name took its place
		close(fFD);
		fFD = _OpenMovedFile();
		if (fFD < 0)
			RETURN_ERROR(B_ENTRY_NOT_FOUND);
	}

	fOpenCount = 1;

	if (fHeapReader != NULL)
		fHeapReader->UpdateFD(fFD);

	return fFD;
}


/*!	A deferred package transaction (an update of the system package, or a
	System Updater transaction) moves the files of the packages it deactivates
	from the packages directory into the new old state directory in
	"administrative", while they stay active until the next boot. Find such a
	file there by its node, so that the running system can go on reading it.
	Returns a file descriptor or an error code.
*/
int
Package::_OpenMovedFile()
{
	int adminFD = openat(fPackagesDirectory->DirectoryFD(),
		PACKAGES_DIRECTORY_ADMIN_DIRECTORY, O_RDONLY | O_DIRECTORY);
	if (adminFD < 0)
		return B_ENTRY_NOT_FOUND;

	DirCloser dir(fdopendir(adminFD));
	if (!dir.IsSet()) {
		close(adminFD);
		return B_ENTRY_NOT_FOUND;
	}

	while (dirent* entry = readdir(dir.Get())) {
		if (strncmp(entry->d_name, "state_", 6) != 0)
			continue;

		FileDescriptorCloser stateFD(openat(adminFD, entry->d_name,
			O_RDONLY | O_DIRECTORY));
		if (!stateFD.IsSet())
			continue;

		int fd = openat(stateFD.Get(), fFileName, O_RDONLY | O_NOCACHE);
		if (fd < 0)
			continue;

		struct stat st;
		if (fstat(fd, &st) == 0 && st.st_dev == fDeviceID
			&& st.st_ino == fNodeID) {
			INFORM("package file \"%s\" found in old state \"%s\"\n",
				fFileName.Data(), entry->d_name);
			return fd;
		}
		close(fd);
	}

	return B_ENTRY_NOT_FOUND;
}


void
Package::Close()
{
	MutexLocker locker(fLock);
	if (fOpenCount == 0) {
		ERROR("Package open count already 0!\n");
		return;
	}

	if (--fOpenCount == 0) {
		close(fFD);
		fFD = -1;

		if (fHeapReader != NULL)
			fHeapReader->UpdateFD(fFD);
	}
}


status_t
Package::CreateDataReader(const PackageData& data,
	BAbstractBufferedDataReader*& _reader)
{
	if (fHeapReader == NULL)
		return B_BAD_VALUE;

	return fHeapReader->CreateDataReader(data, _reader);
}


/*!	Returns whether the children of \a directory were left out when the
	package was loaded (and not read again since), and how many nodes there
	are below it then.
*/
bool
Package::IsUnloadedDirectory(PackageDirectory* directory,
	uint32* _nodeCount) const
{
	for (int32 i = 0; i < fUnloadedDirectoryCount; i++) {
		if (fUnloadedDirectories[i].directory == directory) {
			if (_nodeCount != NULL)
				*_nodeCount = fUnloadedDirectories[i].nodeCount;
			return true;
		}
	}

	return false;
}


/*!	Returns the names of the children of the unloaded \a directory (one
	after the other, \a _count of them), or \c NULL, if the directory is not
	unloaded.
*/
const char*
Package::UnloadedDirectoryChildNames(PackageDirectory* directory,
	uint32& _count) const
{
	for (int32 i = 0; i < fUnloadedDirectoryCount; i++) {
		if (fUnloadedDirectories[i].directory == directory) {
			_count = fUnloadedDirectories[i].childCount;
			return fUnloadedDirectories[i].childNames;
		}
	}

	_count = 0;
	return NULL;
}


/*!	Reads the children of the unloaded \a directory, or of all unloaded
	directories if it is \c NULL, from the package file again, as they were
	when the package was loaded. That takes a pass over the whole table of
	contents: its entries carry no sizes, so the reader can't skip to a
	directory.
	The volume must be write-locked.
*/
status_t
Package::LoadUnloadedDirectories(const PackageSettings& settings,
	PackageDirectory* directory)
{
	int32 first = 0;
	int32 count = fUnloadedDirectoryCount;
	if (directory != NULL) {
		while (first < count
			&& fUnloadedDirectories[first].directory != directory) {
			first++;
		}
		count = first < count ? 1 : 0;
	}
	if (count == 0)
		return B_OK;

	DirectoryInfo* directories = fUnloadedDirectories + first;
	bigtime_t startTime = system_time();

	int fd = Open();
	if (fd < 0)
		RETURN_ERROR(fd);
	PackageCloser packageCloser(this);

	LoaderErrorOutput errorOutput(this);
	PackageReaderImpl packageReader(&errorOutput);
	status_t error = packageReader.Init(fd, false,
		BHPKG::B_HPKG_READER_DONT_PRINT_VERSION_MISMATCH_MESSAGE);
	if (error == B_OK) {
		LoaderContentHandler handler(this, settings, directories, count);
		error = packageReader.ParseContent(&handler);
		if (error == B_OK && handler.CountFilledDirectories() != count)
			error = B_BAD_DATA;
	}

	if (error != B_OK) {
		ERROR("Failed to read directories of package \"%s\" again: %s\n",
			fFileName.Data(), strerror(error));
		for (int32 i = 0; i < count; i++)
			directories[i].directory->RemoveAllChildren();
		return error;
	}

	uint32 nodeCount = 0;
	for (int32 i = 0; i < count; i++)
		nodeCount += directories[i].nodeCount;

	dprintf("packagefs: read %" B_PRId32 " directories (%" B_PRIu32 " nodes) "
		"of package \"%s\" again for team %" B_PRId32 " in %" B_PRId64
		" ms\n", count, nodeCount, fFileName.Data(),
		team_get_current_team_id(), (system_time() - startTime) / 1000);

	// forget them
	_FreeDirectoryInfos(directories, count);
	fUnloadedDirectoryCount -= count;
	memmove(directories, directories + count,
		(fUnloadedDirectoryCount - first) * sizeof(DirectoryInfo));
	if (fUnloadedDirectoryCount == 0) {
		free(fUnloadedDirectories);
		fUnloadedDirectories = NULL;
	}

	return B_OK;
}


/*!	Frees what the \a count directory infos \a directories own, not the
	array.
*/
/*static*/ void
Package::_FreeDirectoryInfos(DirectoryInfo* directories, int32 count)
{
	for (int32 i = 0; i < count; i++)
		free(directories[i].childNames);
}


status_t
Package::_Load(const PackageSettings& settings, bool leaveOutDirectories)
{
	// open package file; its table of contents may be in the file cache or on
	// the way there, see Volume::PackageLoader
	int fd = Open(true);
	if (fd < 0)
		RETURN_ERROR(fd);
	PackageCloser packageCloser(this);

	// initialize package reader
	LoaderErrorOutput errorOutput(this);

	// Only the first pass can defer node creation.
	for (int32 pass = 0; pass < 2; pass++) {
		CachingPackageReader packageReader(&errorOutput);
		status_t error = packageReader.Init(fd, false,
			BHPKG::B_HPKG_READER_DONT_PRINT_VERSION_MISMATCH_MESSAGE);
		if (error == B_OK) {
			// parse content
			LoaderContentHandler handler(this, settings, leaveOutDirectories,
				pass != 0);
			error = handler.Init();
			if (error != B_OK)
				RETURN_ERROR(error);

			error = packageReader.ParseContent(&handler);
			if (error != B_OK)
				RETURN_ERROR(error);

			if (handler.NeedsRebuild()) {
				// A late indexed attribute or a failed stub allocation
				// means we need all the nodes. Nothing is published yet.
				while (PackageNode* node = fNodes.RemoveHead())
					node->ReleaseReference();
				continue;
			}

			handler.DetachLeftOutDirectories(fUnloadedDirectories,
				fUnloadedDirectoryCount);

			// get the heap reader
			fHeapReader = packageReader.DetachCachedHeapReader();
			return B_OK;
		}

		if (error != B_MISMATCHED_VALUES)
			RETURN_ERROR(error);
		break;
	}

	// we don't support this package file format
	RETURN_ERROR(B_BAD_DATA);
}


bool
Package::_InitVersionedName()
{
	// compute the allocation size needed for the versioned name
	size_t nameLength = strlen(fName);
	size_t size = nameLength + 1;

	if (fVersion != NULL) {
		size += 1 + fVersion->ToString(NULL, 0);
			// + 1 for the '-'
	}

	// allocate the name and compose it
	char* name = (char*)malloc(size);
	if (name == NULL)
		return false;
	MemoryDeleter nameDeleter(name);

	memcpy(name, fName, nameLength + 1);
	if (fVersion != NULL) {
		name[nameLength] = '-';
		fVersion->ToString(name + nameLength + 1, size - nameLength - 1);
	}

	return fVersionedName.SetTo(name);
}
