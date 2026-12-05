// audio_out.h - the I2S output to the MAX98357A amplifier (pins.h): one standard Philips TX
// channel, 16-bit mono sent to both slots, 22,050 Hz, and the amplifier's shutdown pin.
// Used by the sound task only (sound.cpp); nothing here is thread-safe.
//
// No pops: start() runs the clocks with silence before waking the amplifier, and stop() sends
// silence until the queue has played out before shutting it down and stopping the clocks.
// DMA buffers (internal RAM, the driver's): 6 x 128 frames x 2 bytes = 1.5 KB, ~35 ms.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace audioout {

constexpr uint32_t DMA_BUFS = 6, DMA_FRAMES = 128;

// Creates the channel (stopped) and takes the amplifier's pins from pins::idle(). False if the
// I2S driver refused: the drive runs on without sound.
bool begin();
bool ok();
bool running();  // the amplifier is on and the clocks are running

bool start();
// Queues `frames` samples; blocks until there is room (at most ~one DMA buffer's time).
void write(const int16_t *pcm, size_t frames);
void stop();

// Times the amplifier ran out of samples while it was being fed (each costs a few ms of silence).
uint32_t underruns();

}  // namespace audioout
