#include "AudioPlayer.h"
#include "PhysicalPortal.h"
#include "utils/logger.h"

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

#include <coreinit/cache.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>

#ifdef AUDIO_AXINIT_HOOK
#include <wups.h>
#endif

namespace AudioPlayer {

namespace {

// The portal streams ~8 kHz 16-bit mono PCM. AX runs at 48 kHz; the voice
// resamples via its source ratio.
constexpr int32_t SOURCE_RATE = 8000;

// AX looping play buffer. Small => low latency; ~0.25 s here. Power of two for
// cheap wrap masking.
constexpr uint32_t RING_SAMPLES = 2048;
constexpr uint32_t RING_MASK    = RING_SAMPLES - 1;

// Incoming PCM FIFO (decoupling the game's HID thread from the AX thread).
constexpr uint32_t FIFO_SAMPLES = 8192;
constexpr uint32_t FIFO_MASK    = FIFO_SAMPLES - 1;

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_ready{false};
std::mutex g_initMutex;
uint32_t g_lastTryMs = 0;

AXVoice *g_voice = nullptr;

// AX reads this via DSP DMA, so it must be cache-flushed after writes. Touched
// only by the AX frame callback once playback is running.
int16_t g_ring[RING_SAMPLES] __attribute__((aligned(64))) = {};
uint32_t g_fillPos = 0;

// Lock-free single-producer/single-consumer FIFO: producer = FeedPCM (HID
// thread), consumer = FrameCallback (AX thread).
int16_t g_fifo[FIFO_SAMPLES] = {};
std::atomic<uint32_t> g_fifoHead{0};
std::atomic<uint32_t> g_fifoTail{0};

// Diagnostics: last play offset seen by the frame callback (so we can tell if
// the voice is actually rendering) and a throttle for the status toast.
std::atomic<uint32_t> g_playOffset{0};
std::atomic<uint32_t> g_lastStatusMs{0};

// Diagnostics: how many times the AX-init hook actually fired (surfaced in the
// gameplay status toast, since toasts during game boot are dropped before the
// notification overlay is ready). axhook=0 at gameplay => the hook never caught
// the game's AX init.
std::atomic<uint32_t> g_hookFires{0};
std::atomic<int32_t> g_lastAcqResult{0}; // 0=untried, 1=ok, -1=failed

inline int16_t bswap16(int16_t v) {
    uint16_t u = (uint16_t) v;
    return (int16_t) ((u >> 8) | (u << 8));
}

uint32_t NowMs() {
    return (uint32_t) OSTicksToMilliseconds(OSGetSystemTime());
}

// Runs on the AX thread every audio frame. Keeps the looping ring fed just
// behind the play head with FIFO data (or silence on underrun).
void FrameCallback() {
    if (!g_ready.load() || g_voice == nullptr) {
        return;
    }

    AXVoiceOffsets offsets;
    AXGetVoiceOffsets(g_voice, &offsets);
    const uint32_t play = offsets.currentOffset & RING_MASK;
    g_playOffset.store(play, std::memory_order_relaxed);

    uint32_t tail       = g_fifoTail.load(std::memory_order_relaxed);
    const uint32_t head = g_fifoHead.load(std::memory_order_acquire);

    while (g_fillPos != play) {
        int16_t sample = 0; // silence on underrun
        if (tail != head) {
            sample = g_fifo[tail];
            tail   = (tail + 1) & FIFO_MASK;
        }
        g_ring[g_fillPos] = sample;
        g_fillPos         = (g_fillPos + 1) & RING_MASK;
    }

    g_fifoTail.store(tail, std::memory_order_release);
    DCFlushRange(g_ring, sizeof(g_ring));
}

// Try to acquire and start the AX voice. The game owns AX, so by the time portal
// audio is flowing AX is up; if acquisition fails we just retry later.
//
// FeedPCM (and thus this) is called concurrently from many of re_nsyshid's
// per-write threads, so a try_lock makes sure exactly one thread ever runs the
// AX setup at a time — acquiring multiple voices / double-registering the frame
// callback would corrupt AX state.
void TryInit() {
    if (g_ready.load()) {
        return;
    }
    std::unique_lock<std::mutex> lk(g_initMutex, std::try_to_lock);
    if (!lk.owns_lock() || g_ready.load()) {
        return;
    }
    const uint32_t now = NowMs();
    if (now - g_lastTryMs < 1000) {
        return; // don't hammer AXAcquireVoice
    }
    g_lastTryMs = now;

    // Highest priority so AX gives us a voice even if it has to drop a free/
    // low-priority one (some games hold most voices).
    AXVoice *v = AXAcquireVoice(31, nullptr, nullptr);
    if (v == nullptr) {
        g_lastAcqResult.store(-1, std::memory_order_relaxed);
        PhysicalPortal::DebugToast("Audio: AXAcquireVoice failed (no voice available)");
        return;
    }
    g_lastAcqResult.store(1, std::memory_order_relaxed);

    memset(g_ring, 0, sizeof(g_ring));
    DCFlushRange(g_ring, sizeof(g_ring));
    g_fillPos = 0;
    g_fifoHead.store(0);
    g_fifoTail.store(0);

    AXVoiceBegin(v);

    AXSetVoiceType(v, 0);

    AXVoiceVeData ve = {};
    ve.volume        = 0x8000; // unity
    ve.delta         = 0;
    AXSetVoiceVe(v, &ve);

    // AXSetVoiceDeviceMix reads an array of mix data, one entry per device
    // channel (0/1 = left/right). Passing a single struct (as before) left the
    // right channel reading out of bounds. Provide a safe-sized, zeroed array and
    // set both channels to full volume.
    AXVoiceDeviceMixData mix[6] = {};
    mix[0].bus[0].volume        = 0x8000;
    mix[1].bus[0].volume        = 0x8000;
    // GamePad (DRC) is the target. Also route to the TV for this diagnostic build
    // so we can confirm the audio pipeline works at all; will be DRC-only once
    // confirmed.
    AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_DRC, 0, mix);
    AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_TV, 0, mix);

    AXVoiceOffsets offsets = {};
    offsets.dataType       = AX_VOICE_FORMAT_LPCM16;
    offsets.loopingEnabled = AX_VOICE_LOOP_ENABLED;
    offsets.loopOffset     = 0;
    offsets.endOffset      = RING_SAMPLES - 1;
    offsets.currentOffset  = 0;
    offsets.data           = g_ring;
    AXSetVoiceOffsets(v, &offsets);

    AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_LINEAR);
    AXSetVoiceSrcRatio(v, (float) SOURCE_RATE / 48000.0f);

    AXSetVoiceState(v, AX_VOICE_STATE_PLAYING);

    AXVoiceEnd(v);

    g_voice = v;
    g_ready = true;
    AXRegisterAppFrameCallback(FrameCallback);
    DEBUG_FUNCTION_LINE_INFO("Portal audio: AX voice acquired, playing on GamePad");
    PhysicalPortal::DebugToast("Portal audio: GamePad voice active");
}

} // namespace

void SetEnabled(bool enabled) {
    g_enabled = enabled;
}

void FeedPCM(const uint8_t *leSamples, uint32_t lenBytes) {
    if (!g_enabled.load() || leSamples == nullptr || lenBytes < 2) {
        return;
    }
    TryInit();

    // Throttled status, shown whether or not the voice was acquired, so we can
    // tell "toggle on but no AX voice" from "playing".
    const uint32_t now = NowMs();
    const bool statusDue = (now - g_lastStatusMs.load(std::memory_order_relaxed)) > 2000;
    if (statusDue) {
        g_lastStatusMs.store(now, std::memory_order_relaxed);
    }

    if (!g_ready.load()) {
        if (statusDue) {
            PhysicalPortal::DebugToast(std::format("Audio: no AX voice (axhook={} acq={})",
                                                   g_hookFires.load(), g_lastAcqResult.load()));
        }
        return;
    }

    const uint32_t n    = lenBytes / 2;
    uint32_t head       = g_fifoHead.load(std::memory_order_relaxed);
    const uint32_t tail = g_fifoTail.load(std::memory_order_acquire);

    for (uint32_t i = 0; i < n; i++) {
        const uint32_t next = (head + 1) & FIFO_MASK;
        if (next == tail) {
            break; // FIFO full, drop the rest
        }
        const int16_t le = (int16_t) (leSamples[i * 2] | (leSamples[i * 2 + 1] << 8));
        g_fifo[head]     = bswap16(le); // AX wants big-endian samples
        head             = next;
    }
    g_fifoHead.store(head, std::memory_order_release);

    // If "play" advances between toasts the voice is rendering (so any remaining
    // silence is routing/volume); if it stays put, the voice isn't playing.
    if (statusDue) {
        const uint32_t depth = (g_fifoHead.load() - g_fifoTail.load()) & FIFO_MASK;
        PhysicalPortal::DebugToast(std::format("Audio: play={} fifo={}", g_playOffset.load(), depth));
    }
}

void Shutdown() {
    if (!g_ready.exchange(false)) {
        return;
    }
    AXDeregisterAppFrameCallback(FrameCallback);
    if (g_voice != nullptr) {
        AXSetVoiceState(g_voice, AX_VOICE_STATE_STOPPED);
        AXFreeVoice(g_voice);
        g_voice = nullptr;
    }
}

void OnAXInit() {
    // Count every time the hook fires, before any gating, so the gameplay status
    // toast can report whether the hook caught the game's AX init at all.
    g_hookFires.fetch_add(1, std::memory_order_relaxed);

    // Only inside a real game, and only if the user enabled audio. AX has just
    // been initialized by the game, so voices are still free — grab one now,
    // before the game claims them all (which is why lazy acquisition failed).
    if ((uint32_t) (OSGetTitleID() >> 32) != 0x00050000) {
        return;
    }
    if (!g_enabled.load()) {
        return;
    }
    PhysicalPortal::DebugToast("Audio: AX init hooked, grabbing voice early");
    TryInit();
}

} // namespace AudioPlayer

#ifdef AUDIO_AXINIT_HOOK
// Audio-test build only: hook the game's AX initialization so we can acquire an
// AX voice the instant AX comes up (before the game grabs every voice).
DECL_FUNCTION(void, AXInit) {
    real_AXInit();
    AudioPlayer::OnAXInit();
}

DECL_FUNCTION(void, AXInitWithParams, AXInitParams *params) {
    real_AXInitWithParams(params);
    AudioPlayer::OnAXInit();
}

WUPS_MUST_REPLACE_FOR_PROCESS(AXInit, WUPS_LOADER_LIBRARY_SNDCORE2, AXInit,
                              WUPS_FP_TARGET_PROCESS_GAME);
WUPS_MUST_REPLACE_FOR_PROCESS(AXInitWithParams, WUPS_LOADER_LIBRARY_SNDCORE2, AXInitWithParams,
                              WUPS_FP_TARGET_PROCESS_GAME);
#endif
