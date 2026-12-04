# Building Orchid

## Android

Android has a completely different build process than other platforms. See its [dedicated page](build/Android.md).

## Windows and macOS

> [!WARNING]
> On MSYS2, to use Qt Creator you are recommended to *also* install Qt from the online installer, ensuring to select the "MinGW" version.

On Windows:

- It's recommended to install **[Ninja](https://ninja-build.org/)**
- You must load **Visual C++ development environment**, this can be done by running our convenience script:
  - `tools/windows/load-msvc-env.ps1` (for PowerShell 5+)
  - `tools/windows/load-msvc-env.sh` (for MSYS2, Git Bash, etc)

- MSYS2: `MSYS Makefiles`
- MSVC: `Ninja` (preferred) or `Visual Studio 17 2022`
- macOS: `Ninja` (preferred) or `Xcode`

MSVC debug builds:

- If you're building with CCache, you will need to add the environment variable `CL` with the `/FS` flag ([Reference](https://learn.microsoft.com/pt-br/cpp/build/reference/fs-force-synchronous-pdb-writes?view=msvc-170))

If you are on Windows and prefer to use Clang:

```sh
cmake -S . -B build -G "<GENERATOR>" -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl
```

### Visual Studio with clang-cl

<details>
1. Install `"x64 Native Tools Command Prompt"` for VS from the installer and also install `cmake-gui`.
2. Open `"x64 Native Tools Command Prompt"` and type `cmake-gui`.
3. Click configure choose ninja generator > specify native compilers.
4. Put `"C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/Llvm/x64/bin/clang-cl.exe"` as your C/C++ compiler path.
5. Open `Visual studio > Open project` or Solution > Change to search for the CMake project file (`CMakeList.txt`) file on the cloned directory, and then build.
</details>

## Caveats

Many platforms have quirks, bugs, and other fun stuff that may cause issues when building OR running. See the [Caveats page](Caveats.md) before continuing.

Executable paths vary by platform.

- `build/bin/orchid.exe` for Windows,
- `build/bin/orchid.app/Contents/MacOS/orchid` for macOS.

## GitHub-hosted builds

Release jobs already use Ninja, persistent compiler caches and explicit GUI/CLI
targets without unit tests or room servers. They retain Release and PGO compiler
settings; the local development script's `-O2 -g1` configuration is not used here.
Normal Linux releases use mold for linking; Linux and MinGW PGO builds retain LLD.
The ccache jobs hash compiler contents instead of installation timestamps and use
the checkout as their base directory. The next run may need to repopulate cache
entries after this configuration change.

Each platform's build step reports elapsed build seconds and fresh compiler-cache
statistics in the Actions job summary. Those times exclude dependency installation,
cache transfer and packaging. Measure on the hosted runners before claiming a CI speedup.

The `release-binaries` workflow uses standard GitHub-hosted runners:

- `ubuntu-24.04` produces Linux x86-64 AppImages, with and without PGO. These require glibc 2.39 or newer.
- `macos-15` produces an Apple Silicon app for macOS 15 or newer. The zip contains `orchid.app`, including the CLI at `Contents/MacOS/eden-cli`.
- `windows-2022` produces Windows x86-64 builds, with and without PGO.

Builds run only when started by hand; pushes and pull requests do not trigger them. To build a branch, select **Actions > release-binaries > Run workflow** and choose the branch. Clear **Publish the binaries as a GitHub release** to upload artifacts without publishing a release. Manual runs require the workflow to exist on the repository's default branch. Workflow artifacts expire after seven days.

Start releases from `main`. Actions caches belong to the branch that saved them, so a release from another branch warms only that branch's compiler cache, and the next release from `main` compiles from a colder one. The `cache-keepalive` workflow uses `main`'s compiler caches twice a week so GitHub does not delete them after seven idle days.

The macOS package bundles Qt, its plugins, MoltenVK, and linked non-system libraries. Packaging checks the extracted archive for ARM64 binaries, bundled dependencies, valid signatures, JIT entitlements, frontend startup, and MoltenVK loading. To package a local macOS build with the same checks:

```sh
QT_ROOT_DIR=/path/to/Qt/6.8.3/macos sh tools/macos/package.sh build orchid-macos-arm64.zip
```

macOS builds are ad-hoc signed, not Developer ID signed or notarized. Gatekeeper may require approval in **System Settings > Privacy & Security**. They use Dynarmic's ARM64 JIT. NCE is only available on Linux and Android ARM64. These build and startup checks do not verify game compatibility or Vulkan rendering. See the [macOS caveat](Caveats.md#macos).
