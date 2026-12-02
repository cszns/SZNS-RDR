# SZNS RDR 0.1.0 preview r2 build guide

Use a fresh Linux or WSL extraction with Java 21, Gradle 8.14.3, Android SDK 36, stage NDK 28.2.13676358, CMake 3.22.1, Ninja, zsh, .NET SDK 10.0.115, Python 3 with fontTools, and the Linux compiler and configure prerequisites for CPython, including make, pkg-config, patch, Perl and C/C++. See android/environment.yml for the Python tools. Set ANDROID_SDK_ROOT and ANDROID_NDK_HOME. Keep both build directories outside the extraction. The expected .NET restore inputs and hashes are in release/dependencies/nativeaot-rebuild-restore.json.

From the source root, verify and prepare the ARM64 stage:

    (cd release/dependencies && sha256sum -c SHA256SUMS)
    export PGO_PROFILE="$PWD/release/dependencies/build-inputs/rdr.profdata"
    WORK=$(mktemp -d)
    NX_CPYTHON_RECIPE_NDK=27.3.13750724 bash release/rebuild-cpython-android.sh "$WORK/cpython" "$ANDROID_SDK_ROOT"
    export NX_CPYTHON_PREFIX="$WORK/cpython/stage-input/prefix"
    NATIVE="$WORK/native"
    mkdir -p "$NATIVE/dl" "$NATIVE/spvtools/src/external/spirv-headers"
    cp release/dependencies/sources/{capstone-5.0.7,lz4-4.4.5}.tar.gz "$NATIVE/dl/"
    tar --strip-components=1 -xf release/dependencies/sources/SPIRV-Tools-v2026.4.tar.gz -C "$NATIVE/spvtools/src"
    tar --strip-components=1 -xf release/dependencies/sources/SPIRV-Headers-1.4.363.0.tar.gz -C "$NATIVE/spvtools/src/external/spirv-headers"
    FORCED_BUILD_VERSION_DESCRIPTION=v2026.4-0-gef96ed7 zsh peanuts/scripts/ondevice-stage.sh "$NATIVE" all
    export PACK_STAGE="$NATIVE/stage"

The wrapper calls android/ondevice/build.sh, the Android NativeAOT translator build, the SPIRV-Tools Android build, the ZBIC build and dm/peanuts/pack_worker/build.sh. The source archive includes these scripts and their project code. Seeding the SPIR-V directories uses the archived stage revisions. The forced release description replaces the Git tag information absent from a source tarball. A previously generated build-version.inc in a reused build directory must be regenerated when the description changes. With NX_CPYTHON_PREFIX unset, the original stage path still retrieves the pinned official CPython Android archive. .NET and Gradle may retrieve their declared dependencies. The Gradle wrapper JAR is the build bootstrap. The Android build handles font generation and prewarming.

The frozen interpreter was published for API 24 using NDK 27.3.13750724 on macOS. Its publisher archive SHA-256 is 38bbe77d3167b5cd554e03b1021324926f09f3825202b065951dd7638e9c37e5. The helper builds the six archived BeeWare sources and feeds their packages to CPython's Android/android.py cache. Without the explicit recipe override above, the helper uses the archived recipe pins 27.1.12297006 and 27.2.12479018. The override selects r27d in the disposable recipe copies and preserves the pinned upstream component sources and patches. CPython itself uses its upstream r27d pin. The SQLite recipe uses the autoconf archive. The separate SQLite source tree supplies the editable sources and generation rules for the amalgamation.

The frozen translator identifies ILC 10.0.15-servicing.26529.108 at dotnet/dotnet revision 8e0f8ed2312954727f8919d7d1c2f78b483b4ee7. The archive includes the runtime subtree from that exact release revision. The complete upstream repository is available at the revision URL in the dependency manifest. Use RID linux-bionic-arm64 and the supplied NativeAOT project settings. The qualified rebuild used the pinned SDK, compiler, linker tasks and runtime packs as build inputs, and produced a byte-identical Android translator. The receipt records the observed rebuild. The original restore file remains unavailable.

From android/app:

    bash ./gradlew --no-daemon --no-build-cache \
      --max-workers=4 --console=plain clean apk \
      -PnxApp=peanuts \
      -PnxAppId=seasonsrdr \
      '-PnxLabel=SZNS RDR' \
      -PnxVersionCode=4 \
      -PnxVersion=0.1.0-preview \
      -PnxPublicPreview=true \
      -PnxGames=01007820196A6000 \
      -PnxPackEngine=native \
      -PnxPackStage="$PACK_STAGE" \
      -PnxRdrOnDevicePrep=true \
      -PnxRdrDesktopInputs=d79f08e3435e \
      -PnxRdrDesktopPairs=4f103b5158abd3d000c61a46e658485d4872acd5d91ac31b5434ecd98eeeac9a \
      -PnxRdrDesktopProfile=72c33c12a2e1052e7281d3e30b8ad7ff5068f45dbdf496743a1e3a11f53532e7 \
      -PnxRdrCandidateFingerprintSha256=82638d9410559f1b36cbef068f86302019f90d14f94e1c8ce613d6f7b12f77b5 \
      -PnxLsfg=true \
      -PnxRdrHotpathO3=true \
      -PnxRdrThinLto=true \
      -PnxRdrPgoMfs=false \
      -PnxRdrPgo="$PGO_PROFILE" \
      -PnxRelease=false \
      -PnxRdrDebuggable=false

The previous clean Android build used the qualified native stage and an offline dependency cache. It passed 61 Gradle tasks. The sanitized PGO profile was compared across 124 profiled compilation units, with eight inherited compiler diagnostics. For modified local APKs, use your own signing identity and Android signing tools. Android's upgrade rules depend on package and signer identity.
