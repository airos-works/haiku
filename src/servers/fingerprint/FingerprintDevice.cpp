/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "FingerprintDevice.h"


FingerprintListener::~FingerprintListener()
{
}


FingerprintDevice::FingerprintDevice(const char* path)
	:
	fPath(path),
	fCancelled(0),
	fRemoved(0)
{
}


FingerprintDevice::~FingerprintDevice()
{
}


void
FingerprintDevice::Cancel()
{
	atomic_set(&fCancelled, 1);
}


void
FingerprintDevice::ClearCancel()
{
	atomic_set(&fCancelled, 0);
}


bool
FingerprintDevice::IsCancelled() const
{
	return atomic_get((int32*)&fCancelled) != 0;
}


void
FingerprintDevice::SetRemoved()
{
	atomic_set(&fRemoved, 1);
}


bool
FingerprintDevice::IsRemoved() const
{
	return atomic_get((int32*)&fRemoved) != 0;
}
