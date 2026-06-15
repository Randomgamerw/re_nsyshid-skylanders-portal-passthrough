// The experimental GamePad-audio code (AX voice / threads) is excluded entirely
// from the Figure Spoof build so that variant stays minimal and stable.
#ifndef SPOOF_BUILD

#include "AudioPlayer.h"
#include "PhysicalPortal.h"
#include "utils/logger.h"

#include <atomic>
#include <cstring>
#include <format>

#include <coreinit/cache.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>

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

// Diagnostics surfaced in the gameplay status toast so we can see how far the
// (off-thread) voice setup got. acq: 0=untried 1=ok -1=failed. stage: how many
// AX setup steps completed before it stalled (see SetupVoice).
std::atomic<int32_t> g_lastAcqResult{0};
std::atomic<int32_t> g_setupStage{0};
std::atomic<int32_t> g_axInit{-1}; // -1=unchecked 0=AX not initialized 1=initialized

// Decisive diagnostics for the final-mix approach:
//  - g_fmixFires: how many times AX has invoked our DRC final-mix callback. >0
//    means our plugin's AX is connected to the game's live audio output (so we
//    can inject samples there without needing to acquire a voice).
//  - g_audioPkts: how many 64-byte interrupt writes we've seen. Per Dolphin's
//    portal emulation, audio is the only interrupt request longer than 32 bytes,
//    so >0 means the game really is streaming portal audio over USB.
std::atomic<uint32_t> g_fmixFires{0};
std::atomic<uint32_t> g_audioPkts{0};
std::atomic<bool> g_fmixRegistered{false};

// The AX voice must be configured from a normal cafe thread, not from
// re_nsyshid's HID write thread (where AXVoiceBegin can block/fault). We spin up
// one dedicated worker thread the first time portal audio arrives.
std::atomic<bool> g_setupStarted{false};
OSThread g_setupThread;
uint8_t g_setupStack[16 * 1024] __attribute__((aligned(16)));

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

// Acquire and start the AX voice. Runs once on the dedicated worker thread (a
// normal cafe-thread context), which is why AXVoiceBegin/End and friends are
// safe here but were not on the HID write thread. g_setupStage is bumped after
// each step so a stall shows up in the status toast.
bool SetupVoice() {
    g_setupStage.store(1, std::memory_order_relaxed);

    // Record whether AX reports itself initialized, but try to acquire anyway:
    // on this game AXIsInit() reads false even during gameplay, so it may be an
    // unreliable signal across the game's sound-library split.
    g_axInit.store(AXIsInit() ? 1 : 0, std::memory_order_relaxed);

    // Highest priority so AX gives us a voice even if it has to drop a free/
    // low-priority one (some games hold most voices). Fall back to a low priority
    // in case high-priority stealing is refused.
    AXVoice *v = AXAcquireVoice(31, nullptr, nullptr);
    if (v == nullptr) {
        v = AXAcquireVoice(1, nullptr, nullptr);
    }
    if (v == nullptr) {
        g_lastAcqResult.store(-1, std::memory_order_relaxed);
        return false;
    }
    g_lastAcqResult.store(1, std::memory_order_relaxed);
    g_setupStage.store(2, std::memory_order_relaxed);

    memset(g_ring, 0, sizeof(g_ring));
    DCFlushRange(g_ring, sizeof(g_ring));
    g_fillPos = 0;
    g_fifoHead.store(0);
    g_fifoTail.store(0);

    AXVoiceBegin(v);
    g_setupStage.store(3, std::memory_order_relaxed);

    AXSetVoiceType(v, 0);

    AXVoiceVeData ve = {};
    ve.volume        = 0x8000; // unity
    ve.delta         = 0;
    AXSetVoiceVe(v, &ve);

    // AXSetVoiceDeviceMix reads an array of mix data, one entry per device
    // channel (0/1 = left/right). Provide a zeroed array and set both channels
    // to full volume.
    AXVoiceDeviceMixData mix[6] = {};
    mix[0].bus[0].volume        = 0x8000;
    mix[1].bus[0].volume        = 0x8000;
    // GamePad (DRC) is the target. Also route to the TV for this diagnostic
    // build so we can confirm the audio pipeline works at all.
    AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_DRC, 0, mix);
    AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_TV, 0, mix);
    g_setupStage.store(4, std::memory_order_relaxed);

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
    g_setupStage.store(5, std::memory_order_relaxed);

    AXVoiceEnd(v);
    g_setupStage.store(6, std::memory_order_relaxed);

    g_voice = v;
    g_ready = true;
    AXRegisterAppFrameCallback(FrameCallback);
    g_setupStage.store(7, std::memory_order_relaxed);

    DEBUG_FUNCTION_LINE_INFO("Portal audio: AX voice acquired, playing on GamePad");
    PhysicalPortal::DebugToast("Portal audio: GamePad voice active");
    return true;
}

// AX invokes this during the GamePad (DRC) device final mix, on the AX thread.
// For now it only proves reachability by counting invocations; sample injection
// into the mix buffer comes next once we know the callback actually fires.
void DeviceFinalMixCb(void * /*mixData*/) {
    g_fmixFires.fetch_add(1, std::memory_order_relaxed);
}

int SetupThreadEntry(int /*argc*/, const char ** /*argv*/) {
    // Register a GamePad final-mix callback once. If AX ever calls it, our plugin
    // can reach the game's live audio output (no voice acquisition required).
    if (!g_fmixRegistered.exchange(true)) {
        AXRegisterDeviceFinalMixCallback(AX_DEVICE_TYPE_DRC, DeviceFinalMixCb);
    }

    // Retry for a while: AX may not be up the instant the first portal write
    // arrives, and a voice the game is hoarding may free up shortly after.
    for (int i = 0; i < 120 && g_enabled.load() && !g_ready.load(); i++) {
        if (SetupVoice()) {
            break;
        }
        OSSleepTicks(OSMillisecondsToTicks(500));
    }
    return 0;
}

// Kick off the one-time voice setup on its own thread. Safe to call repeatedly
// from the HID thread; only the first call spawns the worker.
void RequestSetup() {
    bool expected = false;
    if (!g_setupStarted.compare_exchange_strong(expected, true)) {
        return;
    }
    if (!OSCreateThread(&g_setupThread, SetupThreadEntry, 0, nullptr,
                        g_setupStack + sizeof(g_setupStack), sizeof(g_setupStack),
                        16, OS_THREAD_ATTRIB_AFFINITY_ANY)) {
        g_setupStarted.store(false); // let a later FeedPCM retry
        return;
    }
    OSSetThreadName(&g_setupThread, "PortalAudioSetup");
    OSResumeThread(&g_setupThread);
}

} // namespace

void SetEnabled(bool enabled) {
    g_enabled = enabled;
}

void FeedPCM(const uint8_t *leSamples, uint32_t lenBytes) {
    if (!g_enabled.load() || leSamples == nullptr || lenBytes < 2) {
        return;
    }
    RequestSetup();

    // Only 64-byte interrupt writes carry audio; 32-byte writes are status/command
    // packets (per Dolphin's portal emulation, audio is the only interrupt request
    // longer than 32 bytes). Count the real audio packets for diagnostics.
    const bool isAudio = (lenBytes == 64);
    if (isAudio) {
        g_audioPkts.fetch_add(1, std::memory_order_relaxed);
    }

    // Throttled status, shown whether or not the voice is up yet.
    const uint32_t now = NowMs();
    const bool statusDue = (now - g_lastStatusMs.load(std::memory_order_relaxed)) > 2000;
    if (statusDue) {
        g_lastStatusMs.store(now, std::memory_order_relaxed);
    }

    if (!g_ready.load()) {
        if (statusDue) {
            PhysicalPortal::DebugToast(std::format("Audio: fmix={} apkts={} axinit={} acq={}",
                                                   g_fmixFires.load(), g_audioPkts.load(),
                                                   g_axInit.load(), g_lastAcqResult.load()));
        }
        return;
    }

    if (!isAudio) {
        return; // don't feed status/command packets into the audio FIFO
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

} // namespace AudioPlayer

#endif // SPOOF_BUILD
