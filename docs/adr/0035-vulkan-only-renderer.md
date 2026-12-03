# 0035. Vulkan is the only renderer

Orchid renders through Vulkan; Null stays for headless runs and as the fallback when Vulkan is
broken. The OpenGL backend (GLSL, GLASM and SPIR-V on OpenGL) is removed together with its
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

`Setting::LoadString` loads an enum value only if it is one of the enum's canonical values and
otherwise loads the setting's default. This holds for the global value and for a per-game
value (the per-game load writes the custom value through the same path). It applies to every
enum setting: before, a stored value above the last enumerator was clamped to the last one;
now it loads as that setting's default. In-range values of the contiguous enums are unchanged.

`EnumMetadata<RendererBackend>::Index()` is 101 (`AudioEngine` uses 100) because a hand-written
enum cannot take the `__COUNTER__` index of the `ENUM` macro. The index is only a key into the
Qt translation map, so the graphics page looks it up with `contains` instead of comparing it
with the map's size.

`src/tests/common/renderer_backend_setting.cpp` loads 0 to 4 and invalid input through
`LoadString`, globally and per game.

## Left as is

- `opengl_smaa.glsl` and `opengl_present_scaleforce.frag` keep their names: the Vulkan SMAA and
  ScaleForce shaders include them.
- The buffer cache's `IS_OPENGL` trait and the texture cache's `FRAMEBUFFER_BLITS` trait are
  now always false; removing their branches is a separate change.
