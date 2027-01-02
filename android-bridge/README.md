# CGOTCHI Bridge (Android)

Sideloaded app for one Pixel 10 Pro: receives CGOTCHI dictaphone notes over BLE, stores them,
and forwards them over Tailscale to the Mac receiver. Protocol: `docs/protocol-v3-frozen.md`.
Design, risks and open questions: `REPORT.md`.

Lives in `android-bridge/` inside the `ycs-mb/muse-gadget-sdk` repo (Yash, 2027-01-02);
run all commands from that directory. CI: `.github/workflows/android-bridge.yml`.
Note: `gradle/wrapper/gradle-wrapper.jar` is not committed (binary); CI installs Gradle
8.14.3 directly. For a local wrapper, run `gradle wrapper --gradle-version 8.14.3` once.

## Build

Needs JDK 17 and the Android SDK with platform 36 (`ANDROID_HOME` set, licences accepted).

    ./gradlew test              # unit tests (the logic is all in :core)
    ./gradlew assembleDebug     # app/build/outputs/apk/debug/app-debug.apk

`./gradlew :core:test --configure-on-demand` runs the tests with a JDK alone, no Android SDK.

## Sideload

On the phone: Settings → About → tap Build number 7 times, then enable USB debugging.

    adb install -r app/build/outputs/apk/debug/app-debug.apk

**Always build on the same machine (or keep one signing keystore).** A debug APK is signed with
that machine's `~/.android/debug.keystore`. An APK signed elsewhere, including a fresh CI runner,
will not install over the old one, and uninstalling deletes notes not yet on the Mac.

## First-time setup

Before turning forwarding on, the Mac receiver must accept a second token (spec §4.2).

1. Open the app → **Setup** → Grant permissions.
2. Allow the battery exemption. Set Tailscale's battery use to Unrestricted and turn on
   Always-on VPN for it.
3. Enrol: forget any old Gotchi pairing in Bluetooth settings, turn phone setup on at the Gotchi,
   tap **Enrol Gotchi**, pick it, enter the passkey it shows, confirm on the Gotchi within 30 s.
4. Receiver: on the Mac, write one line to a file, with the phone's **own** new token:

       printf '{"v":1,"url":"https://<mac-tailscale-name-or-ip>:8444","token":"%s","cert":"%s"}\n' \
         "$PHONE_TOKEN" "$(openssl x509 -in cert.pem -outform DER | base64 | tr -d '\n')" > cgotchi.json
       openssl x509 -in cert.pem -noout -fingerprint -sha256

   Send it by Taildrop, tap **Import Taildrop file** (or paste the line), check the fingerprint
   matches, save, and delete the file on the Mac. Never send it by chat or email.

Do not force-stop the app: nothing restarts it until you open it again.
