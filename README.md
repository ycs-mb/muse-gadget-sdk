<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Muse firmware for CGOTCHI ESP32-S3

This repository provides Muse firmware for the CGOTCHI ESP32-S3, hardware V1 and V2. It is a fork of Meta's open-source Muse Gadgets SDK via the `ALTIO-AI-PRIVATE-LIMITED/muse-gadget-sdk` `cgotchi-muse` base. The CGOTCHI work is independent and is not affiliated with Meta; the Muse Gadgets SDK is open-source personal tinkering, not a supported Meta product.

## What you get

- A push-to-talk voice companion: touch and hold the home screen, speak, and release to send.
- Server-side transcription and reply generation, with reply speech and captions streamed back to the device.
- A touch display UI with on-device settings.
- Signed over-the-air updates on signed release builds.

Audio uploads over Wi-Fi through an encrypted Noise session to your Muse VM. There is no on-device speech-to-text.

## Hardware

| Component | CGOTCHI |
|---|---|
| Board | CGOTCHI hardware V1 or V2 |
| MCU | ESP32-S3 |
| Display | 296x240 touch display |
| Audio input | Two microphones |
| Audio output | Speaker |
| Radios | Wi-Fi and BLE 5 |
| Other input | Motion sensing |
| Flash | Varies by unit; check yours before flashing |
| PSRAM | Varies by unit; check yours before flashing |

Use build target `gotchi` for V1 and `gotchi2` for V2.

V2 support is separate because the V1 code did not power the screen, touch, and audio rail on V2, and used the wrong pins for reset, the amplifier, Vol+, and the middle key. The V2 pin assignments were reverse-read from the makers' V2 firmware and are undocumented upstream.

## What you need

- A CGOTCHI ESP32-S3 device.
- A data-capable USB-C cable.
- A macOS or Linux computer.
- The Muse app for initial pairing and pairing resets.
- A personal Muse Gadgets SDK token from [gadgets.muse.ai](https://gadgets.muse.ai), under **Account > SDK tokens**. Tokens have the `mgst_` prefix, are tied to your account, and are for personal use. Read the Gadget SDK Terms before using one.

## Install

### 1. Back up the stock firmware

Back up the full flash before your first USB flash. Replace `PORT` with your serial port:

```sh
esptool --chip esp32s3 -p PORT -b 460800 read-flash 0 0x1000000 cgotchi-backup.bin
```

`0x1000000` reads 16 MB. Adjust the size to match your device's flash, and keep the resulting backup somewhere safe.

### 2. Install ESP-IDF v6.0.1

Use **ESP-IDF v6.0.1 exactly**. ESP-IDF 6.1 can build the firmware, but audio fails with that version.

On macOS, install the prerequisites with Homebrew:

```sh
brew install cmake ninja dfu-util python3
```

Clone and install ESP-IDF:

```sh
git clone -b v6.0.1 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v6.0.1
~/esp/esp-idf-v6.0.1/install.sh esp32s3
```

### 3. Clone this repository

Clone the repository and check out the `cgotchi-muse` branch:

```sh
git clone --branch cgotchi-muse https://github.com/ycs-mb/muse-gadget-sdk.git
cd muse-gadget-sdk/esp32
```

### 4. Create the build directory

From the `esp32` directory, build once before adding your token:

```sh
IDF_EXPORT=~/esp/esp-idf-v6.0.1/export.sh tools/muse/board.sh build gotchi2
```

For V1 hardware, replace `gotchi2` with `gotchi`.

### 5. Set your SDK token

Set `CONFIG_GADGET_SDK_TOKEN` in the generated configuration file:

- V2: `build-muse-cheeko-gotchi-v2/sdkconfig`
- V1: `build-muse-cheeko-gotchi/sdkconfig`

You can also configure it with `idf.py menuconfig`. Never commit, share, or print the token-bearing `sdkconfig`.

### 6. Rebuild and flash

Rebuild with the same build command, then flash over USB:

```sh
IDF_EXPORT=~/esp/esp-idf-v6.0.1/export.sh tools/muse/board.sh build gotchi2
tools/muse/board.sh flash gotchi2
```

For V1, use `gotchi` in both commands. The flash command finds the serial port and uses 460800 baud. If flashing fails to open the port, close any browser tab or application that may be holding it.

CI firmware artifacts are tokenless and will not pair a fresh device. Build your own firmware with your token instead.

## Pair with the Muse app

A phone is required for first pairing and after a pairing reset.

1. Open **Settings > Devices** in the Muse app.
2. Turn on **Developer mode**.
3. Choose **Add Device**.
4. Select the device named `MuseGadget-XXXXXX`.
5. Enter the code shown.
6. Press **Vol+** on the device to confirm.
7. Join Wi-Fi.

After pairing, the device talks to `api.muse.ai` and your Muse VM over its own Wi-Fi. No phone relay was found in that path.

You can add another Wi-Fi network directly on the device under **Settings > Wi-Fi**. End-to-end phone-free operation is still being verified, so do not yet treat pairing and steady-state operation as fully phone-independent.

## Controls

| Control | Action |
|---|---|
| Touch and hold home screen | Talk; release to send |
| Tap avatar | Pet it |
| Swipe left | Open settings |
| Vol+ / Vol- | Volume |
| Vol+ during pairing | Confirm pairing |
| Middle button | Screen/power |

## Updates

On a device already running a signed release build, **Settings > Update** installs the latest approved release. Releases are signed, and firmware refuses older versions even when a downgrade is forced. The saved device token persists across updates, so update images carry no token.

A release build also updates itself. It checks every hour and installs a newer release when it is idle, has Wi-Fi, has phone-setup Bluetooth off, and is on a computer's USB port or above 50% battery. An unknown battery level counts as too low. (V2 can't see a wall charger, so there the battery level decides.) The restart waits for the same conditions, except Wi-Fi. Each version is downloaded three times at most. If three checks in a row can't reach a release at all, it checks once a day until one does.

A release that has been connected to Muse for 24 hours in all becomes the **stable** one; time offline doesn't count. Automatic updates start once there is a stable release, so there is always one to go back to. Until then, use **Settings > Update**. (With its screen off on battery, the device leaves Wi-Fi, so the 24 hours pass fastest on a computer's USB port.)

If a newer release then turns out bad, the device downloads the stable one again from GitHub and won't install the bad one by itself. A release is bad if:

- it crashes twice with less than 10 minutes of running between; or
- Muse answers it for 5 minutes, but the release has never managed to open a session. Muse not answering is an outage, and changes nothing.

This is the only downgrade allowed, and only to that exact signed image (version and SHA-256), so don't delete old releases. The copy in the other app slot isn't used: the bootloader goes back to it only if a new image dies before it can take over, and the device then downloads the stable release if that copy isn't it.

Limits: a release that keeps crashing before Wi-Fi is up can't download anything, and needs a USB flash; one that can't reach Muse at all stays until a newer release fixes it; and a hang that doesn't crash is not detected.

A device must already be running a signed release build to accept signed updates. If you built your own firmware, update by rebuilding and flashing over USB, or set up your own signing key and release workflow.

Release tags follow `999.1.0`, `999.2.0`, and so on. The signed `gotchi2` release workflow builds the firmware, waits for maintainer approval, signs it with a private key held as a GitHub secret, checks that no SDK token is embedded, and publishes to GitHub Releases. Pull requests never receive the signing key.

### Security boundaries

- Signed OTA protects Wi-Fi updates only; anyone with physical USB access can reflash the device.
- Full Secure Boot is deliberately not enabled because it is permanent and can brick the device.
- Losing the signing key is recoverable with one USB flash.
- Automatic rollback catches a build that cannot connect.
- Rollback does not catch a build that connects but has a dark screen or no sound.

## What changed in this fork

| PR | Change |
|---|---|
| [#2](https://github.com/ycs-mb/muse-gadget-sdk/pull/2) | Added CGOTCHI hardware V2 support and the `gotchi2` build target, including the V2 power rail and corrected pins. |
| [#3](https://github.com/ycs-mb/muse-gadget-sdk/pull/3) | Disabled OTA for `gotchi2` builds because the repository signing key was public. Signed release OTA subsequently superseded this for release builds. |
| [#4](https://github.com/ycs-mb/muse-gadget-sdk/pull/4) | Reduced GitHub checks from 21 jobs to two: host tests and the `gotchi2` build. CI uploads a tokenless `gotchi2` firmware artifact for 30 days and skips docs-only changes. |
| [#5](https://github.com/ycs-mb/muse-gadget-sdk/pull/5) | On first start, firmware copies its compiled SDK token into its own saved entry. The saved token survives unpairing and updates, so later updates need not carry a token. |
| [#6](https://github.com/ycs-mb/muse-gadget-sdk/pull/6) | Refuses updates older than the running version, even when force is requested. |
| [#7](https://github.com/ycs-mb/muse-gadget-sdk/pull/7) | Added the signed CGOTCHI V2 release workflow. |
| [#8](https://github.com/ycs-mb/muse-gadget-sdk/pull/8) | Added **Settings > Update**, which installs the latest approved release. |
| [#9](https://github.com/ycs-mb/muse-gadget-sdk/pull/9) | Fixed memory use so the updater and network tunnel can start when internal RAM is low. On a paired device, Bluetooth starts only when phone setup is enabled. |

### Not merged

PR [#1](https://github.com/ycs-mb/muse-gadget-sdk/pull/1) proposes an opt-in external TTS fallback, default off. It remains open and unmerged, and the decision is deferred. It is not a feature of this branch.

CI checks only host tests and the `gotchi2` build. Other boards, the simulator, and the Linux client are not checked in CI. This is a reduction in CI coverage, not a claim that those inherited targets are broken.

## Known limits

### Battery reporting

The Battery screen shows **“No battery / None”**. The firmware cannot read a battery gauge, so it reports neither a percentage nor charging state. Investigation remains open; that screen does not establish whether the hardware has battery-gauge capability.

### Untested or unfinished

- Middle-key behaviour in some paths.
- Battery power-off and wake behaviour.
- V1 hardware regression testing.
- End-to-end phone-free operation after pairing.

The on-device avatar is the generic Muse avatar.

## Repository layout

| Path | Role in this fork |
|---|---|
| [`esp32`](esp32) | ESP32 firmware and CGOTCHI work; the active part of this repository |
| [`linux`](linux) | Inherited upstream Linux SDK; not built in CI |
| [`skills`](skills) | Inherited upstream content |
| [`.github`](.github) | Lean CI and the signed release workflow |

## Upstream credit and licence

This fork retains credit to Meta's open-source Muse Gadgets SDK and to the intermediate `ALTIO-AI-PRIVATE-LIMITED/muse-gadget-sdk` base.

The repository is licensed under the Apache License, Version 2.0; see [`LICENSE`](LICENSE), except for third-party files that retain their upstream licences:

| Path | Upstream | Licence |
|---|---|---|
| [`esp32/components/minimp3`](esp32/components/minimp3) | [lieff/minimp3](https://github.com/lieff/minimp3) | CC0-1.0; see its [`LICENSE`](esp32/components/minimp3/LICENSE) |
| [`esp32/main/pixel_font.c`](esp32/main/pixel_font.c) | Adafruit GFX `glcdfont.c` | BSD-2-Clause; see the file header |

The Apache License does **not** cover the Jollybot avatar in [`esp32/avatar`](esp32/avatar).

## Contributing

Issues and pull requests are welcome. Keep changes scoped to CGOTCHI, and never commit SDK tokens, token-bearing configuration files, or signing keys.

Flashing custom firmware can brick the device and void its warranty. Proceed at your own risk, and keep your full-flash backup so you can restore the stock firmware.
