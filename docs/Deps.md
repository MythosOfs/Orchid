# Dependencies

* On Windows, we support:
  * **[MSVC](https://visualstudio.microsoft.com/downloads/)** (default)
    * It's STRONGLY RECOMMENDED to use the **Community** option and **Visual Studio 2022**
    * You need to install: **[Desktop development with C++](https://learn.microsoft.com/en-us/cpp/build/vscpp-step-0-installation?view=msvc-170)**
  * **[clang-cl](https://learn.microsoft.com/en-us/cpp/build/clang-support-msbuild?view=msvc-180)**
    * You need to install: **C++ Clang tools for Windows**
  * **[MSYS2](https://www.msys2.org)**
* On macOS, this is Apple Clang
  * This can be installed with `xcode-select --install`

* On Windows, you must install the **[Vulkan SDK](https://vulkan.lunarg.com/sdk/home#windows)** as well
  * *A convenience script to install the latest SDK is provided in:*
    * `tools/windows/install-vulkan-sdk.ps1` (for PowerShell 5+)
    * `tools/windows/install-vulkan-sdk.sh` (for Git Bash, etc)

* MSVC/clang-cl users on Windows must install through the official [Qt](https://www.qt.io/download-qt-installer-oss) installer
* MSYS2 can also install Qt 6 via the package manager


* If you're using clang-cl and want to still use MSVC
  * Check the option to add "C++ clang compiler for Windows" on Visual Studio installer and uncheck "x64/x86 build tool for MSVC" while selecting "C++ desktop developement tools" and change Visual Studio to 2026, from 2022.
  * At qt creator section generator tab change Visual Studio 17 2022 to 2026.
  * Finally, to use clang-cl: `cmake -S . -B build -G "Visual Studio 17 2026" -T ClangCL`

If you are on **Windows** and building with **MSVC** or **clang-cl**, you may go [back home](Build.md) and continue.

</details>
<details>
<summary>macOS</summary>

Install dependencies from **[Homebrew](https://brew.sh/)**

```sh
brew install autoconf automake boost ffmpeg fmt glslang hidapi libtool libusb lz4 ninja nlohmann-json openssl pkg-config qt@6 sdl3 speexdsp zlib zstd cmake Catch2 molten-vk vulkan-loader spirv-tools vulkan-utility-libraries
```

If you are compiling on Intel Mac, or are using a Rosetta Homebrew installation, you must replace all references of `/opt/homebrew` with `/usr/local`.

To run with MoltenVK, install additional dependencies:

```sh
brew install molten-vk
```

[Caveats](./Caveats.md#macos).

</details>
<details>
<summary>FreeBSD</summary>

As root run:
```sh
pkg install devel/cmake devel/sdl3 devel/boost-libs devel/catch2 devel/libfmt devel/nlohmann-json devel/ninja devel/nasm devel/autoconf devel/pkgconf devel/qt6-base devel/simpleini net/enet multimedia/ffnvcodec-headers multimedia/ffmpeg audio/opus archivers/liblz4 lang/gcc12 graphics/glslang graphics/vulkan-utility-libraries graphics/spirv-tools www/cpp-httplib graphics/vulkan-utility-libraries graphics/vulkan-headers graphics/spirv-headers quazip-qt6
```

If using FreeBSD 12 or prior, use `devel/pkg-config` instead.

[Caveats](./Caveats.md#freebsd).

</details>
<details>
<summary>NetBSD</summary>

For NetBSD +10.1:

```sh
pkgin install git cmake boost fmtlib SDL3 catch2 libjwt spirv-headers spirv-tools ffmpeg7 libva nlohmann-json jq libopus qt6-qtbase qt6-qtmultimedia qt6-qttools cpp-httplib lz4 vulkan-headers nasm autoconf enet pkg-config libusb1 libcxx
```

[Caveats](./Caveats.md#netbsd).

</details>
<details>
<summary>OpenBSD</summary>

```sh
pkg_add -u
pkg_add cmake nasm git boost unzip--iconv autoconf-2.72p0 bash ffmpeg glslang gmake qt6 jq fmt nlohmann-json enet boost vulkan-utility-libraries vulkan-headers spirv-headers spirv-tools catch2 sdl3 libusb1-1.0.29 quazip-qt6
```

[Caveats](./Caveats.md#openbsd).

</details>
<details>
<summary>DragonFlyBSD</summary>

```sh
pkg install gcc14 git cmake unzip nasm autoconf bash pkgconf ffmpeg glslang gmake jq nlohmann-json enet spirv-tools sdl3 vulkan-utility-libraries vulkan-headers catch2 libfmt openssl liblz4 boost-libs cpp-httplib qt6-base quazip-qt6 libva-vdpau-driver libva-utils libva-intel-driver
```

[Caveats](./Caveats.md#dragonflybsd).

</details>
<details>
<summary>OpenIndiana</summary>

```sh
sudo pkg install git cmake qt6 boost glslang libzip library/lz4 libusb-1 nlohmann-json openssl opus sdl3 zlib compress/zstd unzip pkg-config nasm autoconf mesa library/libdrm header-drm developer/fmt
```

[Caveats](./Caveats.md#openindiana).

</details>
<details>
<summary>OmniOS</summary>

```sh
sudo pkgin install git cmake autoconf build-essential libusb-1 nasm gcc13
```

[Caveats](./Caveats.md#omnios).

</details>
<details>
<summary>MSYS2</summary>

* Open the `MSYS2 MinGW 64-bit` shell (`mingw64.exe`)
* Download and install all dependencies:

```sh
BASE="git make autoconf libtool automake-wrapper jq patch"
MINGW="qt6-base qt6-tools qt6-translations qt6-svg cmake toolchain clang python-pip openssl vulkan-memory-allocator vulkan-devel glslang boost fmt lz4 nlohmann-json zlib zstd enet opus libusb openssl SDL3"
# Either x86_64 or clang-aarch64 (Windows on ARM)
packages="$BASE"
for pkg in $MINGW; do
    packages="$packages mingw-w64-x86_64-$pkg"
    #packages="$packages mingw-w64-clang-aarch64-$pkg"
done
pacman -Syuu --needed --noconfirm $packages
```

* Notes:
  * Using `qt6-static` is possible as well, provided you build with `-DYUZU_STATIC_BUILD=ON`.
  * Other environments are entirely untested, but should theoretically work provided you install all the necessary packages.
  * GCC is proven to work better with the MinGW environment. On ARM, only Clang is available through the CLANGARM64 environment, so use that until a GNU ARM environment is available.
  * Add `qt-creator` to the `MINGW` variable to install Qt Creator. You can then create a Start Menu shortcut to the MinGW Qt Creator by running `powershell "\$s=(New-Object -COM WScript.Shell).CreateShortcut('C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs\\Qt Creator.lnk');\$s.TargetPath='C:\\msys64\\mingw64\\bin\\qtcreator.exe';\$s.Save()"` in Git Bash or MSYS2.
* Add MinGW binaries to the PATH if they aren't already:
  * `echo 'PATH=/mingw64/bin:$PATH' >> ~/.bashrc`
  * or `echo 'PATH=/mingw64/bin:$PATH' >> ~/.zshrc`

[Caveats](./Caveats.md#msys2).

</details>
<details>
<summary>HaikuOS</summary>

```sh
pkgman install git cmake patch libfmt_devel nlohmann_json lz4_devel opus_devel boost1.90_devel vulkan_devel qt6_base_devel qt6_declarative_devel libsdl3_devel ffmpeg7_devel libx11_devel enet_devel catch2_devel quazip1_qt5_devel qt6_5compat_devel glslang qt6_devel cubeb_devel simpleini quazip_qt6_devel
```

[Caveats](./Caveats.md#haikuos).

</details>
<details>
<summary>RedoxOS</summary>

```sh
sudo pkg update
sudo pkg install git cmake ffmpeg6 zlib llvm18
```

RedoxOS currently does not support SDL3. You will have to compile it yourself and pray.

[Caveats](./Caveats.md#redoxos).

</details>
