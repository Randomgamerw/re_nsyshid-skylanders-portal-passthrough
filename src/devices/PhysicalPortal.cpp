#include "PhysicalPortal.h"

#include "Skylander.h"
#include "re_nsyshid.h"
#include "utils/logger.h"
#include "FigureSpoof.h"
#include "utils/FSUtils.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <queue>
#include <string>
#include <string_view>
#include <thread>

#include <notifications/notifications.h>
#include <coreinit/title.h>
#include <wups.h>

//
// How this works
// --------------
// re_nsyshid already emulates a Skylanders portal to the game via `g_skyportal`.
// This module drives the *real* USB portal (VID 0x1430 / PID 0x0150) through the
// original, un-hooked nsyshid functions (the Real_HID* wrappers) and mirrors its
// state into the emulated portal:
//
//   * physical figure placed  -> read all 64 NFC blocks -> LoadFromPhysical()
//   * physical figure removed -> RemoveFromPhysical()
//   * game writes save data    -> WriteBlock() queues it here -> written to the
//                                 real figure
//
// The real portal speaks the exact same byte protocol that the emulated portal
// already implements ('A'ctivate, 'S'tatus, 'Q'uery block, 'W'rite block), so we
// reuse that knowledge here.
//

namespace PhysicalPortal {

namespace {

struct WriteReq {
    uint8_t slot;
    uint8_t block;
    uint8_t data[SKY_BLOCK_SIZE];
    uint8_t uid[4]; // UID of the figure this block belongs to (for a safe in-memory check)
};

std::atomic<bool> s_running{false};
std::atomic<bool> s_haveHandle{false};
std::atomic<bool> s_writebackEnabled{false};
std::atomic<bool> s_paused{false};
std::atomic<uint32_t> s_handle{0};

std::thread s_worker;
HIDClient s_client{};

std::queue<WriteReq> s_writeQueue;
std::mutex s_writeMutex;

// UID (first 4 bytes of block 0) of the figure last loaded on each physical
// slot. Only touched by the worker thread. Used to verify, before any write,
// that the figure on the slot is still the one we think it is.
std::array<std::array<uint8_t, 4>, MAX_SKYLANDERS> s_slotUid{};

// On-screen notification ("debug view") state.
std::atomic<bool> s_notifyEnabled{false};
bool s_notifyInit = false;
// 32-bit on purpose: PowerPC has no native 64-bit atomics, and wrap-safe
// unsigned subtraction makes a 32-bit millisecond counter fine for debouncing.
std::atomic<uint32_t> s_lastGameWriteNotifyMs{0};

// Diagnostics ("deep" debug view): record every device the real USB stack hands
// us, plus throttles for the raw-packet and device-list toasts.
std::atomic<int> s_seenCount{0};
uint16_t s_seenVid[16] = {};
uint16_t s_seenPid[16] = {};
std::atomic<uint32_t> s_lastDumpMs{0};

constexpr uint32_t PACKET_SIZE = 0x20; // 32 byte interrupt packets

uint32_t NowMs() {
    return (uint32_t) std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
            .count();
}

// Only push to the overlay when it's actually ready. Calling in before that
// (e.g. early in app start) is unsafe, so we gate every notification on it.
bool OverlayReady() {
    bool ready = false;
    return NotificationModule_IsOverlayReady(&ready) == NOTIFICATION_MODULE_RESULT_SUCCESS && ready;
}

void Notify(const std::string &msg) {
    if (s_notifyInit && s_notifyEnabled.load() && OverlayReady()) {
        NotificationModule_AddInfoNotification(msg.c_str());
    }
}

void NotifyError(const std::string &msg) {
    if (s_notifyInit && s_notifyEnabled.load() && OverlayReady()) {
        NotificationModule_AddErrorNotification(msg.c_str());
    }
}

// Verbose passthrough/diagnostic chatter (engine status, portal connect/
// disconnect, raw packet dumps). Off by default so the on-screen readout stays
// clean -- only figure place/remove, figure writes, and audio toasts show. Flip
// to true to bring the diagnostics back.
static bool s_verboseToasts = false;
void NotifyVerbose(const std::string &msg) {
    if (s_verboseToasts) {
        Notify(msg);
    }
}

// Diagnostics: report which USB devices the real stack has handed us. Answers
// "is the portal even enumerated, and under what VID:PID?" at a glance.
void EmitSeenDevices() {
    int n = s_seenCount.load();
    if (n > 16) {
        n = 16;
    }
    if (n == 0) {
        NotifyError("Diag: real USB stack reported NO devices");
        return;
    }
    std::string s = "Diag: USB seen:";
    for (int i = 0; i < n; i++) {
        s += std::format(" {:04X}:{:04X}", s_seenVid[i], s_seenPid[i]);
    }
    Notify(s);
}

// A block is safe to write only if it's a MIFARE data block: never block 0
// (manufacturer/UID) and never a sector trailer (every 4th block holds keys and
// access bits). Skylanders save data lives only in data blocks.
inline bool IsWritableBlock(uint8_t block) {
    return block != 0 && (block % 4) != 3;
}

// Called by the real nsyshid for every physical HID device. We only claim the
// Skylanders portal; everything else is left for other consumers.
int32_t AttachCallback(HIDClient * /*client*/, HIDDevice *device, HIDAttachEvent attach) {
    // Diagnostics: remember every device the real stack reports so the debug view
    // can show whether the portal is even being enumerated, and under what ID.
    if (device != nullptr && attach == HID_DEVICE_ATTACH) {
        const int idx = s_seenCount.fetch_add(1);
        if (idx < 16) {
            s_seenVid[idx] = device->vid;
            s_seenPid[idx] = device->pid;
        }
    }
    const bool isPortal = device != nullptr &&
                          ((device->vid == PORTAL_VID && device->pid == PORTAL_PID) ||
                           (device->vid == PORTAL_VID_WIIU && device->pid == PORTAL_PID_WIIU));
    if (isPortal) {
        if (attach == HID_DEVICE_ATTACH) {
            s_handle     = device->handle;
            s_haveHandle = true;
            DEBUG_FUNCTION_LINE_INFO("Physical Skylanders portal attached (handle %d, %04X:%04X)", device->handle, device->vid, device->pid);
            NotifyVerbose(std::format("Skylanders portal connected ({:04X}:{:04X})", device->vid, device->pid));
        } else {
            s_haveHandle = false;
            DEBUG_FUNCTION_LINE_INFO("Physical Skylanders portal detached");
            NotifyVerbose("Skylanders portal disconnected");
        }
        return 1;
    }
    return 0;
}

void SendCommand(uint32_t handle, uint8_t *cmd) {
    // The Wii U game drives the portal with HID SET_REPORT (output report), so
    // we use the same path here for the real device.
    Real_HIDSetReport(handle, 0x02, 0x00, cmd, PACKET_SIZE, nullptr, nullptr);
}

int32_t ReadPacket(uint32_t handle, uint8_t *buf) {
    return Real_HIDRead(handle, buf, PACKET_SIZE, nullptr, nullptr);
}

void Activate(uint32_t handle) {
    uint8_t cmd[PACKET_SIZE] = {};
    cmd[0]                   = 'A';
    cmd[1]                   = 0x01;
    SendCommand(handle, cmd);
    // Drain the activation reply / first status packets.
    for (int i = 0; i < 4; i++) {
        uint8_t buf[PACKET_SIZE] = {};
        if (ReadPacket(handle, buf) <= 0) {
            break;
        }
        if (buf[0] == 'A') {
            break;
        }
    }
}

// Read all 64 blocks of a figure on the given slot into out1024 (1024 bytes).
// Returns -1 on success, or the block number that couldn't be read on failure.
int ReadFigure(uint32_t handle, uint8_t slot, uint8_t *out1024) {
    for (uint8_t block = 0; block < SKY_BLOCK_COUNT; block++) {
        bool ok = false;
        // Generous budget: a freshly-placed figure can take a moment to become
        // readable, and the query responses are interleaved with the portal's
        // status stream (and any audio traffic), so we retry patiently.
        for (int attempt = 0; attempt < 8 && !ok && s_running.load() && s_haveHandle.load(); attempt++) {
            uint8_t cmd[PACKET_SIZE] = {};
            cmd[0]                   = 'Q';
            cmd[1]                   = slot;
            cmd[2]                   = block;
            SendCommand(handle, cmd);

            bool notPresent = false;
            for (int r = 0; r < 48; r++) {
                uint8_t buf[PACKET_SIZE] = {};
                if (ReadPacket(handle, buf) <= 0) {
                    break;
                }
                if (buf[0] == 'Q' && buf[2] == block && (buf[1] & 0x0F) == slot) {
                    if (buf[1] & 0x10) {
                        memcpy(out1024 + (block * SKY_BLOCK_SIZE), buf + 3, SKY_BLOCK_SIZE);
                        ok = true;
                    } else {
                        notPresent = true; // figure not ready yet; retry after a beat
                    }
                    break;
                }
                // status or unrelated query packet, keep reading
            }
            if (notPresent) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
        }
        if (!ok) {
            DEBUG_FUNCTION_LINE_WARN("Failed to read block %d of physical figure on slot %d", block, slot);
            return block;
        }
    }
    return -1;
}

// Confirm the figure currently on `slot` still has the UID we recorded when we
// loaded it. Guards against writing to a figure that was swapped out from under
// Flush queued save-data writes to the physical figures, one block per game
// update, as soon as the worker loops. Each write only goes out if it's a data
// block and the figure currently on the slot is still the one the game wrote to
// (a fast in-memory UID compare — no flaky extra USB read).
void DrainWrites(uint32_t handle) {
    int sentBlocks = 0;
    int lastSlot   = -1;

    for (;;) {
        WriteReq w;
        {
            std::lock_guard<std::mutex> lk(s_writeMutex);
            if (s_writeQueue.empty()) {
                if (sentBlocks > 0) {
                    Notify(std::format("Wrote {} block(s) to physical figure (slot {})", sentBlocks, lastSlot));
                }
                return;
            }
            w = s_writeQueue.front();
            s_writeQueue.pop();
        }

        // Safety net (QueueWrite already filters these): never touch the UID
        // block or a sector trailer.
        if (!IsWritableBlock(w.block)) {
            DEBUG_FUNCTION_LINE_WARN("Refusing physical write to protected block %d on slot %d", w.block, w.slot);
            continue;
        }

        // The figure on the slot must still be the one the game wrote to. This is
        // a memory compare against the UID we recorded when the figure was loaded
        // (cleared to zero on removal), so a removed/swapped figure is dropped
        // without risking another toy — and present figures are never skipped.
        if (memcmp(w.uid, s_slotUid[w.slot].data(), 4) != 0) {
            DEBUG_FUNCTION_LINE_WARN("Skipping physical write to slot %d: figure changed/removed", w.slot);
            continue;
        }

        uint8_t cmd[PACKET_SIZE] = {};
        cmd[0]                   = 'W';
        cmd[1]                   = w.slot;
        cmd[2]                   = w.block;
        memcpy(cmd + 3, w.data, SKY_BLOCK_SIZE);
        SendCommand(handle, cmd);
        sentBlocks++;
        lastSlot = w.slot;

        // Wait for the matching write acknowledgement.
        for (int r = 0; r < 24; r++) {
            uint8_t buf[PACKET_SIZE] = {};
            if (ReadPacket(handle, buf) <= 0) {
                break;
            }
            if (buf[0] == 'W' && buf[2] == w.block && (buf[1] & 0x0F) == w.slot) {
                break;
            }
        }
    }
}

void HandleStatus(uint32_t handle, const uint8_t *buf, std::array<bool, MAX_SKYLANDERS> &present) {
    const uint32_t status = (uint32_t) buf[1] |
                            ((uint32_t) buf[2] << 8) |
                            ((uint32_t) buf[3] << 16) |
                            ((uint32_t) buf[4] << 24);

    for (uint8_t slot = 0; slot < MAX_SKYLANDERS; slot++) {
        const uint8_t code      = (status >> (slot * 2)) & 0x3;
        const bool isPresent    = (code & 0x1) != 0; // ready (01) or added (11)

        if (isPresent && !present[slot]) {
            Notify(std::format("Figure placed on portal (slot {})", slot));
            std::array<uint8_t, SKY_FIGURE_SIZE> data{};
            const int failedBlock = ReadFigure(handle, slot, data.data());
            if (failedBlock < 0) {
                bool spoofed = false;
                // Identify the scanned character (skyId + skyVar from block 0) and,
                // if a replacement is mapped, load that .sky instead. Crucially the
                // replacement is loaded as a file-figure (physicalSlot stays -1), so
                // the game's save-writes are never forwarded to the real toy.
                {
                    const uint16_t skyId  = (uint16_t) data[0x10] | ((uint16_t) data[0x11] << 8);
                    const uint16_t skyVar = (uint16_t) data[0x1C] | ((uint16_t) data[0x1D] << 8);
                    FigureSpoof::RecordScanned(skyId, skyVar);
                    const std::string rep = FigureSpoof::Lookup(skyId, skyVar);
                    if (!rep.empty()) {
                        std::array<uint8_t, SKY_FIGURE_SIZE> repData{};
                        const int rc = FSUtils::ReadFromFile(rep.c_str(), repData.data(), repData.size());
                        if (rc == (int) repData.size()) {
                            // Load with the replacement's file path so the game's
                            // progress persists into the replacement .sky (never
                            // the physical toy, which stays untouched).
                            g_skyportal.LoadSkylander(repData.data(), rep, slot);
                            s_slotUid[slot].fill(0); // ensure no write-back targets the real toy
                            present[slot] = true;
                            // Decode the replacement's identity from its actual
                            // bytes so a bad/blank file is visible at a glance.
                            const uint16_t repId  = (uint16_t) repData[0x10] | ((uint16_t) repData[0x11] << 8);
                            const uint16_t repVar = (uint16_t) repData[0x1C] | ((uint16_t) repData[0x1D] << 8);
                            Notify(std::format("Replaced {} -> {} (slot {})",
                                               g_skyportal.FindSkylander(skyId, skyVar),
                                               g_skyportal.FindSkylander(repId, repVar), slot));
                            spoofed = true;
                        } else {
                            NotifyError(std::format("Spoof file unreadable (slot {}); loaded original", slot));
                        }
                    }
                }
                if (!spoofed) {
                    DEBUG_FUNCTION_LINE_INFO("Loading physical figure from slot %d into emulated portal", slot);
                    g_skyportal.LoadFromPhysical(slot, data.data());
                    // Remember this figure's UID so write-back can confirm the same
                    // toy is still on the slot before writing to it.
                    memcpy(s_slotUid[slot].data(), data.data(), 4);
                    present[slot] = true;
                    Notify(std::format("Figure loaded into game (slot {})", slot));
                }
            } else {
                NotifyError(std::format("Failed to read figure (slot {}) at block {}", slot, failedBlock));
            }
        } else if (!isPresent && present[slot]) {
            DEBUG_FUNCTION_LINE_INFO("Removing physical figure on slot %d from emulated portal", slot);
            g_skyportal.RemoveFromPhysical(slot);
            s_slotUid[slot].fill(0);
            present[slot] = false;
            Notify(std::format("Figure removed (slot {})", slot));
        }
    }
}

void WorkerThread() {
    DEBUG_FUNCTION_LINE_INFO("Physical portal passthrough worker started");

    // Bring up the real nsyshid stack and register to discover the portal. While
    // a Skylander portal is emulated, the game's own HIDSetup is short-circuited,
    // so we own the real stack here.
    Real_HIDSetup();
    s_client     = {};
    s_haveHandle = false;
    Real_HIDAddClient(&s_client, AttachCallback);
    NotifyVerbose("Passthrough: engine started, searching for portal");

    uint32_t lastBeatMs = NowMs();

    while (s_running.load()) {
        if (s_paused.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        if (!s_haveHandle.load()) {
            // Heartbeat so the on-screen debug view shows we're stuck waiting for
            // the physical portal to be discovered by the real USB stack, and
            // dumps the devices the stack actually reported (is the portal there?).
            if (NowMs() - lastBeatMs > 5000) {
                NotifyVerbose("Passthrough: searching for portal (none found yet)");
                if (s_verboseToasts) {
                    EmitSeenDevices();
                }
                lastBeatMs = NowMs();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        const uint32_t handle = s_handle.load();
        std::array<bool, MAX_SKYLANDERS> present{};
        present.fill(false);

        Activate(handle);
        NotifyVerbose("Passthrough: portal found, activating");
        bool announcedActive = false;
        lastBeatMs           = NowMs();

        while (s_running.load() && s_haveHandle.load()) {
            // While paused (app in background / HOME menu), do no USB I/O at all,
            // but keep the figures and the stack intact so we can resume cleanly.
            if (s_paused.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            DrainWrites(handle);

            uint8_t buf[PACKET_SIZE] = {};
            const int32_t n          = ReadPacket(handle, buf);
            if (n <= 0) {
                // We have the portal but it isn't answering — points at a
                // command-transport / read I/O problem rather than discovery.
                if (!announcedActive && NowMs() - lastBeatMs > 5000) {
                    NotifyVerbose("Passthrough: portal found but no response (check transport)");
                    lastBeatMs = NowMs();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            if (!announcedActive) {
                NotifyVerbose("Passthrough: portal active, receiving data");
                announcedActive = true;
            }

            // Diagnostics: dump the raw bytes the portal sends (throttled), so we
            // can see the actual status/response format if decoding looks wrong.
            if (s_verboseToasts && NowMs() - s_lastDumpMs.load() > 1000) {
                std::string h = std::format("Diag pkt[{}]:", n);
                for (int i = 0; i < n && i < 16; i++) {
                    h += std::format(" {:02X}", buf[i]);
                }
                NotifyVerbose(h);
                s_lastDumpMs = NowMs();
            }

            if (buf[0] == 'S') {
                HandleStatus(handle, buf, present);
            }
        }

        // Portal went away (or we're stopping); clear anything we placed so the
        // emulated portal doesn't keep stale figures around.
        for (uint8_t slot = 0; slot < MAX_SKYLANDERS; slot++) {
            if (present[slot]) {
                g_skyportal.RemoveFromPhysical(slot);
                present[slot] = false;
            }
        }
        lastBeatMs = NowMs();
    }

    Real_HIDDelClient(&s_client);
    Real_HIDTeardown();

    // Drop any unflushed writes so a later run starts clean.
    {
        std::lock_guard<std::mutex> lk(s_writeMutex);
        std::queue<WriteReq>().swap(s_writeQueue);
    }

    DEBUG_FUNCTION_LINE_INFO("Physical portal passthrough worker stopped");
}

} // namespace

void Start() {
    if (s_running.load()) {
        return;
    }

    // CRITICAL: only ever run inside an actual game. WUPS runs this plugin in
    // the Wii U Menu and other system titles too, and doing USB HID I/O /
    // notifications there hangs them. Regular game/application titles have the
    // high title-id word 0x00050000; system titles (Wii U Menu, settings, …) do
    // not, so this skips them entirely.
    if ((uint32_t) (OSGetTitleID() >> 32) != 0x00050000) {
        return;
    }

    EmulationStatus status = DISABLED;
    DeviceToEmulate dev    = NONE;
    bool passthrough       = true;
    bool writeback         = false;
    WUPSStorageAPI::Get(std::string_view(EMULATION_STATUS_CONFIG_ID), status);
    WUPSStorageAPI::Get(std::string_view(EMULATED_DEVICE_CONFIG_ID), dev);
    WUPSStorageAPI::Get(std::string_view(PORTAL_PASSTHROUGH_CONFIG_ID), passthrough);
    WUPSStorageAPI::Get(std::string_view(PORTAL_WRITEBACK_CONFIG_ID), writeback);

    if (status != ENABLED || dev != SKYLANDER || !passthrough) {
        return;
    }

    s_writebackEnabled = writeback;
    s_paused           = false;
    s_running          = true;
    s_worker           = std::thread(WorkerThread);
}

void Stop() {
    if (!s_running.exchange(false)) {
        return;
    }
    s_paused = false; // make sure the worker isn't idling so it can exit & join
    if (s_worker.joinable()) {
        s_worker.join();
    }
}

void Pause() {
    s_paused = true;
}

void Resume() {
    s_paused = false;
}

void SetWritebackEnabled(bool enabled) {
    s_writebackEnabled = enabled;
}

void DebugToast(const std::string &msg) {
    Notify(msg);
}

bool IsRunning() {
    return s_running.load();
}

void InitNotifications() {
    if (s_notifyInit) {
        return;
    }
    s_notifyInit = (NotificationModule_InitLibrary() == NOTIFICATION_MODULE_RESULT_SUCCESS);
    if (!s_notifyInit) {
        DEBUG_FUNCTION_LINE_WARN("NotificationModule not available; debug pop-ups disabled");
        return;
    }
    // The default fade-out is ~2s, far too short to read diagnostic toasts.
    // Make our pop-ups linger so they can actually be read/photographed.
    NotificationModule_SetDefaultValue(NOTIFICATION_MODULE_NOTIFICATION_TYPE_INFO,
                                       NOTIFICATION_MODULE_DEFAULT_OPTION_DURATION_BEFORE_FADE_OUT, 15.0f);
    NotificationModule_SetDefaultValue(NOTIFICATION_MODULE_NOTIFICATION_TYPE_ERROR,
                                       NOTIFICATION_MODULE_DEFAULT_OPTION_DURATION_BEFORE_FADE_OUT, 15.0f);
}

void DeinitNotifications() {
    if (s_notifyInit) {
        NotificationModule_DeInitLibrary();
        s_notifyInit = false;
    }
}

void SetNotificationsEnabled(bool enabled) {
    s_notifyEnabled = enabled;
}

void NotifyGameWrite(uint8_t slot) {
    if (!s_notifyInit || !s_notifyEnabled.load()) {
        return;
    }
    // The game writes save data in bursts of blocks; collapse a burst into one
    // pop-up so the overlay isn't flooded. Unsigned subtraction is wrap-safe.
    const uint32_t now = NowMs();
    if ((uint32_t) (now - s_lastGameWriteNotifyMs.load()) < 1500) {
        return;
    }
    s_lastGameWriteNotifyMs = now;
    Notify(std::format("Game saving to emulated figure (slot {})", slot));
}

void QueueWrite(uint8_t slot, uint8_t block, const uint8_t *data16, const uint8_t *uid4) {
    // Write-back is opt-in and only ever touches data blocks. Reads alone can
    // never modify a figure; this is the only path that can.
    if (!s_running.load() || !s_writebackEnabled.load()) {
        return;
    }
    if (!IsWritableBlock(block)) {
        return;
    }
    WriteReq w;
    w.slot  = slot;
    w.block = block;
    memcpy(w.data, data16, SKY_BLOCK_SIZE);
    memcpy(w.uid, uid4, 4);
    std::lock_guard<std::mutex> lk(s_writeMutex);
    s_writeQueue.push(w);
}

} // namespace PhysicalPortal
