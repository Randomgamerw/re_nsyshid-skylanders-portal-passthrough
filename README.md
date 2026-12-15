# re_nsyshid — Physical Portal Passthrough fork

A fork of [**re_nsyshid** v0.4.4](https://github.com/deReeperJosh/re_nsyshid) (an
Aroma plugin that emulates Skylanders / Disney Infinity / LEGO Dimensions HID
devices on the Wii U) that adds **live passthrough from a real, physical
Skylanders portal**.

Instead of loading `.bin` figure dumps through the config menu, this fork reads
NFC data straight off the figures sitting on your **physical wired Skylanders
portal** (`VID 0x1430 / PID 0x0150`) and mirrors them into the emulated Trap Team
portal in real time. Place a Skylander on the real portal → it appears in the
game. Take it off → it disappears. Saves the game writes go back onto the real
toy.

> **Status / honesty note:** the emulation side is unchanged from upstream and is
> known-good. The passthrough engine is new code written against the documented
> Skylanders portal protocol (the same one upstream already emulates) and the
> Wii U `nsyshid` HID API. It compiles via the upstream Docker toolchain (see
> CI), but it has **not been verified on real hardware** by me — see
> [Limitations & things to verify](#limitations--things-to-verify). Treat the
> first run as a hardware bring-up.

---

## How it works

re_nsyshid works by **replacing** (hooking) the Wii U's `nsyshid` library
functions so the game talks to a software-emulated portal (`g_skyportal`) instead
of real USB hardware. That part is untouched here.

The trick for passthrough is that we need to talk to **two** portals at once:

| Portal | Who talks to it | How |
|---|---|---|
| **Emulated** portal (`VID 0x3014 / PID 0x5001`) | the **game** (Trap Team) | via the hooked `nsyshid` functions — unchanged upstream behaviour |
| **Physical** portal (`VID 0x1430 / PID 0x0150`) | **this plugin** | via the *original, un-hooked* `nsyshid` functions |

Because our own hooks intercept every `nsyshid` call, we can't use the normal
`HIDAddClient` / `HIDRead` to reach real hardware — those would just loop back
into the emulator. WUPS keeps a pointer to the original of every replaced
function in `real_<name>`; this fork exposes thin wrappers around those
(`Real_HIDSetup`, `Real_HIDAddClient`, `Real_HIDRead`, `Real_HIDSetReport`, …)
so the passthrough engine can drive the real device directly while the game keeps
talking to the emulated one.

### The passthrough engine (`src/devices/PhysicalPortal.cpp`)

A background worker thread:

1. **Finds the portal** — registers an `HIDClient` through `Real_HIDAddClient` and
   claims the device whose `VID/PID == 0x1430/0x0150`.
2. **Activates it** — sends the `A` (activate) command, exactly like the game
   does to the emulated portal.
3. **Polls status** — continuously reads the 32-byte interrupt `S` (status)
   packets the portal streams. The status word packs 2 bits per slot for all 16
   slots, identical to the format upstream already emulates in
   `SkylanderPortal::GetStatus()`.
4. **On figure placement** — reads all 64 NFC blocks (`Q` query-block commands,
   16 bytes each = the full 1024-byte figure), assembles the dump, and calls the
   new `SkylanderPortal::LoadFromPhysical(slot, data)` to drop it into the
   matching emulated slot.
5. **On figure removal** — calls `SkylanderPortal::RemoveFromPhysical(slot)` to
   clear that emulated slot.
6. **On save-back** — when Trap Team writes save data, the emulated
   `SkylanderPortal::WriteBlock()` now also queues the block via
   `PhysicalPortal::QueueWrite()`; the worker flushes it to the real figure with
   a `W` (write-block) command. Because passthrough figures carry no file path,
   the existing `.bin` "Save" path is a no-op for them — data goes to the toy, not
   the SD card.

Physical portal slot `N` is mapped directly to emulated UI slot `N`, so
placement, removal and write-back all line up. All figure
reading/writing/CRC/NFC logic is **reused** from upstream `Skylander.cpp` — the
fork adds plumbing, not a second NFC implementation.

### Threading / safety
- One worker thread owns all physical USB I/O (no concurrent access to the real
  endpoint).
- Save-back blocks are handed over through a small mutex-protected queue, so the
  game's HID thread never blocks on USB.
- The worker is started/stopped around foreground transitions and app
  start/exit, and clears any figures it placed when the portal disappears.

---

## Building

This fork builds with the **upstream Dockerfile**, unchanged. Two ways:

### Option A — GitHub Actions (recommended, no local toolchain)
A workflow at `.github/workflows/build.yml` builds the Docker image and runs
`make dist` on every push to `main` / `claude/**` (and via *Run workflow*). Grab
the `re_nsyshid_passthrough` artifact from the Actions run — it contains the
`.wps`. This is the path used to produce the binary, since the devkitPPC/WUPS
toolchain images are only pullable from CI runners in some environments.

### Option B — locally with Docker
```bash
docker build -t re_nsyshid_builder .
docker run --rm -v ${PWD}:/project re_nsyshid_builder make dist
# -> dist/plugins/re_nsyshid_passthrough.wps
```

The output is a **single standalone** `re_nsyshid_passthrough.wps`.

---

## Installing

Copy the built plugin to your SD card:

```
SD:/environment/aroma/plugins/re_nsyshid_passthrough.wps
```

(Remove or don't use the stock `re_nsyshid.wps` at the same time to avoid two
plugins fighting over `nsyshid`.)

## Using it

1. Plug your physical wired Skylanders portal into the Wii U.
2. Boot into Aroma, open the plugin config menu (**L + ↓ + SELECT** by default).
3. Under **re_nsyshid (Portal Passthrough)**:
   - **Emulation Status** → *Enable Emulated Devices*
   - **Device to Emulate** → *Emulate Skylander Portal*
   - **Physical Portal Passthrough (Skylanders)** → *true* (default)
4. Launch Skylanders Trap Team.
5. Put figures on the **real** portal. They show up in-game automatically — no
   file loading, no menus.

The manual "Skylander Manager" file-loading menu still exists and still works; if
passthrough is on it will be driving the slots for you. You can flip passthrough
off to go back to pure file-based loading.

---

## Limitations & things to verify

This is new code that has not been run on hardware by the author. The most likely
spots to need a tweak during bring-up:

- **Command transport.** Commands are sent with `Real_HIDSetReport` (HID
  SET_REPORT, output report `0x02`/`0x00`), mirroring how the game drives the
  emulated portal. If your portal expects commands on the interrupt **OUT**
  endpoint instead, switch `SendCommand()` to use `Real_HIDWrite` (a ready-made
  wrapper is already provided).
- **Synchronous reads.** `Real_HIDRead` is called with a `NULL` callback for
  blocking reads. If your firmware/IOSU only supports async reads, this needs an
  async/callback wrapper.
- **Activation handshake.** Only the `A`/activate command is sent. Some portals
  like a reset (`R`) or LED init first; add it in `Activate()` if figures don't
  enumerate.
- **Status bit meaning.** Presence is taken as "low bit of the 2-bit slot code"
  (`ready` or `added`), matching upstream's emulated status. Verify against your
  portal if placement detection is flaky.
- **Write-back blocks.** Trap Team only rewrites certain (data) blocks; those are
  forwarded verbatim to the same block on the toy. Don't experiment with figures
  you can't afford to corrupt until you've confirmed read works.

Logging: build with `make DEBUG=VERBOSE` (or `DEBUG=1`) and watch via the Aroma
logging module — the engine logs attach/detach, per-figure load/remove, and
block read failures.

---

## What changed vs upstream v0.4.4

- `src/devices/PhysicalPortal.{h,cpp}` — **new**: passthrough engine + `Real_HID*`
  wrapper declarations.
- `src/nsyshid.cpp` — added `Real_HID*` wrapper definitions over the WUPS
  `real_*` originals.
- `src/devices/Skylander.{h,cpp}` — added `LoadFromPhysical` / `RemoveFromPhysical`,
  a `physicalSlot` tag on each figure, and a `WriteBlock` hook that forwards saves
  to the real toy.
- `src/main.cpp` — new **Physical Portal Passthrough** config toggle and
  start/stop wiring on app start/exit and foreground transitions.
- `Makefile` — output renamed to `re_nsyshid_passthrough.wps`.
- `.github/workflows/build.yml` — builds the `.wps` on this fork's branches.

## Credits & license

Based on [re_nsyshid](https://github.com/deReeperJosh/re_nsyshid) by
**deReeperJosh**, which itself draws on the Skylanders/Infinity/Dimensions
emulation work in [Dolphin](https://github.com/dolphin-emu/dolphin) and
[Cemu](https://github.com/cemu-project/Cemu). Licensed under **GPLv2** (see
`LICENSE`), same as upstream.
