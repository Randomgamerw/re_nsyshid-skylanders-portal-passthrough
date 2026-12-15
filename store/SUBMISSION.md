# Homebrew App Store submission

Everything needed to submit this plugin to the [Wii U Homebrew App
Store](https://hb-app.store/wiiu) lives in this folder. The store has a **Plugins**
category and distributes Aroma `.wps` plugins, so this is eligible. It's built from
a `pkgbuild.json` by fortheusers' `spinarak` tool.

## Files in this folder

| File | Status | Notes |
|---|---|---|
| `pkgbuild.json` | ✅ ready | The app manifest. Fetches the `.wps` from the v1.0.0 release. |
| `icon.png` | ✅ 256×256 starter | A clean portal icon — replace with your own if you'd like. |
| `screen.png` | ✅ ready | Snap Shot on the real SuperChargers portal, loaded in-game with the plugin toasts visible. |
| `banner.png` | ✅ ready | 848×208 store banner (the submit form asks for it). |

### 1. `pkgbuild.json` — check before submitting
It's filled in and valid, but confirm these:
- **`author`** — currently `Randomgamerw`; change to the handle you want shown.
- **`url`** / the asset **`url`** — point at your repo and the exact v1.0.0 `.wps`
  download (`.../releases/download/v1.0.0/re_nsyshid_passthrough.wps`). That
  release download link must stay live — the store fetches from it.
- **`version`** — bump this (and re-point the asset URL) for future releases.
- **`category`** — `tool`; fortheusers may re-file it under the Plugins category.

### 2. `icon.png`
A 256×256 PNG is included. If you want a different one, keep it **square PNG**
(256×256 is the safe size) and named `icon.png`.

### 3. `screen.png` — please add
Add one clear screenshot named `screen.png`. Good choices: the plugin **config
menu** (showing the Passthrough / Figure Spoof options) or **in-game** with a
`Replaced X → Y` / `Figure loaded` toast visible. A clean capture (not a phone
photo of the TV if you can avoid it) looks best in the store.

## How to submit

1. Go to **https://submit.fortheusers.org** (the official submission form; the
   rules are at **hb-app.store/submit-or-request**) and pick the **Wii U** store.
2. Provide this `pkgbuild.json` plus `icon.png` and `screen.png` following their
   steps. They curate the store, so they may tweak the name/category.
3. **Attribution matters:** present this clearly as a **fork of `re_nsyshid` by
   deReeperJosh** that adds passthrough + a figure replacer (the `details` text
   already says so). The original may already be on the store — being explicit
   avoids confusion and is good etiquette.

## Requirements — already met

- **Open-source:** GPLv2 (see `LICENSE`).
- **Public release with a stable download:** v1.0.0 on GitHub Releases.
- **No copyrighted game data shipped:** the plugin ships only code.
