#pragma once

#include <cstdint>

//
// Portal audio -> GamePad playback.
//
// The Skylanders portal has a speaker; the game streams it raw 16-bit signed
// little-endian PCM (~8 kHz mono) over the interrupt-OUT endpoint, which the
// emulated portal otherwise discards. This module takes that PCM and plays it on
// the Wii U GamePad (DRC) speakers via an AX streaming voice.
//
// Entirely opt-in and fail-safe: when disabled it touches no audio APIs at all,
// and if a voice can't be acquired it simply stays silent.
//
namespace AudioPlayer {

// Enable/disable playback (driven by the config toggle).
void SetEnabled(bool enabled);

// Feed raw portal PCM (16-bit signed little-endian samples). Safe to call from
// the game's HID thread; returns immediately when disabled.
void FeedPCM(const uint8_t *leSamples, uint32_t lenBytes);

// Free the AX voice / callback. Call on application exit.
void Shutdown();

// Called right after the game initializes AX (from the AX-init hook in the
// audio-test build), when voices are still free, to grab one early.
void OnAXInit();

} // namespace AudioPlayer
