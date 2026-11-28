/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "VMwareAgent.h"

#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#if defined(__i386__) || defined(__x86_64__)
#	include <cpuid.h>
#endif

#include "Clipboard.h"


// The backdoor: an "in" from this port with the magic number in eax is
// answered by the hypervisor, from user mode too. Only ever done after
// IsVMware() said yes: elsewhere it is a protection fault.
static const uint32 kBackdoorMagic = 0x564d5868;
static const uint16 kBackdoorPort = 0x5658;

enum {
	BDOOR_CMD_GETPTRLOCATION = 4,
	BDOOR_CMD_GETSELLENGTH = 6,
	BDOOR_CMD_GETNEXTPIECE = 7,
	BDOOR_CMD_SETSELLENGTH = 8,
	BDOOR_CMD_SETNEXTPIECE = 9,
	BDOOR_CMD_GETVERSION = 10,
};

// what GETPTRLOCATION answers while the pointer is outside the guest
static const int16 kUngrabbedPosition = -100;
// the most text the legacy protocol carries
static const int32 kMaxSelection = 65436;

static const bigtime_t kPollInterval = 100000;


struct BackdoorRegisters {
	uint32	eax;
	uint32	ebx;
	uint32	ecx;
	uint32	edx;
	uint32	esi;
	uint32	edi;
};


static void
backdoor(BackdoorRegisters& regs, uint32 command, uint32 parameter = 0)
{
#if defined(__i386__) || defined(__x86_64__)
	regs.eax = kBackdoorMagic;
	regs.ebx = parameter;
	regs.ecx = command;
	regs.edx = kBackdoorPort;
	regs.esi = 0;
	regs.edi = 0;
#	if defined(__i386__) && defined(__PIC__)
	// ebx holds the GOT pointer
	asm volatile(
		"xchgl %%ebx, %1\n\t"
		"inl %%dx, %%eax\n\t"
		"xchgl %%ebx, %1"
		: "+a" (regs.eax), "+r" (regs.ebx), "+c" (regs.ecx), "+d" (regs.edx),
			"+S" (regs.esi), "+D" (regs.edi)
		:
		: "memory");
#	else
	asm volatile(
		"inl %%dx, %%eax"
		: "+a" (regs.eax), "+b" (regs.ebx), "+c" (regs.ecx), "+d" (regs.edx),
			"+S" (regs.esi), "+D" (regs.edi)
		:
		: "memory");
#	endif
#else
	memset(&regs, 0xff, sizeof(regs));
#endif
}


VMwareAgent::VMwareAgent()
	:
	fThread(-1),
	fQuit(false)
{
}


VMwareAgent::~VMwareAgent()
{
	fQuit = true;
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
	}
}


/*static*/ bool
VMwareAgent::IsVMware()
{
#if defined(__i386__) || defined(__x86_64__)
	uint32 eax, ebx, ecx, edx;
	__cpuid(1, eax, ebx, ecx, edx);
	if ((ecx & (1u << 31)) == 0) {
		// not under a hypervisor
		return false;
	}

	__cpuid(0x40000000, eax, ebx, ecx, edx);
	char vendor[13];
	memcpy(vendor, &ebx, 4);
	memcpy(vendor + 4, &ecx, 4);
	memcpy(vendor + 8, &edx, 4);
	vendor[12] = '\0';
	if (strcmp(vendor, "VMwareVMware") != 0)
		return false;

	BackdoorRegisters regs;
	backdoor(regs, BDOOR_CMD_GETVERSION);
	return regs.ebx == kBackdoorMagic;
#else
	return false;
#endif
}


status_t
VMwareAgent::Start()
{
	fThread = spawn_thread(_ThreadEntry, "vmware clipboard",
		B_LOW_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	return resume_thread(fThread);
}


status_t
VMwareAgent::_ThreadEntry(void* self)
{
	((VMwareAgent*)self)->_Run();
	return B_OK;
}


bool
VMwareAgent::_PointerGrabbed()
{
	BackdoorRegisters regs;
	backdoor(regs, BDOOR_CMD_GETPTRLOCATION);
	int16 x = (int16)(regs.eax >> 16);
	return x != kUngrabbedPosition;
}


void
VMwareAgent::_Run()
{
	syslog(LOG_INFO, "vm_agent: sharing the clipboard's text with VMware");

	bool grabbed = _PointerGrabbed();
	int32 tries = grabbed ? 9 : 0;

	while (!fQuit) {
		snooze(kPollInterval);

		bool nowGrabbed = _PointerGrabbed();
		if (nowGrabbed && !grabbed) {
			// The pointer came in: the host's clipboard may have changed
			// while it was away. The host has it ready a moment later.
			tries = 9;
		} else if (!nowGrabbed && grabbed) {
			tries = 0;
			_SendGuestText();
		}
		grabbed = nowGrabbed;

		if (tries > 0) {
			tries--;
			if (tries < 6)
				_FetchHostText(tries);
		}
	}
}


void
VMwareAgent::_FetchHostText(int32& tries)
{
	BackdoorRegisters regs;
	backdoor(regs, BDOOR_CMD_GETSELLENGTH);
	int32 length = (int32)regs.eax;
	if (length < 0 || length > kMaxSelection) {
		// not ready yet, or no text to exchange
		return;
	}
	tries = 0;
	if (length == 0)
		return;

	char* text = (char*)malloc(length + 4);
	if (text == NULL)
		return;
	for (int32 offset = 0; offset < length; offset += 4) {
		backdoor(regs, BDOOR_CMD_GETNEXTPIECE);
		memcpy(text + offset, &regs.eax, 4);
	}
	text[length] = '\0';

	BString hostText(text, strnlen(text, length));
	free(text);

	// Unchanged on the host: what the guest copied since stays.
	if (hostText == fLastHostText)
		return;
	fLastHostText = hostText;

	BString guestText;
	if (GuestClipboard::GetText(guestText) == B_OK && guestText == hostText)
		return;

	HostClipboard host;
	host.hasText = true;
	host.text = hostText;
	GuestClipboard::Put(host);
}


void
VMwareAgent::_SendGuestText()
{
	BString text;
	if (GuestClipboard::GetText(text) != B_OK)
		text = "";
	if (text.Length() > kMaxSelection - 4)
		text.Truncate(kMaxSelection - 4);

	// the host now has this; fetching it back is no change
	fLastHostText = text;

	BackdoorRegisters regs;
	backdoor(regs, BDOOR_CMD_SETSELLENGTH, text.Length());
	const char* bytes = text.String();
	for (int32 offset = 0; offset < text.Length(); offset += 4) {
		uint32 piece = 0;
		memcpy(&piece, bytes + offset, std::min((int32)4,
			text.Length() - offset));
		backdoor(regs, BDOOR_CMD_SETNEXTPIECE, piece);
	}
}
