/*
 *	Driver for USB Audio Device Class devices.
 *	Copyright (c) 2009-13 S.Zharski <imker@gmx.li>
 *	Distributed under the tems of the MIT license.
 *
 */

#include "AudioControlInterface.h"

#include <stdlib.h>
#include <string.h>

#include <ByteOrder.h>
#include <usb/USB_audio.h>

#include "Device.h"
#include "Driver.h"
#include "Settings.h"



/*!	A descriptor shorter than what is read from it (a non-compliant device,
	a webcam's microphone for example) must not be parsed: reading past it
	is reading past the configuration buffer, in the kernel.
*/
static bool
descriptor_too_short(const usb_audiocontrol_header_descriptor* header,
	size_t needed, const char* what)
{
	if (header->length >= needed)
		return false;

	TRACE(ERR, "%s descriptor of %d bytes is shorter than %d: ignored\n",
		what, header->length, (int)needed);
	return true;
}


// control id is encoded in following way
//	CS	CN	ID	IF where:
//	CS				- control selector
//		CN			- channel
//			ID		- id of this feature unit
//				IF	- interface

#define CTL_ID(_CS, _CN, _ID, _IF) \
	(((_CS) << 24) | ((_CN) << 16) | ((_ID) << 8) | (_IF))

#define CS_FROM_CTLID(_ID) (0xff & ((_ID) >> 24))
#define CN_FROM_CTLID(_ID) (0xff & ((_ID) >> 16))
#define ID_FROM_CTLID(_ID) (0xff & ((_ID) >> 8))

#define REQ_VALUE(_ID) (0xffff & ((_ID) >> 16))
#define REQ_INDEX(_ID) (0xffff & (_ID))


/*!	The controls of a B_MULTI_LIST_MIX_CONTROLS call, as an array that cannot
	be written past. How many controls there are is up to the device (the
	units, channels and controls of its descriptors) and how many fit up to
	the caller: one more than fit goes to a spare entry.
*/
class MixControlList {
public:
	MixControlList(multi_mix_control_info* info)
		:
		fControls(info->controls),
		fCount(info->control_count)
	{
	}

	multi_mix_control& operator[](int32 index)
	{
		if (index >= 0 && index < fCount)
			return fControls[index];
		return fSpare;
	}

private:
	multi_mix_control*	fControls;
	int32				fCount;
	multi_mix_control	fSpare;
};


struct _Designation {
	uint32 ch;
	uint32 bus;
} gDesignations[AudioControlInterface::kChannels] = {
	{ B_CHANNEL_LEFT,				B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_RIGHT,				B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_CENTER,				B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_SUB,				B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_REARLEFT,			B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_REARRIGHT,			B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_FRONT_LEFT_CENTER,	B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_FRONT_RIGHT_CENTER,	B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_BACK_CENTER,		B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_SIDE_LEFT,			B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_SIDE_RIGHT,			B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_TOP_CENTER,			B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_TOP_FRONT_LEFT,		B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_TOP_FRONT_CENTER,	B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_TOP_FRONT_RIGHT,	B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_TOP_BACK_LEFT,		B_CHANNEL_STEREO_BUS	},
	{ B_CHANNEL_TOP_BACK_CENTER,	B_CHANNEL_SURROUND_BUS	},
	{ B_CHANNEL_TOP_BACK_RIGHT,		B_CHANNEL_STEREO_BUS	}
};


struct _MixPageCollector : public Vector<multi_mix_control> {
	_MixPageCollector(const char* pageName) {
		multi_mix_control page;
		memset(&page, 0, sizeof(multi_mix_control));
		page.flags = B_MULTI_MIX_GROUP;
		strlcpy(page.name, pageName, sizeof(page.name));
		PushBack(page);
	}
};


_AudioControl::_AudioControl(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	fStatus(B_NO_INIT),
	fInterface(interface),
	fSubType(Header->descriptor_subtype),
	fID(0),
	fSourceID(0),
	fStringIndex(0)
{
}


_AudioControl::~_AudioControl()
{
}


AudioChannelCluster*
_AudioControl::OutCluster(uint32 depth)
{
	if (SourceID() == 0 || fInterface == NULL || depth >= kMaxUnitDepth)
		return NULL;

	_AudioControl* control = fInterface->Find(SourceID());
	if (control == NULL)
		return NULL;

	return control->OutCluster(depth + 1);
}


AudioChannelCluster::AudioChannelCluster()
	:
	fOutChannelsNumber(0),
	fChannelsConfig(0),
	fChannelNames(0)
{
}


AudioChannelCluster::~AudioChannelCluster()
{
}


bool
AudioChannelCluster::HasChannel(uint32 location)
{
	return (fChannelsConfig & location) == location;
}


_Terminal::_Terminal(AudioControlInterface*	interface,
	usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header),
	fTerminalType(0),
	fAssociatedTerminal(0),
	fClockSourceId(0),
	fControlsBitmap(0)
{
}


_Terminal::~_Terminal()
{
}


const char*
_Terminal::Name()
{
	return _GetTerminalDescription(fTerminalType);
}


bool
_Terminal::IsUSBIO()
{
	return (fTerminalType & 0xff00) == USB_AUDIO_UNDEFINED_USB_IO;
}


const char*
_Terminal::_GetTerminalDescription(uint16 TerminalType)
{
	static struct _pair {
		uint16 type;
		const char* description;
	} termInfoPairs[] = {
		// USB Terminal Types
		{ USB_AUDIO_UNDEFINED_USB_IO,		"USB I/O" },
		{ USB_AUDIO_STREAMING_USB_IO,		"USB I/O" },
		{ USB_AUDIO_VENDOR_USB_IO,			"Vendor USB I/O" },
		// Input Terminal Types
		{ USB_AUDIO_UNDEFINED_IN,			"Undefined Input" },
		{ USB_AUDIO_MICROPHONE_IN,			"Microphone" },
		{ USB_AUDIO_DESKTOPMIC_IN,			"Desktop Microphone" },
		{ USB_AUDIO_PERSONALMIC_IN,			"Personal Microphone" },
		{ USB_AUDIO_OMNI_MIC_IN,			"Omni-directional Mic" },
		{ USB_AUDIO_MICS_ARRAY_IN,			"Microphone Array" },
		{ USB_AUDIO_PROC_MICS_ARRAY_IN,		"Processing Mic Array" },
		// Output Terminal Types
		{ USB_AUDIO_UNDEFINED_OUT,			"Undefined Output" },
		{ USB_AUDIO_SPEAKER_OUT,			"Speaker" },
		{ USB_AUDIO_HEAD_PHONES_OUT,		"Headphones" },
		{ USB_AUDIO_HMD_AUDIO_OUT,			"Head Mounted Disp.Audio" },
		{ USB_AUDIO_DESKTOP_SPEAKER,		"Desktop Speaker" },
		{ USB_AUDIO_ROOM_SPEAKER,			"Room Speaker" },
		{ USB_AUDIO_COMM_SPEAKER,			"Communication Speaker" },
		{ USB_AUDIO_LFE_SPEAKER,			"LFE Speaker" },
		// Bi-directional Terminal Types
		{ USB_AUDIO_UNDEFINED_IO,			"Undefined I/O" },
		{ USB_AUDIO_HANDSET_IO,				"Handset" },
		{ USB_AUDIO_HEADSET_IO,				"Headset" },
		{ USB_AUDIO_SPEAKER_PHONE_IO,		"Speakerphone" },
		{ USB_AUDIO_SPEAKER_PHONEES_IO,		"Echo-supp Speakerphone" },
		{ USB_AUDIO_SPEAKER_PHONEEC_IO,		"Echo-cancel Speakerphone" },
		// Telephony Terminal Types
		{ USB_AUDIO_UNDEF_TELEPHONY_IO,		"Undefined Telephony" },
		{ USB_AUDIO_PHONE_LINE_IO,			"Phone Line" },
		{ USB_AUDIO_TELEPHONE_IO,			"Telephone" },
		{ USB_AUDIO_DOWNLINE_PHONE_IO,		"Down Line Phone" },
		// External Terminal Types
		{ USB_AUDIO_UNDEFINEDEXT_IO,		"Undefined External I/O" },
		{ USB_AUDIO_ANALOG_CONNECTOR_IO,	"Analog Connector" },
		{ USB_AUDIO_DAINTERFACE_IO,			"Digital Audio Interface" },
		{ USB_AUDIO_LINE_CONNECTOR_IO,		"Line Connector" },
		{ USB_AUDIO_LEGACY_CONNECTOR_IO,	"LegacyAudioConnector" },
		{ USB_AUDIO_SPDIF_INTERFACE_IO,		"S/PDIF Interface" },
		{ USB_AUDIO_DA1394_STREAM_IO,		"1394 DA Stream" },
		{ USB_AUDIO_DV1394_STREAMSOUND_IO,	"1394 DV Stream Soundtrack" },
		{ USB_AUDIO_ADAT_LIGHTPIPE_IO,		"Alesis DAT Stream" },
		{ USB_AUDIO_TDIF_IO,				"Tascam Digital Interface" },
		{ USB_AUDIO_MADI_IO,				"AES Multi-channel interface" },
		// Embedded Terminal Types
		{ USB_AUDIO_UNDEF_EMBEDDED_IO,		"Undefined Embedded I/O" },
		{ USB_AUDIO_LC_NOISE_SOURCE_OUT,	"Level Calibration Noise Source" },
		{ USB_AUDIO_EQUALIZATION_NOISE_OUT,	"Equalization Noise" },
		{ USB_AUDIO_CDPLAYER_IN,			"CD Player" },
		{ USB_AUDIO_DAT_IO,					"DAT" },
		{ USB_AUDIO_DCC_IO,					"DCC" },
		{ USB_AUDIO_MINI_DISK_IO,			"Mini Disk" },
		{ USB_AUDIO_ANALOG_TAPE_IO,			"Analog Tape" },
		{ USB_AUDIO_PHONOGRAPH_IN,			"Phonograph" },
		{ USB_AUDIO_VCR_AUDIO_IN,			"VCR Audio" },
		{ USB_AUDIO_VIDEO_DISC_AUDIO_IN,	"Video Disc Audio" },
		{ USB_AUDIO_DVD_AUDIO_IN,			"DVD Audio" },
		{ USB_AUDIO_TV_TUNER_AUDIO_IN,		"TV Tuner Audio" },
		{ USB_AUDIO_SAT_RECEIVER_AUDIO_IN,	"Satellite Receiver Audio" },
		{ USB_AUDIO_CABLE_TUNER_AUDIO_IN,	"Cable Tuner Audio" },
		{ USB_AUDIO_DSS_AUDIO_IN,			"DSS Audio" },
		{ USB_AUDIO_RADIO_RECEIVER_IN,		"Radio Receiver" },
		{ USB_AUDIO_RADIO_TRANSMITTER_IN,	"Radio Transmitter" },
		{ USB_AUDIO_MULTI_TRACK_RECORDER_IO,"Multi-track Recorder" },
		{ USB_AUDIO_SYNTHESIZER_IO,			"Synthesizer" },
		{ USB_AUDIO_PIANO_IO,				"Piano" },
		{ USB_AUDIO_GUITAR_IO,				"Guitar" },
		{ USB_AUDIO_DRUMS_IO,				"Percussion Instrument" },
		{ USB_AUDIO_INSTRUMENT_IO,			"Musical Instrument" }
	};

	for (size_t i = 0; i < B_COUNT_OF(termInfoPairs); i++)
		if (termInfoPairs[i].type == TerminalType)
			return termInfoPairs[i].description;

	TRACE(ERR, "Unknown Terminal Type: %#06x", TerminalType);
	return "Unknown";
}


InputTerminal::InputTerminal(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioChannelCluster<_Terminal>(interface, Header)
{
	usb_audio_input_terminal_descriptor* Terminal
		= (usb_audio_input_terminal_descriptor*) Header;
	if (descriptor_too_short(Header,
			fInterface->SpecReleaseNumber() < 0x200 ? 12 : 17, "Input terminal"))
		return;

	fID					= Terminal->terminal_id;
	fTerminalType		= Terminal->terminal_type;
	fAssociatedTerminal = Terminal->assoc_terminal;

	TRACE(UAC, "Input Terminal ID:%d >>>\n", fID);
	TRACE(UAC, "Terminal type:%s (%#06x)\n",
		_GetTerminalDescription(fTerminalType), fTerminalType);
	TRACE(UAC, "Assoc.terminal:%d\n",	fAssociatedTerminal);

	if (fInterface->SpecReleaseNumber() < 0x200) {
		fOutChannelsNumber	= Terminal->r1.num_channels;
		fChannelsConfig		= Terminal->r1.channel_config;
		fChannelNames		= Terminal->r1.channel_names;
		fStringIndex		= Terminal->r1.terminal;
	} else {
		fClockSourceId		= Terminal->r2.clock_source_id;
		fOutChannelsNumber	= Terminal->r2.num_channels;
		fChannelsConfig		= Terminal->r2.channel_config;
		fChannelNames		= Terminal->r2.channel_names;
		fControlsBitmap		= Terminal->r2.bm_controls;
		fStringIndex		= Terminal->r2.terminal;

		TRACE(UAC, "Clock Source ID:%d\n", fClockSourceId);
		TRACE(UAC, "Controls Bitmap:%#04x\n", fControlsBitmap);
	}

	TRACE(UAC, "Out.channels num:%d\n",	 fOutChannelsNumber);
	TRACE(UAC, "Channels config:%#06x\n", fChannelsConfig);
	TRACE(UAC, "Channels names:%d\n",	 fChannelNames);
	TRACE(UAC, "StringIndex:%d\n",		 fStringIndex);

	fStatus = B_OK;
}


InputTerminal::~InputTerminal()
{
}


const char*
InputTerminal::Name()
{
	if (fTerminalType == USB_AUDIO_STREAMING_USB_IO)
		return "USB Input";
	return _Terminal::Name();
}


OutputTerminal::OutputTerminal(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_Terminal(interface, Header)
{
	usb_audio_output_terminal_descriptor* Terminal
		= (usb_audio_output_terminal_descriptor*) Header;
	if (descriptor_too_short(Header,
			fInterface->SpecReleaseNumber() < 0x200 ? 9 : 12, "Output terminal"))
		return;

	fID					= Terminal->terminal_id;
	fTerminalType		= Terminal->terminal_type;
	fAssociatedTerminal	= Terminal->assoc_terminal;
	fSourceID			= Terminal->source_id;

	TRACE(UAC, "Output Terminal ID:%d >>>\n",	fID);
	TRACE(UAC, "Terminal type:%s (%#06x)\n",
		_GetTerminalDescription(fTerminalType), fTerminalType);
	TRACE(UAC, "Assoc.terminal:%d\n",		fAssociatedTerminal);
	TRACE(UAC, "Source ID:%d\n",				fSourceID);

	if (fInterface->SpecReleaseNumber() < 0x200) {
		fStringIndex = Terminal->r1.terminal;
	} else {
		fClockSourceId	= Terminal->r2.clock_source_id;
		fControlsBitmap	= Terminal->r2.bm_controls;
		fStringIndex	= Terminal->r2.terminal;

		TRACE(UAC, "Clock Source ID:%d\n", fClockSourceId);
		TRACE(UAC, "Controls Bitmap:%#04x\n", fControlsBitmap);
	}

	TRACE(UAC, "StringIndex:%d\n", fStringIndex);

	fStatus = B_OK;
}


OutputTerminal::~OutputTerminal()
{
}


const char*
OutputTerminal::Name()
{
	if (fTerminalType == USB_AUDIO_STREAMING_USB_IO)
		return "USB Output";
	return _Terminal::Name();
}


MixerUnit::MixerUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioChannelCluster<_AudioControl>(interface, Header),
	fBmControlsR2(0)
{
	usb_audio_mixer_unit_descriptor* Mixer
		= (usb_audio_mixer_unit_descriptor*) Header;
	if (descriptor_too_short(Header, 5, "Mixer unit")
		|| descriptor_too_short(Header, (fInterface->SpecReleaseNumber() < 0x200
				? 10 : 13) + Mixer->num_input_pins, "Mixer unit")) {
		return;
	}

	fID = Mixer->unit_id;
	TRACE(UAC, "Mixer ID:%d >>>\n", fID);

	TRACE(UAC, "Number of input pins:%d\n", Mixer->num_input_pins);
	for (size_t i = 0; i < Mixer->num_input_pins; i++) {
		fInputPins.PushBack(Mixer->input_pins[i]);
		TRACE(UAC, "Input pin #%d:%d\n", i, fInputPins[i]);
	}

	uint8* mixerControlsData = NULL;
	uint8 mixerControlsSize = 0;

	if (fInterface->SpecReleaseNumber() < 0x200) {
		usb_audio_output_channels_descriptor_r1* OutChannels
			= (usb_audio_output_channels_descriptor_r1*)
			&Mixer->input_pins[Mixer->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;

		mixerControlsData = (uint8*) ++OutChannels;
		mixerControlsSize = Mixer->length - 10 - Mixer->num_input_pins;
		fStringIndex = *(mixerControlsData + mixerControlsSize);

#if 0 // TEST
		if (fOutChannelsNumber > 2) {
		//	fOutChannelsNumber = 2;
		//	fChannelsConfig = 0x03;
			mixerControlsData[0] = 0x80;
			mixerControlsData[1] = 0x40;
			mixerControlsData[2] = 0x20;
			mixerControlsData[3] = 0x10;
			mixerControlsData[4] = 0x08;
			mixerControlsData[5] = 0x04;
			mixerControlsData[6] = 0x02;
			mixerControlsData[7] = 0x01;
			mixerControlsData[8] = 0x80;
			mixerControlsData[9] = 0x40;
			mixerControlsData[10] = 0x02;
			mixerControlsData[11] = 0x01;
		}
#endif

	} else {
		usb_audio_output_channels_descriptor* OutChannels
			= (usb_audio_output_channels_descriptor*)
			&Mixer->input_pins[Mixer->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;

		mixerControlsData = (uint8*) ++OutChannels;
		mixerControlsSize = Mixer->length - 13 - Mixer->num_input_pins;
		fBmControlsR2 = *(mixerControlsData + mixerControlsSize);
		fStringIndex = *(mixerControlsData + mixerControlsSize + 1);

		TRACE(UAC, "Control Bitmap:%#04x\n", fBmControlsR2);
	}

	TRACE(UAC, "Out channels number:%d\n",		fOutChannelsNumber);
	TRACE(UAC, "Out channels config:%#06x\n",	fChannelsConfig);
	TRACE(UAC, "Out channels names:%d\n",		fChannelNames);
	TRACE(UAC, "Controls Size:%d\n", mixerControlsSize);

	for (size_t i = 0; i < mixerControlsSize; i++) {
		fControlsBitmap.PushBack(mixerControlsData[i]);
		TRACE(UAC, "Controls Data[%d]:%#x\n", i, fControlsBitmap[i]);
	}

	TRACE(UAC, "StringIndex:%d\n", fStringIndex);

	fStatus = B_OK;
}


MixerUnit::~MixerUnit()
{
}


bool
MixerUnit::HasProgrammableControls()
{
	for (int i = 0; i < fControlsBitmap.Count(); i++)
		if (fControlsBitmap[i] != 0)
			return true;
	return false;
}


bool
MixerUnit::IsControlProgrammable(int inChannel, int outChannel)
{
	AudioChannelCluster* outCluster = OutCluster();
	if (outCluster == NULL) {
		TRACE(ERR, "Output cluster is not valid.\n");
		return false;
	}

	bool result = false;
	if (outChannel < outCluster->ChannelsCount()) {
		int index = inChannel * outCluster->ChannelsCount()+ outChannel;
		result = (fControlsBitmap[index >> 3] & (0x80 >> (index & 7))) != 0;
	}

//	TRACE(UAC, "in:%d out:%d is %s\n",
//		inChannel, outChannel, result ? "on" : "off");
	return result;
}


SelectorUnit::SelectorUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header),
	fControlsBitmap(0)
{
	usb_audio_selector_unit_descriptor* Selector
		= (usb_audio_selector_unit_descriptor*) Header;
	if (descriptor_too_short(Header, 5, "Selector unit")
		|| descriptor_too_short(Header, (fInterface->SpecReleaseNumber() < 0x200
				? 6 : 7) + Selector->num_input_pins, "Selector unit")) {
		return;
	}

	fID = Selector->unit_id;
	TRACE(UAC, "Selector ID:%d >>>\n", fID);

	TRACE(UAC, "Number of input pins:%d\n", Selector->num_input_pins);
	for (size_t i = 0; i < Selector->num_input_pins; i++) {
		fInputPins.PushBack(Selector->input_pins[i]);
		TRACE(UAC, "Input pin #%d:%d\n", i, fInputPins[i]);
	}

	if (fInterface->SpecReleaseNumber() < 0x200) {
		fStringIndex = Selector->input_pins[Selector->num_input_pins];
	} else {
		fControlsBitmap = Selector->input_pins[Selector->num_input_pins];
		fStringIndex = Selector->input_pins[Selector->num_input_pins + 1];

		TRACE(UAC, "Controls Bitmap:%d\n", fControlsBitmap);
	}

	TRACE(UAC, "StringIndex:%d\n", fStringIndex);

	fStatus = B_OK;
}


SelectorUnit::~SelectorUnit()
{
}


AudioChannelCluster*
SelectorUnit::OutCluster(uint32 depth)
{
	if (fInterface == NULL || depth >= kMaxUnitDepth)
		return NULL;

	for (int i = 0; i < fInputPins.Count(); i++) {
		_AudioControl* control = fInterface->Find(fInputPins[i]);
		if (control == NULL)
			continue;
		// selector has the same channels number in the
		// out cluster as anyone of his inputs
		AudioChannelCluster* cluster = control->OutCluster(depth + 1);
		if (cluster != NULL)
			return cluster;
	}

	return NULL;
}


FeatureUnit::FeatureUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header)
{
	usb_audio_feature_unit_descriptor* Feature
		= (usb_audio_feature_unit_descriptor*) Header;

	fID = Feature->unit_id;
	TRACE(UAC, "Feature ID:%d >>>\n", fID);

	fSourceID = Feature->source_id;
	TRACE(UAC, "Source ID:%d\n", fSourceID);

	uint8 controlSize = 4;
	uint8 channelsCount = 0;
	uint8* ControlsBitmapPointer = (uint8*)&Feature->r2.bma_controls[0];

	if (fInterface->SpecReleaseNumber() < 0x200) {
		if (descriptor_too_short(Header, 7, "Feature unit"))
			return;
		controlSize = Feature->r1.control_size;
		if (controlSize != 1 && controlSize != 2 && controlSize != 4) {
			// (a zero here used to divide the kernel by zero)
			TRACE(ERR, "Feature unit with a control size of %d ignored\n",
				controlSize);
			return;
		}
		channelsCount = (Feature->length - 7) / controlSize;
		ControlsBitmapPointer = &Feature->r1.bma_controls[0];
	} else {
		if (descriptor_too_short(Header, 6, "Feature unit"))
			return;
		channelsCount = (Feature->length - 6) / controlSize;
	}

	TRACE(UAC, "Channel bitmap size:%d\n", controlSize);
	TRACE(UAC, "Channels number:%d\n", channelsCount - 1); // not add master!

	for (size_t i = 0; i < channelsCount; i++) {
		uint8* controlPointer = &ControlsBitmapPointer[i* controlSize];
		switch(controlSize) {
			case 1: fControlBitmaps.PushBack(*controlPointer); break;
			case 2: fControlBitmaps.PushBack(*(uint16*)controlPointer); break;
			case 4: fControlBitmaps.PushBack(*(uint32*)controlPointer); break;
			default:
				TRACE(ERR, "Feature control of unsupported size %d ignored\n",
														controlSize);
				continue;
		}

		NormalizeAndTraceChannel(i);
	}

	fStringIndex = ControlsBitmapPointer[channelsCount* controlSize];
	TRACE(UAC, "StringIndex:%d\n", fStringIndex);

	fStatus = B_OK;
}


FeatureUnit::~FeatureUnit()
{
}


const char*
FeatureUnit::Name()
{
	// first check if source of this FU is an input terminal
	_AudioControl* control = fInterface->Find(fSourceID);
	while (control != NULL) {
		if (control->SubType() != USB_AUDIO_AC_INPUT_TERMINAL)
			break;

		// USB I/O terminal is a not good candidate to use it's name
		if (static_cast<_Terminal*>(control)->IsUSBIO())
			break;

		// use the name of source input terminal as name of this FU
		return control->Name();
	}

	// check if output of this FU is connected to output terminal
	control = fInterface->FindOutputTerminal(fID);
	while (control != NULL) {
		if (control->SubType() != USB_AUDIO_AC_OUTPUT_TERMINAL)
			break;

		// USB I/O terminal is a not good candidate to use it's name
		if (static_cast<_Terminal*>(control)->IsUSBIO())
			break;

		// use the name of this output terminal as name of this FU
		return control->Name();
	}

	// otherwise get the generic name of this FU's source
	control = fInterface->Find(fSourceID);
	if (control != NULL && control->Name() != NULL
			&& strlen(control->Name()) > 0)
		return control->Name();

	// I have no more ideas, have you one?
	return "Unknown";
}


bool
FeatureUnit::HasControl(int32 Channel, uint32 Control)
{
	if (Channel >= fControlBitmaps.Count()) {
		TRACE(ERR, "Out of limits error of retrieving control %#010x "
			"for channel %d\n", Control, Channel);
		return false;
	}

	return (Control & fControlBitmaps[Channel]) != 0;
}


void
FeatureUnit::NormalizeAndTraceChannel(int32 Channel)
{
	if (Channel >= fControlBitmaps.Count()) {
		TRACE(ERR, "Out of limits error of tracing channel %d\n", Channel);
		return;
	}

	struct _RemapInfo {
		uint32	rev1Bits;
		uint32	rev2Bits;
		const char* name;
	} remapInfos[] = {
		{ BMA_CTL_MUTE_R1,		BMA_CTL_MUTE,			"Mute"		},
		{ BMA_CTL_VOLUME_R1,	BMA_CTL_VOLUME,			"Volume"	},
		{ BMA_CTL_BASS_R1,		BMA_CTL_BASS,			"Bass"		},
		{ BMA_CTL_MID_R1,		BMA_CTL_MID,			"Mid"		},
		{ BMA_CTL_TREBLE_R1,	BMA_CTL_TREBLE,			"Treble"	},
		{ BMA_CTL_GRAPHEQ_R1,	BMA_CTL_GRAPHEQ,		"Graphic Equalizer"	},
		{ BMA_CTL_AUTOGAIN_R1,	BMA_CTL_AUTOGAIN,		"Automatic Gain"},
		{ BMA_CTL_DELAY_R1,		BMA_CTL_DELAY,			"Delay"			},
		{ BMA_CTL_BASSBOOST_R1,	BMA_CTL_BASSBOOST,		"Bass Boost"	},
		{ BMA_CTL_LOUDNESS_R1,	BMA_CTL_LOUDNESS,		"Loudness"		},
		{ 0,					BMA_CTL_INPUTGAIN,		"InputGain"		},
		{ 0,					BMA_CTL_INPUTGAINPAD,	"InputGainPad"	},
		{ 0,					BMA_CTL_PHASEINVERTER,	"PhaseInverter"	},
		{ 0,					BMA_CTL_UNDERFLOW,		"Underflow"		},
		{ 0,					BMA_CTL_OVERFLOW,		"Overflow"		}
	};

	if (Channel == 0)
		TRACE(UAC, "Master channel bitmap:%#x\n", fControlBitmaps[Channel]);
	else
		TRACE(UAC, "Channel %d bitmap:%#x\n", Channel, fControlBitmaps[Channel]);

	bool isRev1 = (fInterface->SpecReleaseNumber() < 0x200);

	uint32 remappedBitmap = 0;
	for (size_t i = 0; i < B_COUNT_OF(remapInfos); i++) {
		uint32 bits = isRev1 ? remapInfos[i].rev1Bits : remapInfos[i].rev2Bits;
		if ((fControlBitmaps[Channel] & bits) > 0) {
			if (isRev1)
				remappedBitmap |= remapInfos[i].rev2Bits;
			TRACE(UAC, "\t%s\n", remapInfos[i].name);
		}
	}

	if (isRev1) {
		TRACE(UAC, "\t%#08x -> %#08x.\n",
			fControlBitmaps[Channel], remappedBitmap);
		fControlBitmaps[Channel] = remappedBitmap;
	}
}


EffectUnit::EffectUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header)
{
	usb_audio_input_terminal_descriptor* descriptor
		= (usb_audio_input_terminal_descriptor*) Header;
	TRACE(UAC, "Effect Unit:%d >>>\n", descriptor->terminal_id);
}


EffectUnit::~EffectUnit()
{
}


ProcessingUnit::ProcessingUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioChannelCluster<_AudioControl>(interface, Header),
	fProcessType(0),
	fControlsBitmap(0)
{
	usb_audio_processing_unit_descriptor* Processing
		= (usb_audio_processing_unit_descriptor*) Header;
	if (descriptor_too_short(Header, 7, "Processing unit")
		|| descriptor_too_short(Header, (fInterface->SpecReleaseNumber() < 0x200
				? 11 : 13) + Processing->num_input_pins, "Processing unit")) {
		return;
	}

	fID = Processing->unit_id;
	TRACE(UAC, "Processing ID:%d >>>\n", fID);

	fProcessType = Processing->process_type;
	TRACE(UAC, "Processing Type:%d\n", fProcessType);

	TRACE(UAC, "Number of input pins:%d\n", Processing->num_input_pins);
	for (size_t i = 0; i < Processing->num_input_pins; i++) {
		fInputPins.PushBack(Processing->input_pins[i]);
		TRACE(UAC, "Input pin #%d:%d\n", i, fInputPins[i]);
	}

	if (fInterface->SpecReleaseNumber() < 0x200) {
		usb_audio_output_channels_descriptor_r1* OutChannels
			= (usb_audio_output_channels_descriptor_r1*)
			&Processing->input_pins[Processing->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;
	} else {
		usb_audio_output_channels_descriptor* OutChannels
			= (usb_audio_output_channels_descriptor*)
			&Processing->input_pins[Processing->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;
	}

	TRACE(UAC, "Out channels number:%d\n",		fOutChannelsNumber);
	TRACE(UAC, "Out channels config:%#06x\n",	fChannelsConfig);
	TRACE(UAC, "Out channels names:%d\n",		fChannelNames);
	/*
	uint8 controlsSize = Processing->length - 10 - Processing->num_input_pins;
	TRACE(UAC, "Controls Size:%d\n", controlsSize);

	uint8* controlsData = (uint8*) ++OutChannels;

	for (size_t i = 0; i < controlsSize; i++) {
		fProgrammableControls.PushBack(controlsData[i]);
		TRACE(UAC, "Controls Data[%d]:%#x\n", i, controlsData[i]);
	}

	fStringIndex = *(controlsData + controlsSize);

	TRACE(UAC, "StringIndex:%d\n", fStringIndex);
*/
	fStatus = B_OK;
}


ProcessingUnit::~ProcessingUnit()
{
}


ExtensionUnit::ExtensionUnit(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioChannelCluster<_AudioControl>(interface, Header),
	fExtensionCode(0),
	fControlsBitmap(0)
{
	usb_audio_extension_unit_descriptor* Extension
		= (usb_audio_extension_unit_descriptor*) Header;
	if (descriptor_too_short(Header, 7, "Extension unit")
		|| descriptor_too_short(Header, (fInterface->SpecReleaseNumber() < 0x200
				? 11 : 13) + Extension->num_input_pins, "Extension unit")) {
		return;
	}

	fID = Extension->unit_id;
	TRACE(UAC, "Extension ID:%d >>>\n", fID);

	fExtensionCode = Extension->extension_code;
	TRACE(UAC, "Extension Type:%d\n", fExtensionCode);

	TRACE(UAC, "Number of input pins:%d\n", Extension->num_input_pins);
	for (size_t i = 0; i < Extension->num_input_pins; i++) {
		fInputPins.PushBack(Extension->input_pins[i]);
		TRACE(UAC, "Input pin #%d:%d\n", i, fInputPins[i]);
	}

	if (fInterface->SpecReleaseNumber() < 0x200) {
		usb_audio_output_channels_descriptor_r1* OutChannels
			= (usb_audio_output_channels_descriptor_r1*)
			&Extension->input_pins[Extension->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;
	} else {
		usb_audio_output_channels_descriptor* OutChannels
			= (usb_audio_output_channels_descriptor*)
			&Extension->input_pins[Extension->num_input_pins];

		fOutChannelsNumber	= OutChannels->num_output_pins;
		fChannelsConfig		= OutChannels->channel_config;
		fChannelNames		= OutChannels->channel_names;
	}

	TRACE(UAC, "Out channels number:%d\n",		fOutChannelsNumber);
	TRACE(UAC, "Out channels config:%#06x\n",	fChannelsConfig);
	TRACE(UAC, "Out channels names:%d\n",		fChannelNames);
	/*
	uint8 controlsSize = Processing->length - 10 - Processing->num_input_pins;
	TRACE(UAC, "Controls Size:%d\n", controlsSize);

	uint8* controlsData = (uint8*) ++OutChannels;

	for (size_t i = 0; i < controlsSize; i++) {
		fProgrammableControls.PushBack(controlsData[i]);
		TRACE(UAC, "Controls Data[%d]:%#x\n", i, controlsData[i]);
	}

	fStringIndex = *(controlsData + controlsSize);

	TRACE(UAC, "StringIndex:%d\n", fStringIndex);
*/
	fStatus = B_OK;
}


ExtensionUnit::~ExtensionUnit()
{
}


ClockSource::ClockSource(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header),
	fAttributes(0),
	fControls(0)
{
	usb_audio_clocksource_descriptor* descriptor
		= (usb_audio_clocksource_descriptor*)Header;
	if (descriptor_too_short(Header, 8, "Clock source"))
		return;

	fID = descriptor->clock_id;
	fAttributes = descriptor->bm_attributes;
	fControls = descriptor->bm_controls;
	fStringIndex = descriptor->clock_source_idx;

	TRACE(UAC, "Clock Source:%d >>>\n", fID);
	TRACE(UAC, "Attributes:%#04x\n", fAttributes);
	TRACE(UAC, "Controls:%#04x\n", fControls);

	fStatus = B_OK;
}


ClockSource::~ClockSource()
{
}


ClockSelector::ClockSelector(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header),
	fControls(0)
{
	usb_audio_clockselector_descriptor* descriptor
		= (usb_audio_clockselector_descriptor*)Header;
	if (descriptor_too_short(Header, 5, "Clock selector")
		|| descriptor_too_short(Header, 7 + descriptor->nrinpins,
			"Clock selector")) {
		return;
	}

	fID = descriptor->clock_id;
	TRACE(UAC, "Clock Selector:%d >>>\n", fID);

	// (the pins are followed by the controls and the string index)
	const uint8* pins = descriptor->Csourceid;
	for (size_t i = 0; i < descriptor->nrinpins; i++) {
		fInputPins.PushBack(pins[i]);
		TRACE(UAC, "Input pin #%d:%d\n", i, fInputPins[i]);
	}
	fControls = pins[descriptor->nrinpins];
	fStringIndex = pins[descriptor->nrinpins + 1];
	TRACE(UAC, "Controls:%#04x\n", fControls);

	fStatus = B_OK;
}


ClockSelector::~ClockSelector()
{
}


ClockMultiplier::ClockMultiplier(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header),
	fClockSourceID(0)
{
	usb_audio_clockmultiplier_descriptor* descriptor
		= (usb_audio_clockmultiplier_descriptor*)Header;
	if (descriptor_too_short(Header, 7, "Clock multiplier"))
		return;

	fID = descriptor->clockid;
	fClockSourceID = descriptor->clksourceid;
	fStringIndex = descriptor->clockmultiplier;
	TRACE(UAC, "Clock Multiplier:%d >>>\n", fID);
	TRACE(UAC, "Clock Source:%d\n", fClockSourceID);

	fStatus = B_OK;
}


ClockMultiplier::~ClockMultiplier()
{
}


SampleRateConverter::SampleRateConverter(AudioControlInterface*	interface,
		usb_audiocontrol_header_descriptor* Header)
	:
	_AudioControl(interface, Header)
{
	usb_audio_input_terminal_descriptor* descriptor
		= (usb_audio_input_terminal_descriptor*) Header;
	TRACE(UAC, "Sample Rate Converter:%d >>>\n", descriptor->terminal_id);
}


SampleRateConverter::~SampleRateConverter()
{
}


AudioControlInterface::AudioControlInterface(Device* device)
	:
	fInterface(0),
	fStatus(B_NO_INIT),
	fADCSpecification(0),
	fFunctionCategory(0),
	fControlsBitmap(0),
	fDevice(device)
{
}


AudioControlInterface::~AudioControlInterface()
{
	for (AudioControlsIterator I = fAudioControls.Begin();
			I != fAudioControls.End(); I++)
		delete I->Value();

	fAudioControls.MakeEmpty();

	// object already freed. just purge the map
	fOutputTerminals.MakeEmpty();

	// object already freed. just purge the map
	fInputTerminals.MakeEmpty();
}


status_t
AudioControlInterface::Init(size_t interface, usb_interface_info* Interface)
{
	fStatus = B_NO_INIT;

	for (size_t i = 0; i < Interface->generic_count; i++) {
		usb_audiocontrol_header_descriptor* Header
			= (usb_audiocontrol_header_descriptor* )Interface->generic[i];

		if (Header->length < 3) {
			TRACE(ERR, "Ignore Audio Control descriptor of %d bytes\n",
				Header->length);
			continue;
		}
		if (Header->descriptor_type != USB_AUDIO_CS_INTERFACE) {
			TRACE(ERR, "Ignore Audio Control of "
				"unknown descriptor type %#04x.\n",	Header->descriptor_type);
			continue;
		}

		_AudioControl* control = NULL;

		switch(Header->descriptor_subtype) {
			default:
				TRACE(ERR, "Ignore Audio Control of unknown "
					"descriptor sub-type %#04x\n", Header->descriptor_subtype);
				break;
			case USB_AUDIO_AC_DESCRIPTOR_UNDEFINED:
				TRACE(ERR, "Ignore Audio Control of undefined sub-type\n");
				break;
			case USB_AUDIO_AC_HEADER:
				if (Header->bcd_release_no != USB_AUDIO_CLASS_VERSION_1
					&& Header->bcd_release_no != USB_AUDIO_CLASS_VERSION_2) {
					TRACE(ERR, "Ignore Audio Control of unknown version %#04x.\n",
						Header->bcd_release_no);
					continue;
				}
				fStatus = InitACHeader(interface, Header);
				break;
			case USB_AUDIO_AC_INPUT_TERMINAL:
				control = new(std::nothrow) InputTerminal(this, Header);
				break;
			case USB_AUDIO_AC_OUTPUT_TERMINAL:
				control = new(std::nothrow) OutputTerminal(this, Header);
				break;
			case USB_AUDIO_AC_MIXER_UNIT:
				control = new(std::nothrow) MixerUnit(this, Header);
				break;
			case USB_AUDIO_AC_SELECTOR_UNIT:
				control = new(std::nothrow) SelectorUnit(this, Header);
				break;
			case USB_AUDIO_AC_FEATURE_UNIT:
				control = new(std::nothrow) FeatureUnit(this, Header);
				break;
			case USB_AUDIO_AC_PROCESSING_UNIT:
				if (SpecReleaseNumber() < 0x200)
					control = new(std::nothrow) ProcessingUnit(this, Header);
				else
					control = new(std::nothrow) EffectUnit(this, Header);
				break;
			case USB_AUDIO_AC_EXTENSION_UNIT:
				if (SpecReleaseNumber() < 0x200)
					control = new(std::nothrow) ExtensionUnit(this, Header);
				else
					control = new(std::nothrow) ProcessingUnit(this, Header);
				break;
			case USB_AUDIO_AC_EXTENSION_UNIT_R2:
				control = new(std::nothrow) ExtensionUnit(this, Header);
				break;
			case USB_AUDIO_AC_CLOCK_SOURCE_R2:
				control = new(std::nothrow) ClockSource(this, Header);
				break;
			case USB_AUDIO_AC_CLOCK_SELECTOR_R2:
				control = new(std::nothrow) ClockSelector(this, Header);
				break;
			case USB_AUDIO_AC_CLOCK_MULTIPLIER_R2:
				control = new(std::nothrow) ClockMultiplier(this, Header);
				break;
			case USB_AUDIO_AC_SAMPLE_RATE_CONVERTER_R2:
				control = new(std::nothrow) SampleRateConverter(this, Header);
				break;
		}

		if (control != 0 && control->InitCheck() == B_OK) {
			switch(control->SubType()) {
				case USB_AUDIO_AC_OUTPUT_TERMINAL:
					fOutputTerminals.Put(control->SourceID(), control);
					break;
				case USB_AUDIO_AC_INPUT_TERMINAL:
					fInputTerminals.Put(control->ID(), control);
					break;
			}
			fAudioControls.Put(control->ID(), control);

		} else
			delete control;
	}

	return fStatus;
}


_AudioControl*
AudioControlInterface::Find(uint8 id)
{
	// (the map's Get() returns its first entry for a key it does not have,
	// and whatever is in its memory when it is empty: the ids come from the
	// device's descriptors and from the callers of the mixer ioctls)
	AudioControlsIterator it = fAudioControls.Find(id);
	if (it == fAudioControls.End())
		return NULL;

	return it->Value();
}


_AudioControl*
AudioControlInterface::FindOutputTerminal(uint8 id)
{
	AudioControlsIterator it = fOutputTerminals.Find(id);
	if (it == fOutputTerminals.End())
		return NULL;

	return it->Value();
}


status_t
AudioControlInterface::InitACHeader(size_t interface,
		usb_audiocontrol_header_descriptor* Header)
{
	if (Header == NULL)
		return fStatus = B_NO_INIT;

	fInterface = interface;

	fADCSpecification = Header->bcd_release_no;
	TRACE(UAC, "ADCSpecification:%#06x\n", fADCSpecification);

	if (fADCSpecification < 0x200) {
		if (descriptor_too_short(Header, 8, "Audio control header"))
			return fStatus = B_BAD_VALUE;
		if (descriptor_too_short(Header, 8 + Header->r1.in_collection,
				"Audio control header")) {
			return fStatus = B_BAD_VALUE;
		}
		TRACE(UAC, "InterfacesCount:%d\n",	Header->r1.in_collection);
		for (size_t i = 0; i < Header->r1.in_collection; i++) {
			fStreams.PushBack(Header->r1.interface_numbers[i]);
			TRACE(UAC, "Interface[%d] number is %d\n", i, fStreams[i]);
		}
	} else {
		if (descriptor_too_short(Header, 9, "Audio control header"))
			return fStatus = B_BAD_VALUE;
		fFunctionCategory = Header->r2.function_category;
		fControlsBitmap = Header->r2.bm_controls;
		TRACE(UAC, "Function Category:%#04x\n", fFunctionCategory);
		TRACE(UAC, "Controls Bitmap:%#04x\n", fControlsBitmap);
	}

	return B_OK;
}


uint32
AudioControlInterface::GetChannelsDescription(
	Vector<multi_channel_info>& Channels, multi_description* Description,
	Vector<_AudioControl*>& Terminals, bool isForInput, uint32 streamChannels)
{
	uint32 addedChannels = 0;

	for (int32 i = 0; i < Terminals.Count(); i++) {
		AudioChannelCluster* cluster = Terminals[i]->OutCluster();
		if (cluster == NULL || cluster->ChannelsCount() <= 0) {
			TRACE(ERR, "Terminal #%d ignored due null "
				"channels cluster (%08x)\n", Terminals[i]->ID(), cluster);
			continue;
		}

		// The buffers carry as many channels as the stream format says
		// (Stream::GetBuffers()), so describe that many. The Logitech C920
		// has a microphone terminal with one channel that streams two: going
		// by the terminal, the media node took only the left one.
		uint32 channelCount = cluster->ChannelsCount();
		if (streamChannels != 0 && streamChannels != channelCount) {
			TRACE(ERR, "Terminal #%d declares %u channels, its stream carries "
				"%u; describing %u.\n", Terminals[i]->ID(),
				(unsigned)channelCount, (unsigned)streamChannels,
				(unsigned)streamChannels);
			channelCount = streamChannels;
		}

		uint32 channels = GetTerminalChannels(Channels, cluster,
			isForInput ? B_MULTI_INPUT_CHANNEL : B_MULTI_OUTPUT_CHANNEL, 0,
			channelCount);

		if (isForInput)
			Description->input_channel_count += channels;
		else
			Description->output_channel_count += channels;

		addedChannels += channels;
	}

	return addedChannels;
}


uint32
AudioControlInterface::GetTerminalChannels(Vector<multi_channel_info>& Channels,
		AudioChannelCluster* cluster, channel_kind kind, uint32 connectors,
		uint32 channelCount)
{
	if (channelCount == 0)
		channelCount = cluster->ChannelsCount();

	if (channelCount < 2) { // mono channel
		multi_channel_info info;
		info.channel_id	= Channels.Count();
		info.kind		= kind;
		info.designations= B_CHANNEL_MONO_BUS;
		info.connectors	= connectors;
		Channels.PushBack(info);

		return 1;
	}

	uint32 startCount = Channels.Count();

	// Haiku multi-aduio designations have the same bits
	// as USB Audio 2.0 cluster spatial locations :-)
	uint32 config = cluster->ChannelsConfig();
	uint32 named = 0;
	for (size_t i = 0; i < kChannels; i++) {
		if ((config & (1 << i)) != 0)
			named++;
	}
	// A cluster may give its channels no spatial locations (a stereo DAC with
	// a channel config of 0), or fewer than it has: the others take the
	// first free locations, so every channel of the stream is there.
	for (size_t i = 0; i < kChannels && named < channelCount; i++) {
		if ((config & (1 << i)) == 0) {
			config |= 1 << i;
			named++;
		}
	}

	// (and no more of them than the stream carries, should the cluster name
	// more locations than that)
	for (size_t i = 0; i < kChannels
			&& (uint32)Channels.Count() - startCount < channelCount; i++) {
		uint32 designation = 1 << i;
		if ((config & designation) == designation) {
			multi_channel_info info;
			info.channel_id	= Channels.Count();
			info.kind		= kind;
			info.designations= gDesignations[i].ch | gDesignations[i].bus;
			info.connectors	= connectors;
			Channels.PushBack(info);
		}
	}

	// Past the last known location, carry on in left/right stereo pairs, as
	// ice1712 labels all of its outputs: a channel with no designation joins
	// whatever group precedes it, so they would all end up in one.
	while ((uint32)Channels.Count() - startCount < channelCount) {
		uint32 index = Channels.Count() - startCount;
		multi_channel_info info;
		info.channel_id	= Channels.Count();
		info.kind		= kind;
		info.designations = B_CHANNEL_STEREO_BUS
			| ((index - kChannels) % 2 == 0 ? B_CHANNEL_LEFT : B_CHANNEL_RIGHT);
		info.connectors	= connectors;
		Channels.PushBack(info);
	}

	return Channels.Count() - startCount;
}


uint32
AudioControlInterface::GetBusChannelsDescription(
	Vector<multi_channel_info>& Channels, multi_description* Description)
{
	uint32 addedChannels = 0;

	// first iterate output channels
	for (AudioControlsIterator I = fOutputTerminals.Begin();
			I != fOutputTerminals.End(); I++) {
		_AudioControl* control = I->Value();
		if (static_cast<_Terminal*>(control)->IsUSBIO())
			continue;

		AudioChannelCluster* cluster = control->OutCluster();
		if (cluster == 0 || cluster->ChannelsCount() <= 0) {
			TRACE(ERR, "Terminal #%d ignored due null "
				"channels cluster (%08x)\n", control->ID(), cluster);
			continue;
		}

		uint32 channels = GetTerminalChannels(Channels,
			cluster, B_MULTI_OUTPUT_BUS);

		Description->output_bus_channel_count += channels;
		addedChannels += channels;
	}

	// input channels should follow too
	for (AudioControlsIterator I = fInputTerminals.Begin();
			I != fInputTerminals.End(); I++) {
		_AudioControl* control = I->Value();
		if (static_cast<_Terminal*>(control)->IsUSBIO())
			continue;

		AudioChannelCluster* cluster = control->OutCluster();
		if (cluster == NULL || cluster->ChannelsCount() <= 0) {
			TRACE(ERR, "Terminal #%d ignored due null "
				"channels cluster (%08x)\n", control->ID(), cluster);
			continue;
		}

		uint32 channels = GetTerminalChannels(Channels,
			cluster, B_MULTI_INPUT_BUS);

		Description->input_bus_channel_count += channels;
		addedChannels += channels;
	}

	return addedChannels;
}


void
AudioControlInterface::_HarvestRecordFeatureUnits(_AudioControl* rootControl,
		AudioControlsMap& Map, uint32 depth)
{
	if (rootControl == 0 || depth >= kMaxUnitDepth) {
		TRACE(ERR, "Not processing due NULL root control.\n");
		return;
	}

	switch(rootControl->SubType()) {
		case USB_AUDIO_AC_SELECTOR_UNIT:
			{
				SelectorUnit* unit = static_cast<SelectorUnit*>(rootControl);
				for (int i = 0; i < unit->fInputPins.Count(); i++)
					_HarvestRecordFeatureUnits(Find(unit->fInputPins[i]), Map,
						depth + 1);
				Map.Put(rootControl->ID(), rootControl);
			}
			break;

		case USB_AUDIO_AC_FEATURE_UNIT:
			Map.Put(rootControl->ID(), rootControl);
			break;
	}
}


void
AudioControlInterface::_HarvestOutputFeatureUnits(_AudioControl* rootControl,
		AudioControlsMap& Map, uint32 depth)
{
	if (rootControl == 0 || depth >= kMaxUnitDepth) {
		TRACE(ERR, "Not processing due NULL root control.\n");
		return;
	}

	switch(rootControl->SubType()) {
		case USB_AUDIO_AC_MIXER_UNIT:
			{
				MixerUnit* unit = static_cast<MixerUnit*>(rootControl);
				for (int i = 0; i < unit->fInputPins.Count(); i++)
					_HarvestOutputFeatureUnits(Find(unit->fInputPins[i]), Map,
						depth + 1);
				Map.Put(rootControl->ID(), rootControl);
			}
			break;

		case USB_AUDIO_AC_FEATURE_UNIT:
			Map.Put(rootControl->ID(), rootControl);
			break;
	}
}


/*!	Whether a volume control's range is in plain steps rather than in
	1/256 dB: no volume control spans less than a decibel.
*/
static inline bool
is_plain_step_range(int16 min, int16 max)
{
	return max > min && (int32)max - (int32)min < 256;
}


/*!	A volume in device units, rounded: with a scale of one unit per step, a
	step that arrives as 31.9999 is 32, not 31.
*/
static inline int16
round_volume(float value)
{
	return static_cast<int16>(value < 0 ? value - 0.5f : value + 0.5f);
}


/*!	A volume is given in 1/256 dB (USB Audio 1.0, 5.2.2.4.3.2; the same in
	2.0), but some devices report plain steps instead: the microphone of an
	AUKEY PC-LM1E webcam answers GET_MIN 0, GET_MAX 63 and GET_RES 1, which
	read as 1/256 dB is a range of a quarter of a decibel, and the mixer
	shows a slider that does nothing. No volume control spans less than a
	decibel, so a range that small is taken for steps: the control then
	offers the device's own values, one per step, as Linux does when the
	range it reads makes no sense in dB.
*/
void
AudioControlInterface::_CheckRawVolume(multi_mix_control& Control,
	int16 current, int16 min, int16 max, int16 resolution, float& currentGain)
{
	if (CS_FROM_CTLID(Control.id) != USB_AUDIO_VOLUME_CONTROL
		|| !is_plain_step_range(min, max)) {
		return;
	}

	Control.gain.min_gain = min;
	Control.gain.max_gain = max;
	Control.gain.granularity = resolution > 0 ? resolution : 1;
	currentGain = current;

	for (int32 i = 0; i < (int32)fRawVolumeControls.Count(); i++) {
		if (fRawVolumeControls[i] == Control.id)
			return;
	}
	fRawVolumeControls.PushBack(Control.id);
	TRACE(ERR, "Control %s: range %d to %d is under 1 dB, using it as plain "
		"steps\n", Control.name, min, max);
}


//!	The value of one unit of a volume control, in the mixer's units.
float
AudioControlInterface::_VolumeScale(int32 controlID) const
{
	for (int32 i = 0; i < (int32)fRawVolumeControls.Count(); i++) {
		if (fRawVolumeControls[i] == controlID)
			return 1.;
	}
	return 256.;
}


bool
AudioControlInterface::_InitGainLimits(multi_mix_control& Control)
{
	bool canControl = false;
	float current = 0.;
	struct _GainInfo {
		uint8	request;
		int16	data;
		float&	value;
	} gainInfos[] = {
		{ USB_AUDIO_GET_CUR, 0, current },
		{ USB_AUDIO_GET_MIN, 0, Control.gain.min_gain },
		{ USB_AUDIO_GET_MAX, 0, Control.gain.max_gain },
		{ USB_AUDIO_GET_RES, 0, Control.gain.granularity }
	};

	Control.gain.min_gain = 0.;
	Control.gain.max_gain = 100.;
	Control.gain.granularity = 1.;

	if (fADCSpecification >= 0x200) {
		// one current value, and the range as sub-ranges of minimum,
		// maximum and resolution (R2 5.2.1)
		size_t actualLength = 0;
		int16 data = 0;
		status_t status = gUSBModule->send_request(fDevice->USBDevice(),
			USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_CLASS, USB_AUDIO_V2_CUR,
			REQ_VALUE(Control.id), REQ_INDEX(Control.id), sizeof(data), &data,
			&actualLength);
		if (status != B_OK || actualLength != sizeof(data)) {
			TRACE(ERR, "Request (%04x:%04x) fail:%#08x; received %d of %d\n",
				REQ_VALUE(Control.id), REQ_INDEX(Control.id), status,
				actualLength, sizeof(data));
			return false;
		}
		current = static_cast<float>(data) / 256.;
		int16 rawCurrent = data;

		struct {
			uint16	count;
			int16	min;
			int16	max;
			int16	resolution;
		} _PACKED range;
		status = gUSBModule->send_request(fDevice->USBDevice(),
			USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_CLASS, USB_AUDIO_V2_RANGE,
			REQ_VALUE(Control.id), REQ_INDEX(Control.id), sizeof(range),
			&range, &actualLength);
		if (status == B_OK && actualLength == sizeof(range)
			&& range.count > 0) {
			Control.gain.min_gain = static_cast<float>(range.min) / 256.;
			Control.gain.max_gain = static_cast<float>(range.max) / 256.;
			Control.gain.granularity
				= static_cast<float>(range.resolution) / 256.;
			_CheckRawVolume(Control, rawCurrent, range.min, range.max,
				range.resolution, current);
		}

		TRACE(ERR, "Control %s: %f dB, from %f to %f dB, step %f dB.\n",
			Control.name, current, Control.gain.min_gain,
			Control.gain.max_gain, Control.gain.granularity);
		return true;
	}

	bool answered[B_COUNT_OF(gainInfos)] = {};
	size_t actualLength = 0;
	for (size_t i = 0; i < B_COUNT_OF(gainInfos); i++) {
		status_t status = gUSBModule->send_request(fDevice->USBDevice(),
			USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_CLASS,
			gainInfos[i].request, REQ_VALUE(Control.id),
			REQ_INDEX(Control.id), sizeof(gainInfos[i].data),
			&gainInfos[i].data, &actualLength);

		if (status != B_OK || actualLength != sizeof(gainInfos[i].data)) {
			TRACE(ERR, "Request %d (%04x:%04x) fail:%#08x; received %d of %d\n",
				i, REQ_VALUE(Control.id), REQ_INDEX(Control.id), status,
				actualLength, sizeof(gainInfos[i].data));
			continue;
		}

		if (i == 0)
			canControl = true;
		answered[i] = true;

		gainInfos[i].value = static_cast<float>(gainInfos[i].data) / 256.;
	}

	if (answered[0] && answered[1] && answered[2]) {
		_CheckRawVolume(Control, gainInfos[0].data, gainInfos[1].data,
			gainInfos[2].data, answered[3] ? gainInfos[3].data : 1, current);
	}

	TRACE(ERR, "Control %s: %f dB, from %f to %f dB, step %f dB.\n",
		Control.name, current, Control.gain.min_gain, Control.gain.max_gain,
		Control.gain.granularity);
	return canControl;
}


uint32
AudioControlInterface::_ListFeatureUnitOption(uint32 controlType,
		int32& index, int32 parentIndex, multi_mix_control_info* Info,
		FeatureUnit* unit, uint32 channel, uint32 channels)
{
	int32 startIndex = index;
	uint32 id = 0;
	uint32 flags = 0;
	strind_id string = S_null;
	const char* name = NULL;
	bool initGainLimits = false;

	switch(controlType) {
		case BMA_CTL_MUTE:
			id = USB_AUDIO_MUTE_CONTROL;
			flags = B_MULTI_MIX_ENABLE;
			string = S_MUTE;
			break;
		case BMA_CTL_VOLUME:
			id = USB_AUDIO_VOLUME_CONTROL;
			flags = B_MULTI_MIX_GAIN;
			string = S_GAIN;
			initGainLimits = true;
			break;
		case BMA_CTL_AUTOGAIN:
			id = USB_AUDIO_AUTOMATIC_GAIN_CONTROL;
			flags = B_MULTI_MIX_ENABLE;
			name = "Auto Gain";
			break;
		default:
			TRACE(ERR, "Unsupported type %#08x ignored.\n", controlType);
			return 0;
	}

	MixControlList Controls(Info);

	if (unit->HasControl(channel, controlType)) {
		uint32 masterIndex = CTL_ID(id, channel, unit->ID(), fInterface);
		Controls[index].id  = masterIndex;
		Controls[index].flags = flags;
		Controls[index].parent = parentIndex;
		Controls[index].string = string;
		if (name != NULL)
			strlcpy(Controls[index].name, name, sizeof(Controls[index].name));
		if (initGainLimits)
			_InitGainLimits(Controls[index]);

		index++;

		if (channels == 2) {
			Controls[index].id = CTL_ID(id, channel + 1, unit->ID(), fInterface);
			Controls[index].flags = flags;
			Controls[index].parent = parentIndex;
			Controls[index].master = masterIndex;
			Controls[index].string = string;
			if (name != NULL)
				strlcpy(Controls[index].name, name, sizeof(Controls[index].name));
			if (initGainLimits)
				_InitGainLimits(Controls[index]);
			index++;
		}
	}

	return index - startIndex;
}


int32
AudioControlInterface::_ListFeatureUnitControl(int32& index, int32 parentIndex,
		multi_mix_control_info* Info, _AudioControl* control)
{
	FeatureUnit* unit = static_cast<FeatureUnit*>(control);
	if (unit == 0) {
		TRACE(ERR, "Feature Unit for null control ignored.\n");
		return 0;
	}

	if (index + 4 > Info->control_count) {
		TRACE(ERR, "Could not list feature control group."
			" Limit %d of %d has been reached.\n",
			index, Info->control_count);
		return 0;
	}

	AudioChannelCluster* cluster = unit->OutCluster();
	if (cluster == 0) {
		TRACE(ERR, "Control %s with null cluster ignored.\n", unit->Name());
		return 0;
	}

	struct _ChannelInfo {
		const char*	Name;
		uint8		channels;
		uint32		Mask;
	} channelInfos[] = {
		{ "",			1, 0 },	// Master channel entry - no bitmask
		{ "",			2, B_CHANNEL_LEFT | B_CHANNEL_RIGHT },
		{ "Left",		1, B_CHANNEL_LEFT	},
		{ "Right",		1, B_CHANNEL_RIGHT	},
		{ "Center",		1, B_CHANNEL_CENTER },
		{ "L.F.E.",		1, B_CHANNEL_SUB	},
		{ "Back",		2, B_CHANNEL_REARLEFT | B_CHANNEL_REARRIGHT },
		{ "Back Left",	1, B_CHANNEL_REARLEFT	},
		{ "Back Right",	1, B_CHANNEL_REARRIGHT	},
		{ "Front of Center",		2, B_CHANNEL_FRONT_LEFT_CENTER
										| B_CHANNEL_FRONT_RIGHT_CENTER },
		{ "Front Left of Center",	1, B_CHANNEL_FRONT_LEFT_CENTER	},
		{ "Front Right of Center",	1, B_CHANNEL_FRONT_RIGHT_CENTER	},
		{ "Back Center",		1, B_CHANNEL_BACK_CENTER },
		{ "Side",				2, B_CHANNEL_SIDE_LEFT | B_CHANNEL_SIDE_RIGHT },
		{ "Side Left",			1, B_CHANNEL_SIDE_LEFT },
		{ "Side Right",			1, B_CHANNEL_SIDE_RIGHT },
		{ "Top Center",			1, B_CHANNEL_TOP_CENTER },
		{ "Top Front Left",		1, B_CHANNEL_TOP_FRONT_LEFT },
		{ "Top Front Center",	1, B_CHANNEL_TOP_FRONT_CENTER },
		{ "Top Front Right",	1, B_CHANNEL_TOP_FRONT_RIGHT },
		{ "Top Back Left",		1, B_CHANNEL_TOP_BACK_LEFT },
		{ "Top Back Center",	1, B_CHANNEL_TOP_BACK_CENTER },
		{ "Top Back Right",		1, B_CHANNEL_TOP_BACK_RIGHT }
	};

	MixControlList Controls(Info);

	uint32 channelsConfig = cluster->ChannelsConfig();
	int32 groupIndex = 0;
	int32 channel = 0;
	int32 masterIndex = 0;	// in case master channel has no volume
							// control - add following "L+R" channels into it

	for (size_t i = 0; i < B_COUNT_OF(channelInfos); i++) {
		if ((channelsConfig & channelInfos[i].Mask) != channelInfos[i].Mask) {
			// ignore non-listed and possibly non-paired stereo channels.
			//	note that master channel with zero mask pass this check! ;-)
			continue;
		}

		if (masterIndex == 0) {
			groupIndex = index;
			Controls[index].id = groupIndex;
			Controls[index].flags = B_MULTI_MIX_GROUP;
			Controls[index].parent = parentIndex;
			snprintf(Controls[index].name, sizeof(Controls[index].name),
				"%s %s", unit->Name(), channelInfos[i].Name);
			index++;
		} else {
			groupIndex = masterIndex;
			masterIndex = 0;
		}

		// First list possible Mute controls
		_ListFeatureUnitOption(BMA_CTL_MUTE, index, groupIndex, Info,
				unit, channel, channelInfos[i].channels);

		// Gain controls may be usefull too
		if (_ListFeatureUnitOption(BMA_CTL_VOLUME, index, groupIndex, Info,
				unit, channel, channelInfos[i].channels) == 0) {
			masterIndex = (i == 0) ? groupIndex : 0 ;
			TRACE(UAC, "channel:%d set master index to %d\n",
				channel, masterIndex);
		}

		// Auto Gain checkbox will be listed too
		_ListFeatureUnitOption(BMA_CTL_AUTOGAIN, index, groupIndex, Info,
			unit, channel, channelInfos[i].channels);

		// Now check if the group filled with something usefull.
		// In case no controls were added into it - "remove" it
		if (Controls[index - 1].flags == B_MULTI_MIX_GROUP) {
			Controls[index - 1].id = 0;
			index--;

			masterIndex = 0;
		}

		channel += channelInfos[i].channels;

		// remove bits for already processed channels - this prevent from
		// duplication of the stereo channels as "orphaned" ones and optimize
		// exit from this iterations after all channels are processed.
		channelsConfig &= ~channelInfos[i].Mask;

		if (0 == channelsConfig)
			break;
	}

	if (channelsConfig > 0)
		TRACE(ERR, "Following channels were not processed: %#08x.\n",
			channelsConfig);

	// return last group index to stick possible selector unit to it. ;-)
	return groupIndex;
}


void
AudioControlInterface::_ListSelectorUnitControl(int32& index, int32 parentGroup,
		multi_mix_control_info* Info, _AudioControl* control)
{
	SelectorUnit* selector = static_cast<SelectorUnit*>(control);
	if (selector == 0 || selector->SubType() != USB_AUDIO_AC_SELECTOR_UNIT)
		return;

	if ((index + 1 + selector->fInputPins.Count()) > Info->control_count) {
		TRACE(ERR, "Could not list selector control."
			" Limit %d of %d has been reached.\n",
			index, Info->control_count);
		return;
	}

	MixControlList Controls(Info);

	int32 recordMUX = CTL_ID(0, 0, selector->ID(), fInterface);
	Controls[index].id	= recordMUX;
	Controls[index].flags = B_MULTI_MIX_MUX;
	Controls[index].parent = parentGroup;
	Controls[index].string = S_null;
	strlcpy(Controls[index].name, "Source", sizeof(Controls[index].name));
	index++;

	for (int i = 0; i < selector->fInputPins.Count(); i++) {
		Controls[index].id = CTL_ID(0, 1, selector->ID(), fInterface);
		Controls[index].flags = B_MULTI_MIX_MUX_VALUE;
		Controls[index].master = 0;
		Controls[index].string = S_null;
		Controls[index].parent = recordMUX;
		_AudioControl* control = Find(selector->fInputPins[i]);
		if (control != NULL)
			strlcpy(Controls[index].name,
				control->Name(), sizeof(Controls[index].name));
		else
			snprintf(Controls[index].name,
				sizeof(Controls[index].name), "Input #%d", i + 1);
		index++;
	}
}


size_t
AudioControlInterface::_CollectMixerUnitControls(
		const uint32 controlIds[kChannels][kChannels],
		size_t inLeft, size_t outLeft, size_t inRight, size_t outRight,
		const char* inputName, const char* name,
		Vector<multi_mix_control>& Controls)
{
	size_t count = 0;
	uint32 leftId = controlIds[inLeft][outLeft];
	uint32 rightId = controlIds[inRight][outRight];

//	TRACE(UAC, "left:%d %d: %08x; right:%d %d: %08x\n",
//			inLeft, outLeft, leftId, inRight, outRight, rightId);

	multi_mix_control control;
	memset(&control, 0, sizeof(multi_mix_control));
	snprintf(control.name, sizeof(control.name), "%s %s", inputName, name);

	for (size_t i = 0; i < 2; i++) {
		if (leftId != 0 || rightId != 0) {
			control.flags = B_MULTI_MIX_GROUP;
			control.string = S_null;
			Controls.PushBack(control);

			int gainControls = 0;
			if (leftId != 0) {
				control.id = leftId;
				control.flags = B_MULTI_MIX_GAIN;
				control.string = S_GAIN;
				if (_InitGainLimits(control)) {
					gainControls++;
					Controls.PushBack(control);
				}
			}

			if (rightId != 0) {
				control.id = rightId;
				control.flags = B_MULTI_MIX_GAIN;
				control.string = S_GAIN;
				control.master = leftId;
				if (_InitGainLimits(control)) {
					gainControls++;
					Controls.PushBack(control);
				}
			}

			// remove empty mix group
			if (gainControls == 0)
				Controls.PopBack();
			else
				count++;
		}

		// take care about surround bus
		if (inLeft == inRight)
			break;
		// handle possible reverse controls
		leftId = controlIds[inLeft][outRight];
		rightId = controlIds[inRight][outLeft];
		snprintf(control.name, sizeof(control.name),
			"%s %s (Reverse)", inputName, name);
	}

	return count;
}


void
AudioControlInterface::_ListMixerUnitControls(int32& index,
		multi_mix_control_info* Info, Vector<multi_mix_control>& controls)
{
	MixControlList Controls(Info);
	uint32 groupParent = 0;
	uint32 gainParent = 0;
	for (Vector<multi_mix_control>::Iterator I = controls.Begin();
			I != controls.End() && index < Info->control_count; I++) {
		Controls[index] = *I;
		switch (I->flags) {
			case B_MULTI_MIX_GROUP:
				Controls[index].id = index;
				Controls[index].parent = groupParent;
				if (groupParent == 0) {
					Controls[index].id |= 0x10000;
					groupParent = Controls[index].id;
				}
				gainParent = Controls[index].id;
				break;
			case B_MULTI_MIX_GAIN:
				Controls[index].parent = gainParent;
				break;
			default:
				TRACE(ERR, "Control type %d ignored\n", I->flags);
				continue;
		}

		index++;
	}

	if (index == Info->control_count)
		TRACE(ERR, "Control count limit %d has been reached.\n", index);
}


void
AudioControlInterface::_ListMixControlsForMixerUnit(int32& index,
		multi_mix_control_info* Info, _AudioControl* control)
{
	MixerUnit* mixer = static_cast<MixerUnit*>(control);
	if (mixer == 0 || mixer->SubType() != USB_AUDIO_AC_MIXER_UNIT)
		return;

	struct _ChannelPair {
		size_t inLeft;
		size_t inRight;
		const char* name;
	} channelPairs[] = {
		{ 0, 1, "" },
		{ 2, 2, "Center" },
		{ 3, 3, "L.F.E" },
		{ 4, 5, "Back" },
		{ 6, 7, "Front of Center" },
		{ 8, 8, "Back Center" },
		{ 9, 10, "Side" },
		{ 11, 11, "Top Center" },
		{ 12, 14, "Top Front" },
		{ 13, 13, "Top Front Center" },
		{ 15, 17, "Top Back" },
		{ 16, 16, "Top Back Center" }
	};

	Vector<_MixPageCollector*> mixControls;

	_MixPageCollector* genericPage = new(std::nothrow) _MixPageCollector("Mixer");
	mixControls.PushBack(genericPage);

	// page for extended in (>2) and out (>2) mixer controls
	size_t controlsOnExMixerPage = 0;
	_MixPageCollector* exMixerPage = new(std::nothrow) _MixPageCollector("Mixer");

	AudioChannelCluster* outCluster = mixer->OutCluster();

	int inOffset = 0;
	for (int iPin = 0; iPin < mixer->fInputPins.Count(); iPin++) {
		_AudioControl* control = Find(mixer->fInputPins[iPin]);
		AudioChannelCluster* inCluster = NULL;
		if (control != NULL)
			inCluster = control->OutCluster();
		if (inCluster == NULL) {
			TRACE(ERR, "control %p cluster %p failed!\n", control, inCluster);
			break;
		}

		// at first - collect programmable control ids
		uint32 controlIds[kChannels][kChannels] = { { 0 } };

		int inChannel = 0;
		for (size_t in = 0; in < kChannels
				&& inChannel < inCluster->ChannelsCount(); in++) {
			if ((inCluster->ChannelsConfig() & (1 << in)) == 0)
				continue;

			for (size_t out = 0, outChannel = 0; out < kChannels
					&& outChannel < outCluster->ChannelsCount(); out++) {
				if ((outCluster->ChannelsConfig() & (1 << out)) == 0)
					continue;

				if (mixer->IsControlProgrammable(
						inOffset + inChannel, outChannel)) {
					if (SpecReleaseNumber() < 0x200)
						// USB Audio 1.0 uses ICN/OCN for request
						controlIds[in][out] = CTL_ID(inOffset + inChannel + 1,
							outChannel + 1, mixer->ID(), fInterface);
					else
						// USB Audio 2.0 uses CS/MCN for request
						controlIds[in][out] = CTL_ID(USB_AUDIO_MIXER_CONTROL,
							(inOffset + inChannel) * outCluster->ChannelsCount()
							+ outChannel, mixer->ID(), fInterface);
				}

				outChannel++;
			}

			inChannel++;
		}

		inOffset += inChannel;

		for (size_t in = 0; in < kChannels; in++)
			for (size_t out = 0; out < kChannels; out++)
				if (controlIds[in][out] != 0)
					TRACE(UAC, "ctrl:%08x for in %d; out %d;\n",
						controlIds[in][out], in, out);

		// second step - distribute controls on
		// mixer pages in logical groups
		uint32 exChannelsMask = ~(B_CHANNEL_LEFT | B_CHANNEL_RIGHT);
		bool inIsEx = (inCluster->ChannelsConfig() & exChannelsMask) != 0;
		bool outIsEx = (outCluster->ChannelsConfig() & exChannelsMask) != 0;

		if (!inIsEx && !outIsEx) {
			// heap up all mono and stereo controls into single "Mixer" page
			for (size_t i = 0; i < 2; i++)
				_CollectMixerUnitControls(controlIds,
					kLeftChannel, channelPairs[i].inLeft,
					kRightChannel, channelPairs[i].inRight,
					control->Name(), channelPairs[i].name,
					*mixControls[0]);
			continue; // go next input cluster
		}

		if (!outIsEx) {
			// special case - extended (>2 channels) input cluster
			// connected to 2-channels output - add into generic "Mixer" page
			for (size_t i = 0; i < B_COUNT_OF(channelPairs); i++)
				_CollectMixerUnitControls(controlIds,
					channelPairs[i].inLeft, kLeftChannel,
					channelPairs[i].inRight, kRightChannel,
					control->Name(), channelPairs[i].name,
					*mixControls[0]);
			continue; // go next input cluster
		}

		// make separate mixer pages for set of extended (>2) input
		// channels connected to extended (>2 channels) output
		for (size_t in = 0; in < B_COUNT_OF(channelPairs); in++) {
			for (size_t out = 0; out < B_COUNT_OF(channelPairs); out++) {
				char outName[sizeof(Info->controls->name)] = { 0 };
				if (in == out)
					strlcpy(outName, channelPairs[out].name, sizeof(outName));
				else
					snprintf(outName, sizeof(outName), "%s to %s",
						channelPairs[in].name, channelPairs[out].name);

				controlsOnExMixerPage += _CollectMixerUnitControls(controlIds,
					channelPairs[in].inLeft, channelPairs[out].inLeft,
					channelPairs[in].inRight, channelPairs[out].inRight,
					control->Name(), outName, *exMixerPage);
			}

			if (controlsOnExMixerPage >= 6) {
				mixControls.PushBack(exMixerPage);
				exMixerPage = new(std::nothrow) _MixPageCollector("Mixer");
				controlsOnExMixerPage = 0;
			}
		}
	}

	if (exMixerPage->Count() > 1)
		mixControls.PushBack(exMixerPage);
	else
		delete exMixerPage;

	// final step - fill multiaudio controls info with
	// already structured pages/controls info arrays
	for (Vector<_MixPageCollector*>::Iterator I = mixControls.Begin();
			I != mixControls.End(); I++) {
		Vector<multi_mix_control>* controls = *I;
			TRACE(UAC, "controls count: %d\n", controls->Count());
		if (controls->Count() > 1)
			_ListMixerUnitControls(index, Info, *controls);
		delete controls;
	}
}


void
AudioControlInterface::_ListMixControlsPage(int32& index,
		multi_mix_control_info* Info, AudioControlsMap& Map, const char* Name)
{
	MixControlList Controls(Info);
	int32 groupIndex = index | 0x10000;
	Controls[index].id	= groupIndex;
	Controls[index].flags = B_MULTI_MIX_GROUP;
	Controls[index].parent = 0;
	strlcpy(Controls[index].name, Name, sizeof(Controls[index].name));
	index++;

	int32 group = groupIndex;
	for (AudioControlsIterator I = Map.Begin(); I != Map.End(); I++) {
		TRACE(UAC, "%s control %d listed.\n", Name, I->Value()->ID());
		switch(I->Value()->SubType()) {
			case USB_AUDIO_AC_FEATURE_UNIT:
				group = _ListFeatureUnitControl(index, groupIndex,
					Info, I->Value());
				break;
			case USB_AUDIO_AC_SELECTOR_UNIT:
				_ListSelectorUnitControl(index, group, Info, I->Value());
				break;
			default:
				break;
		}
	}
}


status_t
AudioControlInterface::ListMixControls(multi_mix_control_info* Info)
{
	// first harvest feature units that assigned to output terminal(s)
	AudioControlsMap RecordControlsMap;
	AudioControlsMap OutputControlsMap;

	for (AudioControlsIterator I = fOutputTerminals.Begin();
			I != fOutputTerminals.End(); I++) {
		_Terminal* terminal = static_cast<_Terminal*>(I->Value());
		if (terminal->IsUSBIO())
			_HarvestRecordFeatureUnits(terminal, RecordControlsMap);
		else
			_HarvestOutputFeatureUnits(terminal, OutputControlsMap);
	}

	// separate input and output Feature units
	// and collect mixer units that can be controlled
	AudioControlsMap InputControlsMap;
	AudioControlsMap MixerControlsMap;

	for (AudioControlsIterator I = fAudioControls.Begin();
			I != fAudioControls.End(); I++) {
		_AudioControl* control = I->Value();

		if (control->SubType() == USB_AUDIO_AC_MIXER_UNIT) {
			MixerUnit* mixerControl = static_cast<MixerUnit*>(control);
			if (mixerControl->HasProgrammableControls())
				MixerControlsMap.Put(control->ID(), control);
			continue;
		}

		// filter out feature units
		if (control->SubType() != USB_AUDIO_AC_FEATURE_UNIT)
			continue;

		// ignore controls that are already in the output controls maps
		if (RecordControlsMap.Find(control->ID()) != RecordControlsMap.End()
			|| OutputControlsMap.Find(control->ID()) != OutputControlsMap.End())
			continue;

		_AudioControl* sourceControl = Find(control->SourceID());
		if (sourceControl != 0
				&& sourceControl->SubType() == USB_AUDIO_AC_INPUT_TERMINAL)
			InputControlsMap.Put(control->ID(), control);
		else
			OutputControlsMap.Put(control->ID(), control);
	}

	const int32 capacity = Info->control_count;
	int32 index = 0;
	if (InputControlsMap.Count() > 0)
		_ListMixControlsPage(index, Info, InputControlsMap, "Input");

	if (OutputControlsMap.Count() > 0)
		_ListMixControlsPage(index, Info, OutputControlsMap, "Output");

	if (RecordControlsMap.Count() > 0)
		_ListMixControlsPage(index, Info, RecordControlsMap, "Record");


	for (AudioControlsIterator I = MixerControlsMap.Begin();
			I != MixerControlsMap.End(); I++)
		_ListMixControlsForMixerUnit(index, Info, I->Value());

	// (what did not fit was not written, see MixControlList)
	Info->control_count = min_c(index, capacity);

	return B_OK;
}


/*!	Whether a failed control request means the device is going away: the
	media node keeps polling its controls, and between the unplug and
	Device::Removed() its requests come back cancelled.
*/
static bool
device_is_leaving(status_t status)
{
	return status == B_CANCELED || status == B_DEV_NOT_READY;
}


status_t
AudioControlInterface::GetMix(multi_mix_value_info* Info)
{
	status_t result = B_OK;

	for (int32 i = 0; i < Info->item_count; i++) {
		uint16 length = 0;
		int16 data = 0;

		_AudioControl* control = Find(ID_FROM_CTLID(Info->values[i].id));
		if (control == NULL) {
			TRACE(ERR, "No control found for unit id %#02x. Ignore it.\n",
				ID_FROM_CTLID(Info->values[i].id));
			continue;
		}

		switch (control->SubType()) {
			case USB_AUDIO_AC_FEATURE_UNIT:
				switch(CS_FROM_CTLID(Info->values[i].id)) {
					case USB_AUDIO_VOLUME_CONTROL:
						length = 2;
						break;
					case USB_AUDIO_MUTE_CONTROL:
					case USB_AUDIO_AUTOMATIC_GAIN_CONTROL:
						length = 1;
						break;
					default:
						TRACE(ERR, "Unsupported control id:%08x of type %#02x "
							"ignored.\n", ID_FROM_CTLID(Info->values[i].id),
							CS_FROM_CTLID(Info->values[i].id));
						continue;
				}
				break;
			case USB_AUDIO_AC_SELECTOR_UNIT:
				length = 1;
				break;
			case USB_AUDIO_AC_MIXER_UNIT:
				length = 2;
				break;
			default:
				TRACE(ERR, "Control id:%08x of type %d is not supported\n",
					ID_FROM_CTLID(Info->values[i].id), control->SubType());
				continue;
		}

		size_t actualLength = 0;
		status_t status = gUSBModule->send_request(fDevice->USBDevice(),
			USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_CLASS, _GetCurRequest(),
			REQ_VALUE(Info->values[i].id), REQ_INDEX(Info->values[i].id),
			length, &data, &actualLength);

		if (status == B_DEV_CRC_ERROR) {
			// A transaction error, which also happens on a live device: this
			// value stays unread, so say so instead of B_OK.
			result = B_DEV_NOT_READY;
			continue;
		}
		if (device_is_leaving(status)) {
			// the values left in Info would be stale
			return B_DEV_NOT_READY;
		}
		if (status != B_OK || actualLength != length) {
			TRACE(ERR, "Request (%04x:%04x) failed:%#08x; received %d of %d\n",
				REQ_VALUE(Info->values[i].id), REQ_INDEX(Info->values[i].id),
				status, actualLength, length);
			continue;
		}

		switch (control->SubType()) {
			case USB_AUDIO_AC_FEATURE_UNIT:
				switch(CS_FROM_CTLID(Info->values[i].id)) {
					case USB_AUDIO_VOLUME_CONTROL:
						Info->values[i].gain = static_cast<float>(data)
							/ _VolumeScale(Info->values[i].id);
						TRACE(MIX, "Gain control %d; channel: %d; is %f dB.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].gain);
						break;
					case USB_AUDIO_MUTE_CONTROL:
						Info->values[i].enable = data > 0;
						TRACE(MIX, "Mute control %d; channel: %d; is %d.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].enable);
						break;
					case USB_AUDIO_AUTOMATIC_GAIN_CONTROL:
						Info->values[i].enable = data > 0;
						TRACE(MIX, "AGain control %d; channel: %d; is %d.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].enable);
						break;
					default:
						break;
				}
				break;
			case USB_AUDIO_AC_SELECTOR_UNIT:
				Info->values[i].mux = data - 1;
				TRACE(MIX, "Selector control %d; is %d.\n",
					ID_FROM_CTLID(Info->values[i].id),
					Info->values[i].mux);
				break;
			case USB_AUDIO_AC_MIXER_UNIT:
				Info->values[i].gain = static_cast<float>(data) / 256.;
				TRACE(MIX, "Mixer #%d channels in: %d; out: %d; is %f dB.\n",
					ID_FROM_CTLID(Info->values[i].id),
					CS_FROM_CTLID(Info->values[i].id),
					CN_FROM_CTLID(Info->values[i].id),
					Info->values[i].gain);
				break;
		}
	}

	return result;
}


status_t
AudioControlInterface::SetMix(multi_mix_value_info* Info)
{
	status_t result = B_OK;

	for (int32 i = 0; i < Info->item_count; i++) {
		uint16 length = 0;
		int16 data = 0;

		_AudioControl* control = Find(ID_FROM_CTLID(Info->values[i].id));
		if (control == NULL) {
			TRACE(ERR, "No control found for unit id %#02x. Ignore it.\n",
				ID_FROM_CTLID(Info->values[i].id));
			continue;
		}

		switch (control->SubType()) {
			case USB_AUDIO_AC_FEATURE_UNIT:
				switch(CS_FROM_CTLID(Info->values[i].id)) {
					case USB_AUDIO_VOLUME_CONTROL:
						data = round_volume(Info->values[i].gain
							* _VolumeScale(Info->values[i].id));
						length = 2;
						TRACE(MIX, "Gain control %d; channel: %d; "
							"about to set to %f dB.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].gain);
						break;
					case USB_AUDIO_MUTE_CONTROL:
						data = (Info->values[i].enable ? 1 : 0);
						length = 1;
						TRACE(MIX, "Mute control %d; channel: %d; "
							"about to set to %d.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].enable);
						break;
					case USB_AUDIO_AUTOMATIC_GAIN_CONTROL:
						data = (Info->values[i].enable ? 1 : 0);
						length = 1;
						TRACE(MIX, "AGain control %d; channel: %d; "
							"about to set to %d.\n",
							ID_FROM_CTLID(Info->values[i].id),
							CN_FROM_CTLID(Info->values[i].id),
							Info->values[i].enable);
						break;
					default:
						TRACE(ERR, "Unsupported control id:%08x of type %#02x "
							"ignored.\n", ID_FROM_CTLID(Info->values[i].id),
							CS_FROM_CTLID(Info->values[i].id));
						continue;
				}
				break;
			case USB_AUDIO_AC_SELECTOR_UNIT:
				data = Info->values[i].mux + 1;
				length = 1;
				TRACE(MIX, "Selector Control %d about to set to %d.\n",
					ID_FROM_CTLID(Info->values[i].id),
					Info->values[i].mux);
				break;
			case USB_AUDIO_AC_MIXER_UNIT:
				data = static_cast<int16>(Info->values[i].gain * 256.);
				length = 2;
				TRACE(MIX, "Mixer %d channels in: %d; out: %d; "
					"about to set to %f dB.\n",
					ID_FROM_CTLID(Info->values[i].id),
					CS_FROM_CTLID(Info->values[i].id),
					CN_FROM_CTLID(Info->values[i].id),
					Info->values[i].gain);
				break;
			default:
				TRACE(ERR, "Control id:%08x of type %d is not supported\n",
					Info->values[i].id, control->SubType());
				continue;
		}

		size_t actualLength = 0;
		status_t status = gUSBModule->send_request(fDevice->USBDevice(),
			USB_REQTYPE_INTERFACE_OUT | USB_REQTYPE_CLASS, USB_AUDIO_SET_CUR,
			REQ_VALUE(Info->values[i].id), REQ_INDEX(Info->values[i].id),
			length, &data, &actualLength);

		if (status == B_DEV_CRC_ERROR) {
			// also happens on a live device: set the other items, and say
			// that this one was not
			result = B_DEV_NOT_READY;
			continue;
		}
		if (device_is_leaving(status))
			return B_DEV_NOT_READY;
		if (status != B_OK || actualLength != length) {
			TRACE(ERR, "Request (%04x:%04x) failed:%#08x; send %d of %d\n",
				REQ_VALUE(Info->values[i].id), REQ_INDEX(Info->values[i].id),
				status, actualLength, length);
			continue;
		}

		TRACE(MIX, "Value set OK\n");
	}

	return result;
}



/*!	A USB Audio 2.0 class request to an entity of this function: request
	USB_AUDIO_V2_CUR or USB_AUDIO_V2_RANGE, value the control selector << 8
	| the channel.
*/
status_t
AudioControlInterface::_ClassRequest(bool in, uint8 request, uint16 value,
	uint8 entity, uint16 length, void* data, size_t* actualLength)
{
	*actualLength = 0;
	return gUSBModule->send_request(fDevice->USBDevice(),
		(in ? USB_REQTYPE_INTERFACE_IN : USB_REQTYPE_INTERFACE_OUT)
			| USB_REQTYPE_CLASS,
		request, value, entity << 8 | fInterface, length, data, actualLength);
}


/*!	The clock source behind a terminal's clock: selectors and multipliers
	are followed to it.
*/
ClockSource*
AudioControlInterface::FindClockSource(uint8 clockID)
{
	for (int32 hops = 0; hops < 8; hops++) {
		_AudioControl* control = Find(clockID);
		if (control == NULL) {
			TRACE(ERR, "No clock entity %d\n", clockID);
			return NULL;
		}

		switch (control->SubType()) {
			case USB_AUDIO_AC_CLOCK_SOURCE_R2:
				return static_cast<ClockSource*>(control);

			case USB_AUDIO_AC_CLOCK_MULTIPLIER_R2:
				// (the rate it makes is not this one, but no device seen
				// yet has one)
				clockID = static_cast<ClockMultiplier*>(control)
					->ClockSourceID();
				break;

			case USB_AUDIO_AC_CLOCK_SELECTOR_R2:
			{
				ClockSelector* selector = static_cast<ClockSelector*>(control);
				uint8 pin = 1;
				size_t actualLength = 0;
				if (selector->CanReadSelection()) {
					status_t status = _ClassRequest(true, USB_AUDIO_V2_CUR,
						USB_AUDIO_CX_CLOCK_SELECTOR_CONTROL << 8, clockID,
						sizeof(pin), &pin, &actualLength);
					if (status == B_TIMED_OUT) {
						// (a device that is going away: do not wait more)
						TRACE(ERR, "Clock selector %d does not answer\n",
							clockID);
						return NULL;
					}
					if (status != B_OK || actualLength != sizeof(pin)
						|| pin == 0) {
						pin = 1;
					}
				}
				clockID = selector->InputPin(pin - 1);
				if (clockID == 0)
					clockID = selector->InputPin(0);
				TRACE(UAC, "Clock selector %d is at pin %d: clock %d\n",
					control->ID(), pin, clockID);
				break;
			}

			default:
				TRACE(ERR, "Entity %d is no clock\n", clockID);
				return NULL;
		}
	}

	TRACE(ERR, "Clock %d: no clock source found\n", clockID);
	return NULL;
}


/*!	The sampling rates the clock behind clockID can run at, of the usual
	ones. The device gives them as sub-ranges of a minimum, a maximum and a
	resolution (a list of single rates has the minimum equal to the maximum).
*/
status_t
AudioControlInterface::GetClockRates(uint8 clockID, Vector<uint32>& rates)
{
	static const uint32 kRates[] = {
		8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000,
		88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000
	};
	static const size_t kMaxSubRanges = 32;

	rates.MakeEmpty();

	ClockSource* source = FindClockSource(clockID);
	if (source == NULL)
		return B_ERROR;

	uint16 count = 0;
	size_t actualLength = 0;
	status_t status = _ClassRequest(true, USB_AUDIO_V2_RANGE,
		USB_AUDIO_CS_SAM_FREQ_CONTROL << 8, source->ID(), sizeof(count),
		&count, &actualLength);
	count = B_LENDIAN_TO_HOST_INT16(count);
	if (status == B_TIMED_OUT) {
		TRACE(ERR, "Clock %d does not answer\n", source->ID());
		return status;
	}
	if (status != B_OK || actualLength != sizeof(count) || count == 0) {
		// then at least the rate it runs at
		uint32 current = 0;
		status = _ClassRequest(true, USB_AUDIO_V2_CUR,
			USB_AUDIO_CS_SAM_FREQ_CONTROL << 8, source->ID(), sizeof(current),
			&current, &actualLength);
		TRACE(ERR, "Clock %d has no rate range; it runs at %u Hz (%s)\n",
			source->ID(), B_LENDIAN_TO_HOST_INT32(current), strerror(status));
		if (status != B_OK || actualLength != sizeof(current))
			return status != B_OK ? status : B_ERROR;
		rates.PushBack(B_LENDIAN_TO_HOST_INT32(current));
		return B_OK;
	}

	if (count > kMaxSubRanges)
		count = kMaxSubRanges;
	size_t length = 2 + 12 * count;
	uint8* data = (uint8*)malloc(length);
	if (data == NULL)
		return B_NO_MEMORY;

	status = _ClassRequest(true, USB_AUDIO_V2_RANGE,
		USB_AUDIO_CS_SAM_FREQ_CONTROL << 8, source->ID(), length, data,
		&actualLength);
	if (status != B_OK || actualLength < 2 + 12) {
		TRACE(ERR, "Clock %d rate ranges: %s, %d bytes\n", source->ID(),
			strerror(status), (int)actualLength);
		free(data);
		return status != B_OK ? status : B_ERROR;
	}

	size_t subRanges = (actualLength - 2) / 12;
	for (size_t i = 0; i < B_COUNT_OF(kRates); i++) {
		for (size_t r = 0; r < subRanges; r++) {
			uint32 range[3];
			memcpy(range, data + 2 + 12 * r, sizeof(range));
			uint32 min = B_LENDIAN_TO_HOST_INT32(range[0]);
			uint32 max = B_LENDIAN_TO_HOST_INT32(range[1]);
			uint32 resolution = B_LENDIAN_TO_HOST_INT32(range[2]);
			if (kRates[i] < min || kRates[i] > max)
				continue;
			if (resolution != 0 && (kRates[i] - min) % resolution != 0)
				continue;
			rates.PushBack(kRates[i]);
			break;
		}
	}

	for (size_t r = 0; r < subRanges; r++) {
		uint32 range[3];
		memcpy(range, data + 2 + 12 * r, sizeof(range));
		TRACE(UAC, "Clock %d range %d: %u - %u Hz, step %u\n", source->ID(),
			(int)r, B_LENDIAN_TO_HOST_INT32(range[0]),
			B_LENDIAN_TO_HOST_INT32(range[1]),
			B_LENDIAN_TO_HOST_INT32(range[2]));
	}

	free(data);
	return rates.Count() > 0 ? B_OK : B_BAD_VALUE;
}


status_t
AudioControlInterface::SetClockRate(uint8 clockID, uint32 rate)
{
	ClockSource* source = FindClockSource(clockID);
	if (source == NULL)
		return B_ERROR;

	status_t status = B_OK;
	size_t actualLength = 0;
	if (source->CanSetFrequency()) {
		uint32 value = B_HOST_TO_LENDIAN_INT32(rate);
		status = _ClassRequest(false, USB_AUDIO_V2_CUR,
			USB_AUDIO_CS_SAM_FREQ_CONTROL << 8, source->ID(), sizeof(value),
			&value, &actualLength);
		if (status != B_OK) {
			TRACE(ERR, "Clock %d: setting %u Hz failed: %s\n", source->ID(),
				rate, strerror(status));
		}
	}

	uint32 current = 0;
	status_t readStatus = _ClassRequest(true, USB_AUDIO_V2_CUR,
		USB_AUDIO_CS_SAM_FREQ_CONTROL << 8, source->ID(), sizeof(current),
		&current, &actualLength);
	current = B_LENDIAN_TO_HOST_INT32(current);

	uint8 valid = 1;
	if (source->CanReadValidity()) {
		_ClassRequest(true, USB_AUDIO_V2_CUR,
			USB_AUDIO_CS_CLOCK_VALID_CONTROL << 8, source->ID(), sizeof(valid),
			&valid, &actualLength);
	}

	// (a device may take a moment to say it runs at the new rate: that is
	// only logged)
	TRACE(ERR, "Clock %d at %u Hz (%u asked, %s), %s\n", source->ID(),
		current, rate, strerror(readStatus), valid ? "valid" : "not valid");

	return status;
}
