/*
 * Copyright 2011, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */


#include "Index.h"

#include <team.h>

#include "DebugSupport.h"
#include "Directory.h"
#include "Node.h"
#include "IndexImpl.h"
#include "Volume.h"


// #pragma mark - Index


/*!	An index built on demand holds no entries until the first query needs it
	(Build()). Until then it still listens to node changes, so that live
	queries are notified as before, but it doesn't keep a tree of the nodes:
	that costs some 40 bytes per node and index, and queries on a package
	volume are rare.
*/
Index::Index(bool builtOnDemand)
	:
	fVolume(NULL),
	fName(),
	fType(0),
	fKeyLength(0),
	fFixedKeyLength(true),
	fBuilt(!builtOnDemand)
{
}


Index::~Index()
{
}


status_t
Index::Init(Volume* volume, const char* name, uint32 type, bool fixedKeyLength,
	size_t keyLength)
{
	if (!fName.SetTo(name))
		return B_NO_MEMORY;

	fVolume = volume;
	fType = type;
	fKeyLength = keyLength;
	fFixedKeyLength = fixedKeyLength;

	return B_OK;
}


status_t
Index::Build()
{
	if (fBuilt)
		return B_OK;

	ASSERT(fVolume->IsWriteLocked());

	bigtime_t startTime = system_time();

	// The index holds all nodes, the ones below stubs included.
	status_t error = fVolume->LoadAllStubs();
	if (error == B_OK)
		error = InternalBuild();
	if (error != B_OK) {
		ERROR("Failed to build the \"%s\" index: %s\n", fName.Data(),
			strerror(error));
		return error;
	}

	fBuilt = true;

	// Say so: from now on the index takes memory for every node.
	dprintf("packagefs: built the \"%s\" index of volume \"%s\" for team "
		"%" B_PRId32 ": %" B_PRId32 " nodes in %" B_PRId64 " ms\n",
		fName.Data(), fVolume->RootDirectory()->Name().Data(),
		team_get_current_team_id(), CountEntries(),
		(system_time() - startTime) / 1000);
	return B_OK;
}


bool
Index::GetIterator(IndexIterator& iterator)
{
	AbstractIndexIterator* actualIterator
		= Build() == B_OK ? InternalGetIterator() : NULL;
	iterator.SetIterator(actualIterator);

	return actualIterator != NULL;
}


bool
Index::Find(const void* key, size_t length, IndexIterator& iterator)
{
	AbstractIndexIterator* actualIterator
		= key != NULL && Build() == B_OK ? InternalFind(key, length) : NULL;
	iterator.SetIterator(actualIterator);

	return actualIterator != NULL;
}


status_t
Index::InternalBuild()
{
	return B_OK;
}


void
Index::Dump()
{
	D(
		PRINT("Index: `%s', type: %" B_PRIx32 "\n", Name().Data(), Type());
		IndexIterator it;
		if (GetIterator(it)) {
			while (Node* node = it.Next()) {
				PRINT("  node: `%s', dir: %" B_PRIdINO "\n",
					node->Name().Data(), node->GetParentUnchecked()->ID());
			}
		}
	)
}


// #pragma mark - IndexIterator


IndexIterator::IndexIterator()
	:
	fIterator(NULL)
{
}


IndexIterator::~IndexIterator()
{
	SetIterator(NULL);
}


bool
IndexIterator::HasNext() const
{
	return fIterator != NULL && fIterator->HasNext();
}


Node*
IndexIterator::Next()
{
	return fIterator != NULL ? fIterator->Next(NULL, NULL) : NULL;
}


Node*
IndexIterator::Next(void* buffer, size_t* _keyLength)
{
	return fIterator != NULL ? fIterator->Next(buffer, _keyLength) : NULL;
}


status_t
IndexIterator::Suspend()
{
	return fIterator != NULL ? fIterator->Suspend() : B_BAD_VALUE;
}


status_t
IndexIterator::Resume()
{
	return fIterator != NULL ? fIterator->Resume() : B_BAD_VALUE;
}


void
IndexIterator::SetIterator(AbstractIndexIterator* iterator)
{
	delete fIterator;
	fIterator = iterator;
}


// #pragma mark - AbstractIndexIterator


AbstractIndexIterator::AbstractIndexIterator()
{
}


AbstractIndexIterator::~AbstractIndexIterator()
{
}


status_t
AbstractIndexIterator::Suspend()
{
	return B_OK;
}


status_t
AbstractIndexIterator::Resume()
{
	return B_OK;
}

