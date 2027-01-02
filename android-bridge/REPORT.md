# CGOTCHI-24B/24C Android app: build report

## Status

| Check | Result |
|---|---|
| `:core` unit tests (JVM, through Gradle) | 60 passed |
| Kotlin type-check of core + app against the API 36 framework jar (Robolectric `android-all`) | clean |
| `aapt2` compile + link of manifest and resources | clean |
| `:app` Gradle script configures (AGP 8.13.2) | yes |
| `assembleDebug` with a real Android SDK | **not run** |
| Anything on a phone or against a Gotchi | **not run** |

CI is the first real build. `android-all` also exposes hidden APIs and may annotate nullability
differently from the SDK's `android.jar`, so a small compile fix there is possible.

## Architecture

- `:core` (pure Kotlin/JVM): frames, MACs, the connection state machine, durable store and ledger,
  forwarder, pinned HTTPS. Everything with a rule in the spec is here and unit tested.
- `:app` (Android glue, framework APIs only, no androidx or third-party libraries): foreground
  service, GATT, Keystore, two screens.
- Threads: one BLE handler thread (GATT + session), one HTTP executor (forwarder). The store is
  synchronized and shared.
- Ledger: one small properties file per note, written tmp → fsync → rename → directory fsync,
  instead of Room/SQLite. §3.5 allows a fsynced sidecar; it adds no dependency and the crash
  states can be tested with real files in the JVM.
- minSdk 33, target/compile 36, Kotlin 2.2.20, AGP 8.13.2, Gradle 8.14.3 (checksum pinned).

## File map

| File | Holds |
|---|---|
| `core/.../BleConstants.kt` | UUIDs and protocol numbers (single place) |
| `core/.../Frames.kt` | §2.3 encode/decode |
| `core/.../Auth.kt` | Transcript and MACs |
| `core/.../Session.kt` | Phone side of one connection |
| `core/.../NoteStore.kt` | Staging, commit, ledger, re-ack proof, retention |
| `core/.../Files.kt` | fsync, atomic write, hashing |
| `core/.../Forwarder.kt` | Queue, status handling, backoff |
| `core/.../Receiver.kt` | Paste line, pinned HTTPS POST, Tailscale address test |
| `app/.../BridgeService.kt` | Foreground service, arming, enrolment, alarms, notification |
| `app/.../GotchiLink.kt` | GATT connection, serialized operations, silence timer |
| `app/.../Settings.kt` | Keystore keys, enrolment and receiver config |
| `app/.../Wakeups.kt` | Boot/update receiver, companion presence service |
| `app/.../MainActivity.kt`, `SetupActivity.kt`, `Ui.kt` | Status, note list, setup |
| `app/.../BridgeApp.kt` | Shared instances, Android directory fsync |

## Protocol section → code

| Spec | Code |
|---|---|
| §1.2 custody | `NoteStore.complete/commit`, `Forwarder.send` |
| §1.4 connection machine | `BridgeService.arm`, `GotchiLink` |
| §2.1 UUIDs | `BleConstants` |
| §2.3 frames, MACs | `Frames`, `Auth` |
| §2.3 rules 1–2 | `Session.onHello`, `Frames.decode` |
| rules 3–7 | `Session.onData/reply`, `NoteStore.offer` |
| rule 8 | `NoteStore.offer/complete` |
| rules 9–10 | `Session.handle`, `NoteStore.gone` |
| §2.3 phone silence timer | `GotchiLink.heard` |
| §2.4 MTU/link | `GotchiLink.onConnectionStateChange/onMtuChanged` |
| §2.5 enrolment | `SetupActivity.associate`, `BridgeService.enrol/sendEnrol/forget`, `Settings` |
| §3.4 resume, 7-day parts, ENOSPC | `NoteStore.offer/reconcile` |
| §3.5 commit order, re-ack, no-backup store | `NoteStore`, `BridgeApp`, manifest + `data_extraction_rules.xml` |
| §3.6–3.7 dedup, quarantine, discard | `NoteStore`, `Forwarder`, `MainActivity` |
| §4.1 request, statuses, backoff, battery | `Forwarder`, `PinnedTransport`, `BridgeService.forward/schedule` |
| §4.2 paste line, pin, token storage | `ReceiverConfig`, `PinnedTransport`, `Settings`, `SetupActivity` |
| §4.3 lifecycle | `BridgeService`, `Wakeups.kt`, manifest |

§1.1, §1.3, §1.5, §2.2 are Gotchi behaviour. §4.2 multi-token is receiver work, not in this repo.

## Tests (60, all in `core/src/test`)

- `FramesTest` (8): wire layout, endianness, MAC vectors computed independently in Python,
  malformed vs invalid, version-before-length.
- `SessionTest` (29) against `FakeGotchi`, which builds frames and MACs itself: auth failures,
  window thresholds, gap and second gap, resume, offset==length, lost STORED re-ack, re-ack after
  forwarding, row without audio, same ID/different hash, hash failure then quarantine, ENOSPC,
  failed fsync never sends STORED, orphan-file adoption, GONE, invalid values, retention.
- `ForwarderTest` (17): headers, undated notes, 200/201/bad ack, 409 and other 4xx, 401 block,
  pin mismatch, network backoff and order, VPN return, Retry-After, battery gate, clock jump.
- `ReceiverTest` (6): paste parsing, real HTTPS server with a throwaway certificate (exact body,
  wrong pin sends no token, redirect not followed), Tailscale ranges.

`FramesTest` and `FakeGotchi` vectors can be handed to 24A for the §8 cross-test.

## Known gaps and risks

1. **Pixel background BLE** (spike R2): the Gotchi advertises for 30 s only. `autoConnect` scans
   at a low duty cycle, so connect reliability in Doze is unproven. The presence callbacks and
   `startObservingDevicePresence(String)` are deprecated APIs; check they still fire on the phone.
2. **Doze upload** (spike S2): battery exemption plus `setAndAllowWhileIdle`; retries can be
   about 9–10 min apart. Tailscale needs its own exemption, which the app can only show.
3. **No tests for `:app`**: GATT, service, Keystore, screens, boot restart are untested.
4. **Android's HTTPS stack differs** from the JDK one tested. On device, check pin mismatch and
   that the 60 s no-progress watchdog really cancels a stalled upload.
5. Crash cuts are simulated by building disk states, not by killing the process or cutting power.
6. Upload at 200 kbit/s and BLE throughput (R3) are unmeasured.
7. Signing: see README. A different signing key forces an uninstall, which loses queued notes.
8. Lint has not been run; `assembleRelease` is not set up for signing.

## Ambiguities and the reading chosen

Items 1–3 need agreement with 24A or the receiver owner.

1. §2.5 says "compare confirmation both displays", but no frame carries a value to compare. The
   app relies on the bonding passkey plus the Gotchi-side confirmation, and shows nothing of its
   own. The frozen 30 s silence timer also covers the wait for ENROLLED.
2. The setup-mode advertisement content is unspecified, so the enrolment picker lists all named
   BLE devices rather than filtering on the note service UUID.
3. §4.1 "matching `id` AND `note_id`" is read as both equal to `X-Note-Id`. **Check `receiver.py`:**
   if `id` means something else, notes retry forever (audio is kept, nothing is lost).
4. Rule 10 says `BYE(2)` for invalid values, but BYE is Gotchi→phone. The phone disconnects.
5. "2 MB" is read as 2,097,152 bytes.
6. "Phone <10 % defers forwarding" applies even while charging.
7. "Wakes without defeating backoff" vs "VPN reconnect counts": a new VPN network ends only a
   network-failure delay, never a server-requested or per-note one.
8. 3xx is not in the status list: retried, never followed.
9. The brief mentions a "manifest"; v3 has no such frame. Enumeration is READY, OFFER…, BYE.
10. The spec delivers the paste line by Taildrop file, the brief says paste: both are offered.
11. `recorded_at` ≤ 0 is treated as unknown.
12. Hash-quarantine markers are exempt from the 7-day part expiry until retry or new enrolment.

## Next steps

1. Sheldon: add CI running `./gradlew test assembleDebug` (JDK 17, Android SDK 36); fix any
   compile error it finds.
2. Yash: pick one signing machine, `adb install`, follow README setup.
3. Receiver: ship multi-token (R6) and confirm ambiguity 3 before pasting the configuration.
4. 24A: confirm ambiguities 1–2, then cross-test with shared vectors.
5. On device: R2 connect reliability, S2 Doze upload, reboot/unlock, Bluetooth and VPN toggles,
   sideload upgrade, the §8 acceptance run.
