# re_nsyshid — Portal Passthrough + Figure Replacer

> 🍴 **Forked from [deReeperJosh/re_nsyshid](https://github.com/deReeperJosh/re_nsyshid).**
> All the original emulation is his work; this fork adds the features below.

A Wii U [Aroma](https://aroma.foryour.cafe/) plugin for Skylanders. It's a fork of
[**re_nsyshid**](https://github.com/deReeperJosh/re_nsyshid) by **deReeperJosh**
(which emulates Skylanders / Disney Infinity / LEGO Dimensions portals from figure
dumps) that adds two things on top:

- **Physical portal passthrough** — use a **real, wired Skylanders portal** as a
  live figure reader. Place a Skylander on the real portal and it appears in the
  game instantly; lift it and it's gone. No dumping, no menus. Your `.sky` dumps
  still work in the other slots, so physical and digital figures play side by side.
- **Figure Replacer** — tell the portal "when this figure is scanned, load *that*
  one instead" (e.g. scan Golden Queen, play as an Earth Trap). The physical toy
  is only a trigger and is **never written to**.

> ⚠️ **AI-generated.** The features this fork adds (physical-portal passthrough and
> the figure replacer), this README, and the build/CI setup were written by an
> **AI assistant (Claude)** — directed and **tested on real hardware** (Wii U +
> Skylanders Trap Team with a wired SuperChargers portal) by the maintainer. The
> underlying re_nsyshid emulation is upstream work by deReeperJosh. It's provided
> **as-is under GPLv2, with no warranty** — feel free to read the code. In normal
> use nothing ever modifies your physical toys: writing save data back to them is
> **opt-in and off by default**.

---

## Features

- Emulate a Skylanders portal to the game (upstream re_nsyshid behaviour).
- **Live passthrough** from a real wired Skylanders portal (`VID 0x1430 / PID 0x0150`).
- **Figure Replacer** — per-character mapping to a replacement `.sky`; progress
  persists into the replacement file, the physical toy stays untouched.
- Mix physical figures and `.sky` dumps at the same time.
- Optional, **UID-verified** save-back to physical figures (off by default).
- Optional on-screen notifications for what the plugin is doing.

## Requirements

- A Wii U running the **Aroma** environment.
- **Skylanders Trap Team** (the target title; other Skylanders games that use the
  same portal should work too).
- For passthrough / the replacer: a **wired Skylanders portal** — this fork is
  built and tested against the **SuperChargers "Spyro" portal** (`0x1430/0x0150`).
- (Optional, for notifications) the Aroma **NotificationModule**, which ships with
  standard Aroma setups.

## Installing

Copy the plugin to your SD card:

```
SD:/wiiu/environments/aroma/plugins/re_nsyshid_passthrough.wps
```

Don't run the stock `re_nsyshid.wps` at the same time — two plugins hooking
`nsyshid` will conflict. Install only this one.

> ⚠️ **Playing something other than Skylanders?** It's recommended to **turn the
> plugin off** (or at least set **Physical Portal Passthrough** to *false*) before
> launching any non-Skylanders game. The plugin hooks the Wii U's USB HID system
> (`nsyshid`) for every game, and this fork has only been tested with Skylanders,
> so leaving it on could interfere with other games or USB devices.

## Quick start

1. Plug your wired Skylanders portal into the Wii U.
2. Boot Aroma, open the plugin config menu (**L + ↓ + − (Minus)** by default).
3. Under **re_nsyshid (Portal Passthrough + Figure Replacer)** set:
   - **Emulation Status** → *Enable Emulated Devices*
   - **Device to Emulate** → *Emulate Skylander Portal*
   - **Physical Portal Passthrough (Skylanders)** → *true* (default)
4. Launch Skylanders Trap Team and put figures on the **real** portal — they show
   up in-game automatically.

> Settings are read when the engine starts (at app launch / regaining foreground),
> so set them from the Wii U Menu **before** launching the game. Changing a toggle
> mid-game won't take effect until you relaunch the title.

## Using the Figure Replacer

The replacer swaps a scanned figure's data for a different `.sky` dump, so the game
loads the replacement. Put your replacement dumps under
`SD:/wiiu/re_nsyshid/Skylanders/…` (the same folder the Skylander Manager browses).

1. In config → **Figure Spoof (Skylanders)**, turn on **Enable Figure Replacer**.
2. Return to the game and **scan the figure you want to replace** on the portal.
   The plugin remembers it as the "last-scanned figure".
3. Back in config → **Figure Spoof** → open **Replacement for last-scanned figure**
   (its value line shows the last-scanned figure and how many mappings you have):
   - **A** — browse and pick the replacement `.sky`.
   - **X** — clear the mapping for that figure.
4. Re-scan the physical figure. It now loads as the replacement — you'll see a
   `Replaced <original> → <replacement>` toast (enable notifications to see it).

Notes:
- The replacement should be a **valid Skylanders `.sky` dump**.
- **The physical toy is never written to.** A spoofed figure is loaded as a
  file-figure, so game progress saves into the **replacement `.sky`**, never the
  real figure (see [Write-back safety](#write-back-safety)).
- Turn **Enable Figure Replacer** off and every figure scans normally again.
- Mappings persist across reboots.

## Configuration reference

| Setting | Default | What it does |
|---|---|---|
| **Emulation Status** | Disabled | Master on/off for emulated devices. |
| **Device to Emulate** | None | Pick *Emulate Skylander Portal* for this plugin. |
| **Physical Portal Passthrough (Skylanders)** | On | Mirror a real portal's figures into the game. |
| **Write Saves Back to Physical Figures** | Off | Opt-in save-back to real toys (UID-verified, data-blocks only). |
| **Show Debug Notifications** | Off | On-screen toasts for portal/figure/write activity. |
| **Figure Spoof → Enable Figure Replacer** | Off | Turn the replacer on/off. |
| **Skylander / Infinity / Dimensions Manager** | — | Load `.sky` (and other) dumps into slots, as in upstream. |

### Debug notifications

With **Show Debug Notifications** on you get on-screen toasts for: figures being
placed/loaded/removed, the game saving to a figure, writes going back to a physical
figure (only when write-back is on), and replacer swaps. It needs the Aroma
NotificationModule; if that's missing the toggle simply does nothing. Off by
default — it's a diagnostic aid, not needed for normal play.

---

## Write-back safety

Reading a figure can never alter it. The only path that can modify a **physical**
toy is the opt-in save-back, and it is deliberately conservative — every write must
pass all of these:

- **Off by default.** Save-back only happens if you enable *Write Saves Back to
  Physical Figures*. With it off, the plugin cannot modify any toy.
- **Data blocks only.** Writes to block 0 (UID/manufacturer) and to sector trailers
  (keys/access bits) are refused — those are the blocks whose corruption would brick
  a tag.
- **UID verification.** Before each write, the plugin confirms the figure on the
  slot still has the exact UID it loaded. If a toy was swapped or lifted, the write
  is dropped rather than risk the wrong figure.
- **Replaced figures are excluded entirely.** A spoofed figure is loaded as a
  file-figure (no physical origin), so its saves go to the replacement `.sky` and
  are *never* queued to the real portal.

## How it works

re_nsyshid **hooks** the Wii U's `nsyshid` library so the game talks to a
software-emulated portal instead of USB hardware (unchanged upstream behaviour).
Passthrough needs to reach the *real* portal at the same time, so it drives it
through the **original, un-hooked** `nsyshid` functions (exposed as `Real_HID*`
wrappers) while the game keeps talking to the emulated one.

A background worker thread finds the physical portal by its `VID/PID`, activates
it, polls status, and on each placement reads all 64 NFC blocks and hands the dump
to the emulated portal — either straight through (`LoadFromPhysical`) or, if a
replacement is mapped, swapping in the replacement `.sky` first. All the NFC /
CRC / figure-parsing logic is **reused from upstream**; this fork adds plumbing,
not a second implementation.

## Building

Builds with the upstream Docker toolchain:

```bash
docker build -t re_nsyshid_builder .
docker run --rm -v ${PWD}:/project re_nsyshid_builder make dist
# -> dist/plugins/re_nsyshid_passthrough.wps
```

CI (`.github/workflows/build.yml`) does the same on every push and publishes the
`.wps` as a release. For verbose logs, build with `make DEBUG=VERBOSE` and watch
the Aroma logging module.

## What this fork adds vs upstream

- `src/devices/PhysicalPortal.{h,cpp}` — the physical-portal passthrough engine and
  `Real_HID*` wrappers.
- `src/devices/FigureSpoof.{h,cpp}` — the figure replacer (mappings + storage).
- `src/devices/Skylander.{h,cpp}` — `LoadFromPhysical` / `RemoveFromPhysical`, a
  `physicalSlot` tag, and save forwarding to the real toy.
- `src/main.cpp` — passthrough / write-back / notifications / figure-replacer
  config, and start/stop wiring around app lifecycle.
- On-screen notifications via the Aroma NotificationModule.

## Credits & license

Based on [**re_nsyshid**](https://github.com/deReeperJosh/re_nsyshid) by
**deReeperJosh**, which itself draws on the Skylanders/Infinity/Dimensions
emulation work in [Dolphin](https://github.com/dolphin-emu/dolphin) and
[Cemu](https://github.com/cemu-project/Cemu). Licensed under **GPLv2** (see
`LICENSE`), same as upstream. Not affiliated with or endorsed by Activision.
