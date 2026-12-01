/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AUDIO_H
#define APPLE_AUDIO_H


#include <Drivers.h>
#include <KernelExport.h>
#include <device_manager.h>
#include <i2c.h>
#include <lock.h>
	// (before hmulti_audio.h: the kernel's ASSERT, not the Support Kit's)
#include <hmulti_audio.h>

#include "apple_dart.h"
#include "apple_soc.h"
#include "audio_tree.h"


#define APPLE_AUDIO_DRIVER_MODULE_NAME \
	"drivers/audio/hmulti/apple_audio/driver_v1"
#define APPLE_AUDIO_DEVICE_MODULE_NAME \
	"drivers/audio/hmulti/apple_audio/device_v1"
#define APPLE_AUDIO_DEVICE_PATH	"audio/hmulti/apple/0"
#define APPLE_AUDIO_SETTINGS	"apple_audio"

#define TRACE(x...) do { if (gAppleAudioTrace) dprintf("apple_audio: " x); } \
	while (0)
#define INFO(x...) dprintf("apple_audio: " x)
#define ERROR(x...) dprintf("apple_audio: " x)

// One rate, as Linux and OpenBSD run this hardware; frames of two slots of
// 32 bits, of which the codec takes 24. Samples are 32 bit words in memory
// (B_FMT_24BIT: the Media Kit's 32 bit integers, the upper 24 bits used).
#define AUDIO_RATE				48000
#define AUDIO_CHANNELS			2
#define AUDIO_SLOT_BITS			32
#define AUDIO_FRAME_BITS		(AUDIO_CHANNELS * AUDIO_SLOT_BITS)
#define AUDIO_BIT_CLOCK			(AUDIO_RATE * AUDIO_FRAME_BITS)
#define AUDIO_BUFFER_COUNT		2
#define AUDIO_DEFAULT_FRAMES	1024
#define AUDIO_MIN_FRAMES		256
#define AUDIO_MAX_FRAMES		4096


extern bool gAppleAudioTrace;


/*!	One direction: a DMA channel and the buffers it goes round. */
struct audio_stream {
	bool			capture;
	uint32			channel;
		// of the DMA controller

	area_id			area;
	uint8*			buffers;
	size_t			buffer_bytes;
		// of one buffer
	size_t			area_size;
	uint64			device_address;
		// of the area, as the DMA controller sees it
	bool			mapped;
		// through the IOMMU

	uint32			carveout;
		// the piece of the controller's FIFO memory the channel has
	bool			has_carveout;

	// while running; the device's stream_lock guards these
	bool			running;
	uint32			next_buffer;
		// the buffer the next descriptor is for
	uint32			queued;
		// descriptors written and not yet reported done
	uint32			done_buffer;
		// the last buffer the controller finished
	bool			first_done;
	int64			frames;
		// that went through
	bigtime_t		real_time;
		// when the last buffer was finished
	int32			ring_errors;
};


struct audio_device {
	device_node*			node;
	i2c_device_interface*	i2c;
	i2c_device				i2c_cookie;
	apple_audio_route		route;
	char					name[32];
		// of the codec's node

	// registers
	area_id					mca_area;
	area_id					switch_area;
	area_id					admac_area;
	area_id					nco_area;
	volatile uint32*		mca;
		// the cluster's block
	volatile uint32*		mca_switch;
	volatile uint32*		admac;
	volatile uint32*		nco;
		// the channel's block

	// DMA
	AppleDart*				dart;
	bool					dart_bypass;
	int32					admac_vector;
	bool					admac_handler;
	spinlock				stream_lock;
	audio_stream			playback;
	audio_stream			record;
	sem_id					buffer_sem;

	// everything that sleeps: the codec, starting and stopping, the mixer
	mutex					lock;
	int32					open_count;
	uint32					format;
		// B_FMT_16BIT or B_FMT_24BIT
	uint32					buffer_frames;
	bool					capture_enabled;
		// by the settings, and the DMA controller has the channel
	bool					clocks_running;
	bool					running;
	bool					capturing;
		// the record stream runs with the playback stream

	// the codec
	uint8					codec_page;
	bool					codec_page_valid;
	uint8					codec_revision;
	bool					codec_clocked;
		// from the bit clock (else from its own oscillator)
	bool					codec_recording;
	bool					jack_present;
	bool					jack_known;
	uint8					headset_type;
		// 1 (CTIA) or 2 (OMTP), from the settings
	int32					volume[AUDIO_CHANNELS];
		// dB, 0 to -62
	bool					mute;
	int32					microphone_gain;
		// dB, -12 to 32 (the upper 20 are the codec's digital boost)

	// the jack: the codec's interrupt (a pin of the SoC) or a look now and
	// then, by a thread that talks to the codec
	apple_gpio_interrupt	jack_interrupt;
	bool					jack_interrupt_installed;
	spinlock				jack_lock;
	sem_id					jack_sem;
	thread_id				jack_thread;
	bigtime_t				jack_poll_interval;
	int32					jack_interrupts;
	bool					quitting;
};


// the I2S controller and its clock (mca.cpp)
status_t mca_init(audio_device* device);
void mca_uninit(audio_device* device);
status_t mca_start_clocks(audio_device* device);
void mca_stop_clocks(audio_device* device);
void mca_prepare_stream(audio_device* device, bool capture);
void mca_start_stream(audio_device* device, bool capture);
void mca_stop_stream(audio_device* device, bool capture);

// the DMA controller (admac.cpp)
status_t admac_init(audio_device* device);
void admac_uninit(audio_device* device);
status_t admac_allocate(audio_device* device, audio_stream& stream,
	size_t bufferBytes);
void admac_free(audio_device* device, audio_stream& stream);
status_t admac_start(audio_device* device, audio_stream& stream);
void admac_stop(audio_device* device, audio_stream& stream);

// the codec (cs42l83.cpp)
status_t codec_init(audio_device* device);
void codec_uninit(audio_device* device);
status_t codec_start(audio_device* device);
void codec_stop(audio_device* device);
status_t codec_apply_volume(audio_device* device);
status_t codec_apply_microphone_gain(audio_device* device);
//!	Reads the jack's state; true if it changed.
bool codec_update_jack(audio_device* device);
//!	Reads (and thereby clears) what the codec raises its interrupt for.
void codec_acknowledge_interrupts(audio_device* device);
//!	The headphones' mute, after the jack changed.
status_t codec_jack_changed(audio_device* device);

// the stream as a whole (apple_audio.cpp)
status_t apple_audio_start(audio_device* device);
void apple_audio_stop(audio_device* device);
void apple_audio_free_buffers(audio_device* device);
size_t apple_audio_frame_bytes(audio_device* device);

// the multi audio interface (multi_audio.cpp)
status_t apple_audio_control(audio_device* device, uint32 op, void* buffer,
	size_t length);


#endif	// APPLE_AUDIO_H
