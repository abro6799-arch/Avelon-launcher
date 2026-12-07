# mcport native libraries (armeabi-v7a / arm64-v8a)

Clean-room source for `libmcport.so`, written from the Java declarations in
`source/sources` (not copied from the original binary).

| File | Provides |
|------|----------|
| `src/gl.cpp` | `org.lwjgl.opengl.GL11`, `GLU`, `NativeStats`: fixed-function GL on GLES2 (matrix stacks, GL_QUADS, 2 lights, fog, alpha test, display lists) |
| `src/display.cpp` | `mcport.NativeDisplay`: EGL context, window surface attach/release, pbuffer |
| `src/audio.cpp` | `org.lwjgl.openal.AL`, `AL10`: OpenAL calls |

The exported JNI symbols match the original arm64 library one for one (89 symbols).

## Build

Needs the Android NDK (r25+), CMake and Ninja.

    export ANDROID_NDK_HOME=/path/to/ndk
    ./build-android.sh armeabi-v7a          # 32-bit
    ./build-android.sh armeabi-v7a arm64-v8a

Output goes to `source/resources/lib/<abi>/` (`libmcport.so`, `libopenal.so`).
`libopenal.so` is built from OpenAL Soft, fetched by CMake on first configure. To
use your own copy instead:

    CMAKE_EXTRA="-DOPENAL_PREBUILT_DIR=/path/with/include+libopenal.so" ./build-android.sh armeabi-v7a

Then rebuild the APK from `source/` (apktool) and sign it.

## Known gaps

- Not yet run on a device: this was only syntax-checked. Expect to debug rendering first.
- Lighting handles GL_LIGHT0 and GL_LIGHT1 only (all the game uses). `glShadeModel` is a no-op.
- Texture matrix is applied, but there is no `glTexGen`.

## Building on a phone (Termux)

    pkg install git cmake ninja zip unzip
    # Get an aarch64 Android NDK for Termux, e.g. the "termux-ndk" project
    # (github.com/lzhiyong/termux-ndk, see its Releases page), and unzip it.
    export ANDROID_NDK_HOME=$HOME/android-ndk-rXX
    ./build-android.sh armeabi-v7a

## Adding the 32-bit libs to an existing APK (no apktool needed)

`source/` is a decompiled export, not an apktool project, so patch the APK itself:

    cp original.apk btg32.apk
    zip -d btg32.apk 'META-INF/*'                    # drop the old signature
    mkdir -p stage/lib/armeabi-v7a
    cp source/resources/lib/armeabi-v7a/*.so stage/lib/armeabi-v7a/
    (cd stage && zip -r ../btg32.apk lib/armeabi-v7a)
    zipalign -p 4 btg32.apk btg32-aligned.apk        # if zipalign is installed
    apksigner sign --ks my.keystore btg32-aligned.apk
