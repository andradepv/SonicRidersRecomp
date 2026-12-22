# Input layer (`sr_input`, milestone M2)

SDL3 gamepads + keyboard, translated to what the game expects from a PS2 DualShock 2 through
PADMAN/libpad. Code: `src/input/`, tests: `tests/input/`.

```
            hardware                     platform layer (thin)              core (pure C++, unit-tested)
 Xbox/PS/Switch/8BitDo/generic ──► SdlGamepadBackend  ─┐ IGamepadBackend
 (SDL3: XInput, RawInput, WGI,      (sdl_gamepad_backend.cpp)│
  HIDAPI, DirectInput)                                  ├──► InputSystem ──► PadState P1..P4 ──► writePadmanStatus()
 keyboard ───────────────────────► Win32KeyboardSource ─┘    │  SlotAssigner (sticky P1..P4)        (32-byte scePadRead block)
                                    (win32_keyboard.cpp)      │  Profile/translate (remap+calibration)
                                    IKeyboardSource           │  rumble (act align/direct -> SDL)
                                                              └─ InputConfig <-> input.json
```

| File | Purpose |
|---|---|
| `pad_state.h/.cpp` | `Ps2Button` (bit order), `PadState`, `writePadmanStatus()`, `toSceButtons()` |
| `calibration.h/.cpp` | radial inner/outer deadzone, linear/exponent curve, invert, trigger deadzone, byte conversion |
| `bindings.h/.cpp`, `key_table.inc` | `InputSource` (gamepad button / axis half / trigger / key), `Profile`, `defaultProfile()`, `translate()` |
| `slots.h/.cpp` | `SlotAssigner`: first press claims a slot, sticky re-attach by GUID[/serial] |
| `device.h/.cpp` | `DeviceInfo`, controller-type detection, glyph style, `IGamepadBackend`, `IKeyboardSource` |
| `rumble.h/.cpp` | `scePadSetActAlign`/`scePadSetActDirect` decoding, intensity scaling |
| `json.h/.cpp` | small strict JSON reader/writer (no external dependency) |
| `config.h/.cpp` | `InputConfig` <-> `input.json`, atomic save, default path |
| `input_system.h/.cpp` | ties it together; `update()`, `pollPad(player)`, rumble, slot/device queries, events |
| `sdl_gamepad_backend.h/.cpp` | the only SDL-including file |
| `win32_keyboard.h/.cpp` | Windows keyboard source (absent on other platforms) |
| `tools/sr_input_test.cpp` | interactive console tool |

Targets: `sr_input_core` (no SDL; what the tests link), `sr_input` (core + SDL3 + Win32 keyboard),
`sr_input_test` (tool), `sr_input_tests` (unit tests, registered with `add_test`).

## Building

The module builds inside the root project (root `CMakeLists.txt` adds `src/input` when it exists)
or on its own:

```powershell
cmake -S src/input -B build/input-standalone -G Ninja   # from a VS x64 dev shell
cmake --build build/input-standalone
ctest --test-dir build/input-standalone --output-on-failure
build/input-standalone/sr_input_test.exe
```

CMake options: `SR_INPUT_BUILD_TESTS` (ON), `SR_INPUT_BUILD_TOOL` (ON), `SR_SDL3_GIT_TAG`
(`release-3.4.22`). There is no XInput fallback option: SDL3 already drives XInput/WGI/RawInput
itself, so no separate XInput path is implemented.

### SDL3 configuration
SDL3 is fetched with `FetchContent` (`libsdl-org/SDL`, tag `release-3.4.22`, shallow clone) and
built as a static library. If another module already created an `SDL3::SDL3-static` target it is
reused instead. Enabled: joystick/gamepad, haptic, HIDAPI (events are always part of SDL).
Disabled: audio, video, render, GPU, camera, power, sensor, dialog, tray, OpenGL/GLES/Vulkan.
`SDL_VIDEO=OFF` works on Windows: SDL's Windows joystick code uses its own helper window
(`src/core/windows`), not the video subsystem. Verified here by building with `SDL_VIDEO_DISABLED`
and enumerating a real pad (a "shanwan G711" PS3-style clone, detected as DualShock 3) with
`sr_input_test`; hot-plug and rumble use the same joystick code but were not exercised on hardware. The
consequence is that SDL cannot provide keyboard input (that needs an SDL window), hence the
separate Win32 keyboard source.

At runtime only `SDL_INIT_GAMEPAD` (+ `SDL_INIT_HAPTIC` for the rumble fallback) is initialised.
Gamepad/joystick events are disabled (`SDL_SetGamepadEventsEnabled(false)`) and devices are polled
with `SDL_UpdateGamepads()` from `InputSystem::update()`, so the module never consumes or fills an
SDL event queue and never pumps the Win32 message queue of the thread that owns the raylib window.
Hints set: `SDL_JOYSTICK_THREAD=1` (Windows device notifications/raw input on SDL's own thread, no
hot-plug stalls on ours), `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS` (from config), `SDL_NO_SIGNAL_HANDLERS=1`.

### gamecontrollerdb.txt
Mappings for pads SDL does not know are loaded at start-up with `SDL_AddGamepadMappingsFromFile`
from every path in `SdlGamepadBackend::Options::mappingFiles` that exists (missing files are
skipped silently, unreadable ones become a warning in `report()`). `sr_input_test` looks for
`config/gamecontrollerdb.txt` in the working directory and next to the executable, or takes
`--db <file>`. SDL also honours the `SDL_GAMECONTROLLERCONFIG_FILE` environment variable by itself.

The community database is **not** downloaded or committed. Users get it from
<https://github.com/mdqinc/SDL_GameControllerDB> (`gamecontrollerdb.txt`) and drop it into
`config/`. `sr_input_test` lists joysticks that have no mapping, with the GUID to look up.

## PS2 pad data (what PADMAN returns)

`writePadmanStatus(state, mode, buf, 32)` produces the `scePadRead` block:

| Byte | Content |
|---|---|
| 0 | `0x00` (transfer OK) |
| 1 | mode: `0x41` digital, `0x73` analog, `0x79` DualShock 2 pressure mode |
| 2 | buttons low byte, active-low |
| 3 | buttons high byte, active-low |
| 4, 5 | right stick X, Y |
| 6, 7 | left stick X, Y |
| 8..19 | pressure: Right, Left, Up, Down, Triangle, Circle, Cross, Square, L1, R1, L2, R2 |

Button word = little-endian u16 of bytes 2..3, **0 = pressed** (ps2sdk `PAD_*` order, identical to
`kPadBtn*` in PS2Recomp's `Pad.cpp`):

| bit | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| | Select | L3 | R3 | Start | Up | Right | Down | Left | L2 | R2 | L1 | R1 | Triangle | Circle | Cross | Square |

Sony's SDK headers (`SCE_PADLup = 1<<12`, `SCE_PADRdown = 1<<6`, `SCE_PADstart = 1<<11` ...) read the
same two bytes as `0xffff ^ ((data[2] << 8) | data[3])`; `toSceButtons()` performs that conversion
(useful when matching disassembly of the game's pad code).

Sticks: `0x00` = left/up, `0x80` = centre, `0xFF` = right/down (`axisToByte`: -1 -> 0, 0 -> 128,
+1 -> 255). SDL's +Y is down, same as the PS2, so no flip is applied unless `invertY` is set.
Pressure: digital sources give `0xFF`; analog sources (triggers, stick halves) give
`round(value * 255)` (at least 1 while the button counts as pressed); released = 0. In digital
mode the stick bytes are written centred so a consumer that reads them anyway never sees a full
up-left deflection.

## Mapping (default profile)

Gamepad bindings are positional (South = bottom face button on every brand):

| PS2 | Gamepad | Keyboard |
|---|---|---|
| Cross | South (Xbox A / PS Cross / Nintendo B) | X, Space |
| Circle | East | C |
| Square | West | Z |
| Triangle | North | V |
| L1 / R1 | Left / right shoulder | Q / E |
| L2 / R2 | Left / right trigger (analog -> pressure) | 1 / 3 |
| L3 / R3 | Stick clicks | Left Ctrl / Right Ctrl |
| Start / Select | Start / Back | Enter / Right Shift, Backspace |
| D-pad | D-pad | Arrow keys |
| Left stick | Left stick | W A S D |
| Right stick | Right stick | I J K L |

Keyboard keys are positional too (named after the US layout): letters, digits and punctuation are
translated from their scancode to the active layout's virtual key, so WASD stays under the same
fingers on AZERTY/QWERTZ.

Every PS2 button holds a list of sources; any of them presses it (the strongest analog value
becomes the pressure). Sources are gamepad buttons (`pad:south`, `pad:dpup`, `pad:misc1`,
`pad:leftpaddle1` ...), stick halves (`pad:leftx+`, `pad:righty-` ...), triggers
(`pad:lefttrigger`, `pad:righttrigger`) and keys (`key:space`, `key:lshift`, `key:kp_8` ...; the full
list is `key_table.inc`). Each stick has a physical source (`left`, `right`, `none`) plus optional
up/down/left/right source lists; when any of those is active it replaces the physical stick for
that frame (keyboard steering, d-pad-as-stick).

## Calibration

Per stick (`StickCalibration`): `innerDeadzone` (radial, default 0.15), `outerDeadzone` (radial
magnitude that already counts as full deflection, default 0.95), `curve` `linear`/`exponent` with
`exponent` (default 2), `invertX`, `invertY`. Math: `m = |(x,y)|`; `m <= inner` -> centre; else
`t = clamp((m - inner) / (outer - inner), 0, 1)`, `t = t^exponent` for the exponent curve,
output = direction * t. Radial (not per-axis) so diagonals keep their angle.

Per trigger (`TriggerCalibration`): `deadzone` (default 0.05, rescaled out) and `threshold`
(default 0.30 of the calibrated value) at which the digital L2/R2 bit is set; stick halves used as
buttons use the profile-wide `axisButtonThreshold` (0.5). Out-of-range values are clamped
(`sanitized()`).

## Player slots (P1..P4)

* Every SDL gamepad is opened when it appears; the keyboard is a pseudo-device with identity
  `keyboard` and can hold a slot like any pad, simultaneously with gamepads.
* A device gets a slot on its first press (rising edge of any button or a trigger past its
  threshold; stick motion never claims, so drifting sticks cannot steal P1; for the keyboard only
  keys bound in the profile count). The press is delivered to the game in the same frame.
  It takes the lowest free slot, or if none is free the lowest slot whose device is disconnected.
* Unplugging keeps the slot reserved for that device's identity (SDL GUID, plus `/serial` when the
  driver reports a serial). Re-plugging the same pad re-attaches it immediately, no press needed.
  Two identical pads without serials are interchangeable (first free reservation wins).
* `InputConfig::slotDevice` persists the reservations, so the same pad is P1 after a restart.
* `assign(player, device)` (swap semantics) and `release(player)` exist for a future settings UI.
* `drainEvents()` reports connect/disconnect/claim/re-attach for an on-screen notification.

## Controller type and glyphs

`classify()` uses SDL's gamepad type plus vendor/product ids: Xbox 360, Xbox One, Xbox Series
(Microsoft PIDs `0x0B12`, `0x0B13`, Elite 2 `0x0B00/0x0B05/0x0B22`, or "Series" in the name),
DualShock 3, DualShock 4, DualSense, Switch Pro, Joy-Con (left/right/pair), GameCube, Steam,
8BitDo (vendor `0x2DC8` or the name, checked first because 8BitDo pads impersonate other types),
otherwise Generic. `glyphStyleFor()`: Xbox/Steam -> `Xbox`, PlayStation pads -> `PlayStation`,
Nintendo + 8BitDo -> `Nintendo`, generic -> `PS2Classic`, keyboard -> `Keyboard`.
`InputConfig::glyphOverride` (`auto` by default) forces one style for every slot;
`InputSystem::glyphStyle(player)` returns the resolved style. Note: 8BitDo pads in XInput mode
report Microsoft's ids and are detected as Xbox 360.

## Rumble

A DualShock 2 has a small on/off motor and a large motor with speed 0..255. Games call
`scePadSetActAlign(port, slot, align[6])` (byte i of the actuator data drives actuator `align[i]`:
0 = small, 1 = large, 0xFF = none; usual value `{0, 1, 0xFF...}`) and then
`scePadSetActDirect(port, slot, act[6])`. `InputSystem::setActAlign`/`setActDirect` mirror that;
`setMotors(player, {small, large})` is the decoded form. Translation: large -> SDL low-frequency
motor `large * 257 * intensity`; small on -> high-frequency motor `65535 * intensity`. The small
motor counts as on when bit 0 of its byte is set (libpad documents 0 = stop, 1 = run).
`RumbleSettings{enabled, intensity}` is global (input.json `rumble`).

The setters only record the command (cheap, safe from the EE thread); the next `update()` sends
it, on change, with a 500 ms duration and refreshes it every 200 ms while active, so the motors stop
on their own if the game or the polling stops. `stopAllRumble()` clears and stops immediately. Pads without SDL rumble support fall back to
`SDL_Haptic` simple rumble (single strength = max of both motors) when the device exposes it;
otherwise `lastRumbleResult(player)` is `Unsupported` (also for the keyboard) and that device is not
asked again. Switching a slot to another device or releasing it stops the old device.

## input.json

Path is chosen by the caller; `defaultConfigPath()` gives `%APPDATA%\SonicRidersRecomp\input.json`
(Windows). `saveConfig` writes `input.json.tmp` and renames it over the old file. `loadConfig` is
strict: malformed JSON, unknown source names, wrong types, duplicate profile names or a newer
`version` fail with a message naming the key, and leave the config untouched. Missing keys keep
their defaults (a profile that lists only `cross` keeps the default bindings for everything else;
an empty list unbinds). `sr_input_test --write-config out.json` writes the defaults as a template.

```json
{
  "version": 1,
  "rumble": { "enabled": true, "intensity": 1 },
  "glyphStyle": "auto",
  "allowBackgroundInput": true,
  "slots": [
    { "profile": "default", "device": "030000005e0400008e02000000007200" },
    { "profile": "default", "device": "keyboard" },
    { "profile": "default", "device": "" },
    { "profile": "default", "device": "" }
  ],
  "profiles": [
    {
      "name": "default",
      "buttons": {
        "select": ["pad:back", "key:rshift", "key:backspace"],
        "cross": ["pad:south", "key:x", "key:space"],
        "l2": ["pad:lefttrigger", "key:1"],
        "...": []
      },
      "leftStick": {
        "source": "left", "innerDeadzone": 0.15, "outerDeadzone": 0.95,
        "curve": "linear", "exponent": 2, "invertX": false, "invertY": false,
        "up": ["key:w"], "down": ["key:s"], "left": ["key:a"], "right": ["key:d"]
      },
      "rightStick": { "source": "right", "up": ["key:i"], "down": ["key:k"], "left": ["key:j"], "right": ["key:l"] },
      "leftTrigger": { "deadzone": 0.05, "threshold": 0.3 },
      "rightTrigger": { "deadzone": 0.05, "threshold": 0.3 },
      "axisButtonThreshold": 0.5
    }
  ]
}
```
(`"..."` stands for the remaining buttons; the real file lists all 16.)

## Threading

`update()` is the only method that touches hardware (SDL polling, hot-plug device opens, rumble
output). Call it from one place: the host frame loop, or `startPolling(period)` which runs it on an
internal thread (default every 4 ms) until `stopPolling()`/destruction. `pollPad()`,
`lastRumbleResult()` and the rumble setters use separate small locks and never wait for an
`update()` in progress, so a slow device open during hot-plug (some HIDAPI pads handshake for tens
of milliseconds inside `SDL_UpdateGamepads`) cannot stall the emulated EE thread. Slot/config
queries (`slotInfo`, `devices`, `config`, `assign`...) share the main lock with `update()`.

## Integration with PS2Recomp's pad path

### How the game gets pad data today
1. Game code calls libpad `scePadRead(port, slot, data)`. In the current generated output for
   SLUS_213.31 (CRC32 `0x0E2997B9`) that is the wrapper `sub_0010F078` at guest `0x0010F078`, which
   calls `ps2_stubs::scePadRead` (`ps2xRuntime/src/lib/Kernel/Stubs/Pad.cpp`). Callers reach the
   wrapper through `runtime->dispatchGuestBranch()`, i.e. through `g_ps2RecompiledFunctionTable`.
2. `scePadRead` -> `readPadPortData(port, slot, runtime, data)`:
   * only ports 0..1, slot 0 exist (`kPadPortCount = 2`, `kPadSlotCount = 1`; `scePadGetSlotMax`
     returns 1), and the port must have been opened with `scePadPortOpen`;
   * if the test hook `setPadOverrideState()` is active, its single global state is used;
   * otherwise `runtime->padBackend().readState(port, slot, buf, 32)` is called. If it returns true,
     **only bytes 2..7** (buttons, RX, RY, LX, LY) are taken from it; if it returns false, Pad.cpp
     reads raylib directly (`applyGamepadState`: first raylib gamepad; `applyKeyboardState`);
   * `fillPadStatus()` then builds the 32 bytes itself: mode byte from its own state
     (`scePadSetMainMode`: 0x41/0x73), pressure bytes synthesised as 0xFF/0x00 from the button bits
     (only after `scePadEnterPressMode`, masked by `scePadSetButtonInfo`).
3. `PSPadBackend` (`ps2xRuntime/include/runtime/ps2_pad.h`) is a **concrete, non-virtual class**
   with one method `bool readState(int port, int slot, uint8_t *data, size_t size)`. `PS2Runtime`
   holds it **by value** (`PSPadBackend m_padBackend;`, accessor `padBackend()`), so there is no
   setter, interface, callback or registry to plug a different backend into at runtime. Its only
   implementation (`src/lib/ps2_pad.cpp`) is raylib-based: it ignores `port`/`slot`, reads raylib
   gamepad 0 (or the keyboard when no gamepad is present) and always returns true, so both PS2
   ports see the same pad and the raylib fallback inside Pad.cpp never runs.

**Conclusion: the runtime has no runtime injection point for pad input.** The ways in without
editing the submodule:

### Recommended: link-time replacement of `PSPadBackend::readState`
`ps2_runtime` is a static library and `ps2_pad.cpp.obj` defines exactly one external symbol,
`?readState@PSPadBackend@@QEAA_NHHPEAE_K@Z` (checked with `dumpbin /symbols` on
`build/debug/.../ps2_pad.cpp.obj`). If an object file linked directly into `SonicRidersRecomp`
defines `PSPadBackend::readState`, the linker resolves Pad.cpp's reference to it and never pulls
`ps2_pad.cpp.obj` out of `ps2_runtime.lib`. `src/overrides/*.cpp` is already globbed into the
executable, so the hook is a new file there (plus `sr_input` in the executable's link libraries):

```cpp
// src/overrides/pad_input.cpp  (integration step, not part of this module)
#include "runtime/ps2_pad.h"
#include "input/input_system.h"
#include "input/sdl_gamepad_backend.h"
#include "input/win32_keyboard.h"

// Created at boot by main.cpp: SdlGamepadBackend + Win32KeyboardSource + InputSystem,
// setConfig(loadConfig(defaultConfigPath())), then g_input->startPolling().
namespace { sr::input::InputSystem *g_input = nullptr; }

bool PSPadBackend::readState(int port, int slot, uint8_t *data, size_t size)
{
    if (!data || size < 32 || !g_input)
        return false;
    const int player = port;                  // slot is always 0 today (no multitap, see below)
    const sr::input::PadState s = g_input->pollPad(player);
    sr::input::writePadmanStatus(s, sr::input::PadMode::Analog, data, size);
    return true;                              // also when s.connected == false: neutral pad,
}                                             // otherwise Pad.cpp falls back to raylib gamepad 0
```
Caveat: the root link uses `/FORCE:MULTIPLE` (raylib/WinAPI `CloseWindow` clash). If a future
PS2Recomp adds another symbol to `ps2_pad.cpp`, that object would be pulled in and the duplicate
`readState` would be accepted silently instead of failing the link (the executable's own object
comes first, so it would still win). Log once from the replacement at start-up so a regression is
visible.

### Rumble: replace the guest functions through the game override
`scePadSetActAlign` and `scePadSetActDirect` in Pad.cpp only return 1 and drop the data
(`sceVibSetActParam` for libpad2 likewise). Because callers dispatch through
`g_ps2RecompiledFunctionTable`, `PS2Runtime::replaceFunction()` (what `bindAddressHandler` uses)
redirects them. In `applySonicRidersUsa()` (`src/overrides/sonic_riders_slus21331.cpp`):

```cpp
// Guest addresses from the current generated output (sub_0010F7D0 / sub_0010F708 call these stubs).
rt.replaceFunction(0x0010F7D0u, &srPadSetActAlign);  // scePadSetActAlign(port, slot, align*)
rt.replaceFunction(0x0010F708u, &srPadSetActDirect); // scePadSetActDirect(port, slot, act*)

void srPadSetActDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
{
    const int port = static_cast<int>(getRegU32(ctx, 4));          // a0
    const uint8_t *act = getMemPtr(rdram, getRegU32(ctx, 6));       // a2 -> 6 bytes
    if (act && port >= 0 && port < 2)
        g_input->setActDirect(port, act);
    ctx->pc = getRegU32(ctx, 31);                                    // return like the wrapper
    setReturnS32(ctx, 1);
}
```
(`getRegU32`/`setReturnS32` are in `ps2_runtime.h`, `getMemPtr` in `runtime/ps2_memory.h`.) The
addresses must be re-checked whenever `generated/` is regenerated; ideally they come from
`config/symbols.csv` once the Ghidra pass names them.

### Not suitable
* `ps2_stubs::setPadOverrideState()` (public test hook in `ps2_call_list.h`): one global state for
  every port, no pressure, meant for tests.
* Replacing `scePadRead` itself through `replaceFunction`: possible, but the port state it needs
  (open/mode/press-mode/button mask) lives in an anonymous namespace in Pad.cpp, so it would have to
  re-implement libpad's port state machine. Only worth it for the multitap work below.

### Runtime deviations to know about (cannot be fixed from `readState`)
* Pressure byte order in `fillPadStatus()`: bytes 16..19 are written L1, **L2, R1**, R2; PADMAN /
  ps2sdk order is L1, R1, L2, R2 (what `writePadmanStatus` produces).
* Pressure mode still reports mode byte 0x73 (a DualShock 2 reports 0x79) and pressures are
  synthesised from the button bits, so the analog trigger pressure computed here is dropped.
* No multitap: two ports x one slot, no `sceMtap*` functions identified in the generated output
  (MTAPMAN.IRX is on the disc). P3/P4 are produced by this module but unreachable by the game until
  multitap is emulated (upstream change, or overrides for `scePadPortOpen/Read/GetSlotMax` and the
  `sceMtap*` calls at their addresses). Needed for M7 4-player split screen.

## sr_input_test

```
sr_input_test [--db gamecontrollerdb.txt]... [--config input.json] [--rumble] [--write-config out.json]
```
Lists devices (id, name, type, VID/PID, rumble capability, slot) and unmapped joysticks, then
prints P1..P4 live: active-low word, Sony-view word, sticks, L2/R2/Cross pressure, held buttons,
glyph style and rumble status. Press a button to join; keyboard keys count while the console
window is focused. `--rumble`: hold L1+R1, then L2 drives the small motor and R2 the large motor.
Esc or Ctrl+C quits (motors are stopped on exit).

## Open issues
* Integration into `SonicRidersRecomp` (link `sr_input`, add the `readState` replacement and the
  rumble overrides, create the `InputSystem` in `main.cpp`, load/save `input.json`) is a separate
  step: it touches root files outside this module.
* Keyboard input exists only on Windows (Win32 polling); SDL keyboard needs an SDL-owned window,
  which only arrives with the M3 Vulkan/SDL window. Numpad digits need NumLock on.
* Settings UI: done (src/ui/menu.cpp over src/input/edit.h); not yet tried with a physical gamepad.
* Gyro/touchpad/adaptive triggers are not used (SDL sensor subsystem is compiled out).
