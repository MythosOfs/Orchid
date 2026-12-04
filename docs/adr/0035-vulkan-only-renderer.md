# 0035. Vulkan is the only renderer

Orchid renders through Vulkan; Null stays for headless runs and as an explicit choice. The OpenGL backend (GLSL, GLASM and SPIR-V on OpenGL) is removed together with its
shader backends, the GL-only host shaders, glad, the SDL GL window, the Qt GL widget and the
`ENABLE_OPENGL`/`HAS_OPENGL` switches.

## Why

The owner decided it in the 2026-12 cleanup audit. Testing, the gameplay gate and releases run
Vulkan; the GL backend got no coverage there, yet every change to shared video code had to keep
it compiling.

## Stored backend values

`renderer_backend` is stored as an integer (`backend` in `qt-config.ini` and in the per-game
ini files). The old enum was `OpenGL_GLSL=0, Vulkan=1, Null=2, OpenGL_GLASM=3, OpenGL_SPIRV=4`.
The new enum keeps the explicit values `Vulkan=1, Null=2`, so existing files keep their meaning:

| Stored | Loads as |
|---|---|
| 0, 3, 4 (OpenGL variants) | Vulkan |
| 1 | Vulkan |
| 2 | Null |
| anything else, empty or not a number | Vulkan (the default) |

`Setting::LoadString` matches the whole stored text against `"1"` and `"2"`
(`ParseStoredRendererBackend`) before any conversion, so `4294967298` (wraps to 2 as `u32`)
and `2junk` (`stoll` stops at the first non-digit) load as Vulkan, not Null. This holds for the
global value and for a per-game value (the per-game load writes the custom value through the
same path). Only `RendererBackend` takes this path; every other enum setting loads as before
(`stoll`, then clamped to the last enumerator).

`EnumMetadata<RendererBackend>::Index()` is 101 (`AudioEngine` uses 100) because a hand-written
enum cannot take the `__COUNTER__` index of the `ENUM` macro. The index is only a key into the
Qt translation map, so the graphics page looks it up with `contains` instead of comparing it
with the map's size.

`src/tests/common/renderer_backend_setting.cpp` loads 0 to 4 and invalid input (including
`4294967298`, `2junk` and `1junk`) through `LoadString`, globally and per game, and checks that
another enum setting still clamps.

## Broken Vulkan

Before OpenGL went, a failed Vulkan startup probe switched the stored backend to Null; with Null
as the only other backend that silently turns a driver problem into a black screen and can be
saved into the config. Now:

- The probe child (`CheckEnvVars`) returns its result as exit status: `Vulkan::CanCreateInstance`
  reports a missing loader or a loader without a usable driver as failure instead of a caught
  exception that exited 0.
- The main window warns once and leaves `renderer_backend` as the user set it.
- `LoadROM` refuses a game start with Vulkan selected while the probe failed and names the way
  out (fix the driver and restart, or pick Null). An explicit Null choice still starts.

`src/tests/video_core/vulkan_startup_probe.cpp` covers the missing loader and a loader pointed at
a nonexistent driver (`VK_DRIVER_FILES`).

## Removed with it

- The Qt language selector and `LoadTranslation`: the `:/languages` resources were no longer
  built into the binary, so the selector listed nothing and every load fell back to English.
  The `language` UI setting went with it.
- The `#else` (OpenGL) branches of the host shaders: glslangValidator `-V` always defines
  `VULKAN`. The generated SPIR-V headers are byte-identical before and after.

## Left as is

- `opengl_smaa.glsl` and `opengl_present_scaleforce.frag` keep their names: the Vulkan SMAA and
  ScaleForce shaders include them.
- The buffer cache's `IS_OPENGL` trait and the texture cache's `FRAMEBUFFER_BLITS` trait are
  now always false; removing their branches is a separate change.
