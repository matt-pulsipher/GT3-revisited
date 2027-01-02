#!/bin/bash
# From the engine root, ANDROID_SERIAL set to a test emulator:
# python3 tools/with_jobs.py bash tests/android/run.sh
set -eu
sdk=${ANDROID_HOME:?Set ANDROID_HOME to the Android SDK}
export PATH="$sdk/build-tools/35.0.0:$sdk/platform-tools:$PATH"
jar="$sdk/platforms/android-35/android.jar"
src=android/app/src/main/java/org/gt3revisited/gt3r
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
mkdir "$out/classes" "$out/dex"
# The provider's root picker resources are unused in the isolated test APK.
cat >"$out/R.java" <<'JAVA'
package org.gt3revisited.gt3r;
class R {
    static class string { static int app_name, documents_summary; }
    static class mipmap { static int ic_launcher; }
}
JAVA
javac --release 8 -cp "$jar" -d "$out/classes" "$out/R.java" "$src"/{DocumentTree,GT3DocumentsProvider}.java tests/android/DocumentTreeTest.java
d8 --lib "$jar" --min-api 26 --output "$out/dex" "$out"/classes/org/gt3revisited/gt3r/*.class
aapt2 link -o "$out/test.apk" -I "$jar" --manifest tests/android/AndroidManifest.xml
zip -qj "$out/test.apk" "$out/dex/classes.dex"
apksigner sign --ks "$HOME/.android/debug.keystore" --ks-pass pass:android "$out/test.apk"
adb install -r "$out/test.apk"
result=$(adb shell am instrument -w org.gt3revisited.saftestfixture/org.gt3revisited.gt3r.DocumentTreeTest)
echo "$result"
grep -q 'DocumentTree tests passed' <<<"$result"
