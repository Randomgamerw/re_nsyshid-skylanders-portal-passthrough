#include "PhysicalPortal.h"

#include "Skylander.h"
#include "re_nsyshid.h"
#include "utils/logger.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <queue>
#include <string_view>
#include <thread>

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
};

std::atomic<bool> s_running{false};
std::atomic<bool> s_haveHandle{false};
std::atomic<uint32_t> s_handle{0};

std::thread s_worker;
HIDClient s_client{};

std::queue<WriteReq> s_writeQueue;
std::mutex s_writeMutex;

constexpr uint32_t PACKET_SIZE = 0x20; // 32 byte interrupt packets

// Called by the real nsyshid for every physical HID device. We only claim the
// Skylanders portal; everything else is left for other consumers.
int32_t AttachCallback(HIDClient * /*client*/, HIDDevice *device, HIDAttachEvent attach) {
    if (device != nullptr && device->vid == PORTAL_VID && device->pid == PORTAL_PID) {
        if (attach == HID_DEVICE_ATTACH) {
            s_handle     = device->handle;
            s_haveHandle = true;
            DEBUG_FUNCTION_LINE_INFO("Physical Skylanders portal attached (handle %d)", device->handle);
        } else {
            s_haveHandle = false;
            DEBUG_FUNCTION_LINE_INFO("Physical Skylanders portal detached");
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
bool ReadFigure(uint32_t handle, uint8_t slot, uint8_t *out1024) {
    for (uint8_t block = 0; block < SKY_BLOCK_COUNT; block++) {
        bool ok = false;
        for (int attempt = 0; attempt < 4 && !ok && s_running.load() && s_haveHandle.load(); attempt++) {
            uint8_t cmd[PACKET_SIZE] = {};
            cmd[0]                   = 'Q';
            cmd[1]                   = slot;
            cmd[2]                   = block;
            SendCommand(handle, cmd);

            for (int r = 0; r < 24; r++) {
                uint8_t buf[PACKET_SIZE] = {};
                if (ReadPacket(handle, buf) <= 0) {
                    break;
                }
                if (buf[0] == 'Q' && buf[2] == block && (buf[1] & 0x0F) == slot) {
                    if (buf[1] & 0x10) {
                        memcpy(out1024 + (block * SKY_BLOCK_SIZE), buf + 3, SKY_BLOCK_SIZE);
                        ok = true;
                    }
                    // figure no longer present -> abort the read
                    break;
                }
                // status or unrelated query packet, keep reading
            }
        }
        if (!ok) {
            DEBUG_FUNCTION_LINE_WARN("Failed to read block %d of physical figure on slot %d", block, slot);
            return false;
        }
    }
    return true;
}

// Flush queued save-data writes to the physical figures.
void DrainWrites(uint32_t handle) {
    for (;;) {
        WriteReq w;
        {
            std::lock_guard<std::mutex> lk(s_writeMutex);
            if (s_writeQueue.empty()) {
                return;
            }
            w = s_writeQueue.front();
            s_writeQueue.pop();
        }

        uint8_t cmd[PACKET_SIZE] = {};
        cmd[0]                   = 'W';
        cmd[1]                   = w.slot;
        cmd[2]                   = w.block;
        memcpy(cmd + 3, w.data, SKY_BLOCK_SIZE);
        SendCommand(handle, cmd);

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
            std::array<uint8_t, SKY_FIGURE_SIZE> data{};
            if (ReadFigure(handle, slot, data.data())) {
                DEBUG_FUNCTION_LINE_INFO("Loading physical figure from slot %d into emulated portal", slot);
                g_skyportal.LoadFromPhysical(slot, data.data());
                present[slot] = true;
            }
        } else if (!isPresent && present[slot]) {
            DEBUG_FUNCTION_LINE_INFO("Removing physical figure on slot %d from emulated portal", slot);
            g_skyportal.RemoveFromPhysical(slot);
            present[slot] = false;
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

    while (s_running.load()) {
        if (!s_haveHandle.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        const uint32_t handle = s_handle.load();
        std::array<bool, MAX_SKYLANDERS> present{};
        present.fill(false);

        Activate(handle);

        while (s_running.load() && s_haveHandle.load()) {
            DrainWrites(handle);

            uint8_t buf[PACKET_SIZE] = {};
            const int32_t n          = ReadPacket(handle, buf);
            if (n <= 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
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

    EmulationStatus status = DISABLED;
    DeviceToEmulate dev    = NONE;
    bool passthrough       = true;
    WUPSStorageAPI::Get(std::string_view(EMULATION_STATUS_CONFIG_ID), status);
    WUPSStorageAPI::Get(std::string_view(EMULATED_DEVICE_CONFIG_ID), dev);
    WUPSStorageAPI::Get(std::string_view(PORTAL_PASSTHROUGH_CONFIG_ID), passthrough);

    if (status != ENABLED || dev != SKYLANDER || !passthrough) {
        return;
    }

    s_running = true;
    s_worker  = std::thread(WorkerThread);
}

void Stop() {
    if (!s_running.exchange(false)) {
        return;
    }
    if (s_worker.joinable()) {
        s_worker.join();
    }
}

bool IsRunning() {
    return s_running.load();
}

void QueueWrite(uint8_t slot, uint8_t block, const uint8_t *data16) {
    if (!s_running.load()) {
        return;
    }
    WriteReq w;
    w.slot  = slot;
    w.block = block;
    memcpy(w.data, data16, SKY_BLOCK_SIZE);
    std::lock_guard<std::mutex> lk(s_writeMutex);
    s_writeQueue.push(w);
}

} // namespace PhysicalPortal
