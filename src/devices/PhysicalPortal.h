#pragma once

#include <cstdint>
#include <string>
#include <nsyshid/hid.h>

//
// Physical Skylanders portal passthrough.
//
// re_nsyshid hooks (replaces) the nsyshid library so it can present an
// *emulated* portal to the game. To talk to a *real* USB portal at the same
// time we must reach the original, un-hooked nsyshid implementation. WUPS keeps
// a pointer to the original of every replaced function in `real_<name>`; these
// thin wrappers (implemented in nsyshid.cpp) expose those to the rest of the
// plugin so the passthrough engine can drive the physical device directly.
//
int32_t Real_HIDSetup();
int32_t Real_HIDTeardown();
int32_t Real_HIDAddClient(HIDClient *client, HIDAttachCallback attachCallback);
int32_t Real_HIDDelClient(HIDClient *client);
int32_t Real_HIDSetReport(uint32_t handle, uint8_t reportType, uint8_t reportId,
                          uint8_t *buffer, uint32_t bufferLength,
                          HIDCallback callback, void *userContext);
int32_t Real_HIDRead(uint32_t handle, uint8_t *buffer, uint32_t bufferLength,
                     HIDCallback callback, void *userContext);
int32_t Real_HIDWrite(int32_t handle, uint8_t *buffer, uint32_t bufferLength,
                      HIDCallback callback, void *userContext);

namespace PhysicalPortal {

// VID/PID of the Skylanders portal. On the Wii U the portal enumerates as
// 0x3014/0x5001 (what re_nsyshid also impersonates); 0x1430/0x0150 is how the
// wired Wii/PC portal shows up. We accept either.
constexpr uint16_t PORTAL_VID      = 0x1430;
constexpr uint16_t PORTAL_PID      = 0x0150;
constexpr uint16_t PORTAL_VID_WIIU = 0x3014;
constexpr uint16_t PORTAL_PID_WIIU = 0x5001;

// Start the passthrough engine. No-op unless the Skylander portal is being
// emulated and passthrough is enabled in the config. Safe to call repeatedly.
void Start();

// Stop the passthrough engine and release the physical device. Safe to call
// even if it was never started.
void Stop();

// Pause/resume the worker's USB I/O without tearing the stack down. Used around
// HOME-menu / foreground transitions, where a full Stop() would crash.
void Pause();
void Resume();

// Live toggle for writing save data back to physical figures.
void SetWritebackEnabled(bool enabled);

// Emit an info toast through the debug-notification path (gated by the
// "Show Debug Notifications" toggle and overlay readiness). Used by the
// audio-capture build to report what the game sends to the portal.
void DebugToast(const std::string &msg);

// Whether the engine worker is currently running.
bool IsRunning();

// Queue a single 16-byte block to be written back to the physical figure on
// the given physical portal slot. `uid4` is the figure's UID (first 4 bytes of
// block 0) so a removed/swapped figure can be detected before writing. Called
// from the emulated portal when the game saves data to a figure. Ignored if the
// engine isn't running.
void QueueWrite(uint8_t slot, uint8_t block, const uint8_t *data16, const uint8_t *uid4);

// On-screen notification ("debug view") support. When enabled, the engine
// shows toast pop-ups for key events via the Aroma NotificationModule.
void InitNotifications();                   // init the notification library once
void DeinitNotifications();                 // tear it down
void SetNotificationsEnabled(bool enabled); // toggle the pop-ups on/off
void NotifyGameWrite(uint8_t slot);         // called from the emulated WriteBlock

} // namespace PhysicalPortal
