# CMake Options

- Android generally doesn't need to change anything; if you do, go to `src/android/app/build.gradle.kts`

## Platform options

- `YUZU_DOWNLOAD_ANDROID_VVL` (ON) Download validation layer binary for Android
- `YUZU_TZDB_PATH` (string) Path to a pre-downloaded timezone database (useful for nixOS and Gentoo)
- `YUZU_USE_BUNDLED_MOLTENVK` (ON, macOS only) Download bundled MoltenVK lib
- `YUZU_USE_BUNDLED_OPENSSL` (ON for MSVC, Android, Solaris, and OpenBSD) Download bundled OpenSSL build
- `YUZU_USE_BUNDLED_SDL3` (ON for MSVC) Download a prebuilt SDL3

- `YUZU_INSTALL_UDEV_RULES` (OFF) Install udev rules to enable hidraw access
  - Needed for gyroscopes
  - Only available on Linux

## Runtime and release options

These options control executables and build flavors.

- `YUZU_LEGACY` (OFF): Apply patches to improve compatibility on some older GPUs at the cost of performance
- `NIGHTLY_BUILD` (OFF): This is only used by CI. Do not use this unless you're making your own distribution and know what you're doing.
- `ENABLE_UPDATE_CHECKER` (OFF) Enable update checking functionality
  - `ORCHID_UPDATE_REPO` (MythosOfs/Orchid) GitHub repository whose releases the update checker and the news applet read
  - `ORCHID_BUILD_TAG` (empty) Release tag CI publishes this build under, `<channel>-build-<number>`. The update checker offers newer releases of the same channel; builds without a tag never report updates
  - `ORCHID_BUILD_PLATFORM` (empty) Platform suffix of this build's release file, such as `linux-x86_64-pgo`, so the updater downloads the same variant
- `YUZU_DISABLE_LLVM` (OFF) Do not attempt to link to the LLVM demangler
  - Really only useful for CI or distribution builds

- `ENABLE_OPENGL` (ON) Enable the OpenGL graphics backend
  - Unavailable on Windows/ARM64 and on Android
- `YUZU_USE_BUNDLED_QT` (ON for MSVC) Download bundled Qt binaries
  - Not recommended on Linux. For Windows and macOS, the provided build is statically linked.
- `YUZU_USE_QT_MULTIMEDIA` (OFF) Use QtMultimedia for camera support
