# Android build

Requirements: Android SDK with NDK 27.0.12077973 (the version `app/build.gradle`
pins) and CMake 3.22.1 or later (install both from the SDK Manager), and
**JDK 17 or 21**. The Gradle wrapper (8.12) does not run on JDK 24 or later.
The APK runs on Android 7.0 (API 24) and later.

```bash
android/fetch-sdl.sh
```
```bash
cd android && ./gradlew assembleDebug
```

The APK is written to `app/build/outputs/apk/debug/`. Install it with
`adb install -r app/build/outputs/apk/debug/app-debug.apk`.

`fetch-sdl.sh` checks out SDL3 into `android/third_party/SDL`. That single
checkout supplies both SDL's Java glue (`org.libsdl.app`) and the native
library, so the two always match. The engine's root `CMakeLists.txt` builds
`libmain.so`, which `GT3Activity` loads.

Both the phone and Quest builds apply `sdl-vulkan-compute-sampling.patch` so
Vulkan synchronizes texture sampling in compute shaders. Gradle supplies SDL
directly to CMake, so `fetch-sdl.sh` applies the patch even for an existing checkout.

The phone and tablet build also applies `sdl-pipeline-cache.patch`. The Vulkan
device keeps the pipelines it builds in the user data folder
(`vulkan_pipelines.cache`), so later starts skip building them again. A file
from another GPU or driver version is not used.

The APK carries the license, the third-party notices and the licenses for the fonts, glslang and SPIRV-Cross under
`assets/licenses/` (`copyNotices` in `app/build.gradle`).

## Using it

1. Copy your GT3 `.iso` or `.chd` to the device (or keep it on an SD card or USB drive). Create the CHD from the ISO with `chdman createdvd`.
2. Launch the app and tap **Open disc image**. Android's file picker
   opens and the app reads the image through the Storage Access Framework, so
   no storage permission is needed.
3. Bluetooth and USB controllers (DualSense, Xbox, Switch Pro, 8BitDo and
   others) work immediately. The phone's accelerometer is available as the
   `tilt` binding source for steering.

In the Revisited launcher, tap a row to open it. Swipe a list and tap once
to stop it, or drag a slider sideways to adjust its value. In **Car database**,
the list and details scroll separately. Choose **Index** for two columns of
cars. Android Back returns to the previous page.

The game's own menus use the on-screen D-pad and buttons. Racing adds steering
buttons (or drag or tilt), pedals and shift buttons. These controls hide when
a controller is used. See [Touch controls](../docs/INPUT.md#touch-controls-phones-and-tablets).
**Settings → Rumble & FFB → Phone vibration** (off by default) sends player 1's
rumble to the device's own motor while the controls in use have none (touch,
or a controller without rumble).

For a physical keyboard, leave **Controller** on **Auto** and **Keyboard** on.
You can remap keys under **Settings → Controls → Player 1 menu buttons** even
if **Keyboard only** isn't listed. The modern race layout has separate
[driving keys](../docs/INPUT.md#race-controls).

Phones and tablets start with dynamic resolution on and 2× MSAA
(**Settings → Display**).

**Settings → Display → Frame rate target** defaults to **60 fps**. The 90 and 120 fps targets
appear when the display offers matching modes at its current resolution. **Unlimited** requests
the fastest mode. **Thermal control** defaults to **Automatic**, which limits Unlimited to
that mode's refresh rate. As the phone warms up, Automatic can lower high targets in steps down
to 60 fps. It tries faster rates again as the phone cools. The 30 and 60 fps targets stay fixed.
Choose **Off** with **Unlimited** and VSync off to run uncapped.

The performance benchmark, Film replays and video export keep their own timing.
`gt3r.log` lists the available steps and records each change.

Tested on the Pixel emulators (API 36, arm64): Vulkan renderer, boot →
opening movie → title → Arcade → Time Trial → driving with touch controls
and tilt, back button, home and resume (the race pauses), rotation,
and the system file picker. On real devices: menus and races on a Galaxy A15
5G (the low-end baseline) and other Android devices. Status and testing tips:
[docs/dev/PLATFORMS.md](../docs/dev/PLATFORMS.md).

To test the disc picker, cancel once, then pick an image and check that it opens again on
the next launch. To test process recovery, leave Files in front, run
`adb shell am kill org.gt3revisited.gt3r` and check that
`adb shell pidof org.gt3revisited.gt3r` returns nothing. Choose an image in Files.
The new process should log `Disc picker returned an image` once. A text file named
`Test.iso` should show a disc error and let you choose again.

## Meta Quest (VR)

The same game as an immersive VR app for Meta Quest headsets: menus on a virtual
screen, races in stereo from the driver's seat. It needs SDL's development branch
(SDL_GPU's OpenXR support):

```bash
android/fetch-sdl.sh --xr
```
```bash
cd android && ./gradlew assembleDebug -Pquest
```
```bash
adb install -r app/build/outputs/apk/debug/app-quest-debug.apk
```

The headset must be in developer mode. Releases carry it signed as
`gt3r-quest.apk` (`./gradlew assembleRelease -Pquest` with the release key below).
Players copy their disc image into the headset's Download folder and pick it with
**Open disc image** (the system file picker opens over the game). Details, controls
and testing tips: [docs/dev/VR.md](../docs/dev/VR.md).

## Release signing

Release APKs are signed with the project's own key, so every release can
update an installed copy. Create it once with `android/make-release-key.sh`
(the certificate names the project, not a person), keep the `.jks` and its
password in a password manager, and add two GitHub Actions secrets:

```bash
base64 -i gt3r-release.jks | gh secret set ANDROID_KEYSTORE_BASE64
```
```bash
gh secret set ANDROID_KEYSTORE_PASSWORD
```

Tagged builds (`v*`) then run `assembleRelease` with it. Locally, set
`GT3R_KEYSTORE` (path) and `GT3R_KEYSTORE_PASSWORD` before
`./gradlew assembleRelease`; without them the release APK is unsigned.
Debug builds keep using the local debug key.
