# gta-sa-mcp

MCP server and in-process bridge that turn a live **GTA San Andreas 1.0 US** process into an unattended test harness for ASI plugins: build, load, inject input, run scenarios, inspect patches, capture frames, and hot-reload without touching the user's desktop.

- **85 tools** across 12 modules
- Headless by default: hidden window, muted audio, in-process input injection, no focus steal
- Protocol v2 over a per-process named pipe (`\\.\pipe\gtasa_mcp_<pid>`)
- Structured error codes, crash minidumps, and deterministic scenario runner
- Plugin test header with manifests, hit counters, assertions and unload export

References used for behavior and types: [`Dryxio/plugin-sdk-sa`](https://github.com/Dryxio/plugin-sdk-sa) (pinned below) and [`gta-reversed-modern`](https://github.com/gta-reversed/gta-reversed-modern). Behavior is always verified against the 1.0 US executable.

---

## Install

### 1. Requirements

- **GTA San Andreas 1.0 US** (Compact or Hoodlum exe)
- **ASI Loader** in the game folder — [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases)
- **[Bun](https://bun.sh) >= 1.0**
- Windows (the bridge is Win32-only)

### 2. Drop in the bridge

Copy `debug_bridge.asi` next to `gta_sa.exe`. The bridge stays dormant unless `mcp_debug.lock` exists in the game directory.

### 3. Get the server

```bash
git clone https://github.com/mbahArip/gta-sa-mcp.git
cd gta-sa-mcp
bun install
```

### 4. Find your game path

Resolution order: `--gamePath=` arg -> `GTASA_PATH` env -> Windows registry -> error. Multiple game instances can be targeted with `--pid=<pid>` or `GTASA_PID`; each game process serves a unique pipe named after its PID.

---

## Use with a coding agent

The server speaks stdio MCP.

### opencode / jcode (`~/.config/opencode/opencode.json`)

```json
{
  "mcp": {
    "gta-sa-mcp": {
      "type": "local",
      "enabled": true,
      "command": ["bun", "run", "C:/path/to/gta-sa-mcp/src/index.ts"],
      "environment": {
        "GTASA_PATH": "D:/Games/gta sa/GTA San Andreas"
      }
    }
  }
}
```

### First session

```text
game_launch      # headless by default: hidden, muted, input-isolated, no focus steal
game_status      # { running, pid, bridgeConnected, state }
game_state       # { scene: "in_game", ... }
```

`game_launch` creates `mcp_debug.lock` + `mcp_headless.lock`, launches `gta_sa.exe`, auto-skips the intro and waits for the pipe. Pass `headless: false` only when a visible, audible window is intentional. Server-spawned games are closed automatically after 15 minutes of MCP inactivity, when the server exits, or on startup if a stale sentinel is left behind with a dead bridge pipe.

### The one rule

**Gameplay commands only execute when `scene === "in_game"`.** Commands queue during loading/menu/pause/cutscene and expire after 15 s even if the game loop is not firing `gameProcessEvent`. `game_state` always answers immediately.

---

## Headless guarantees

Applied before the window appears; the run aborts if a required hook/patch cannot be installed.

| Risk | Behavior |
|---|---|
| Focus stealing | `ShowWindow`, `SetForegroundWindow` and `SetActiveWindow` hooks suppress activation for the game's own window; hidden window never enters Alt-Tab/taskbar |
| Unfocused pause | Verified 1.0 US byte patches make `IsForegroundApp()` return true and NOP the background sleep branch (`0x748A8D`) |
| Mouse | Hidden window; game never reads real mouse state; virtual pad overwrites `CPad::NewState` after `UpdatePads` |
| Cursor | `SetCursorPos` and `ClipCursor` hooks are no-ops in headless mode; the hidden window at `(-32000,-32000)` would otherwise yank the desktop cursor to a screen corner on every gameplay frame |
| Keyboard / plugin hotkeys | In-process `GetAsyncKeyState`, `GetKeyState`, `GetKeyboardState` hooks return only injected keys in headless mode; `key_tap` also posts window messages and updates `CPad::NewKeyState` |
| Gamepad | `pad_input` writes sticks/buttons into `CPad::NewState` for N frames |
| Sound | Music/effects master volumes forced to 0 (including after reload); radio auto-retune off |
| Crash dialogs | `SetErrorMode` suppresses critical/GPF/file-error dialogs; `SetUnhandledExceptionFilter` writes a minidump + JSON crash report |
| Screenshot | D3D9 back buffer captured in-process on the Present hook, including HUD; device-lost/reset handled |

Bridge patches are recorded and reported by `hook_inspect` / `conflict_check` with source addresses verified against the exe. Verification failure aborts headless launch instead of running with partial isolation.

---

## Tools

Full parameter docs: [`docs/COMMANDS.md`](docs/COMMANDS.md) (generated from `data/registry.json` and the tool index by `tools/gen-registry.ts`).

| Module | # | Tools |
|---|---|---|
| `game.ts` | 7 | `game_launch` `game_status` `game_state` `game_kill` `game_cheat` `key_tap` `screenshot` |
| `testing.ts` | 12 | `pad_input` `frame_capture` `save_load` `wait_until` `assert_state` `lifecycle_watch` `hook_inspect` `conflict_check` `call_function` `plugin_test_status` `crash_report` `run_tests` |
| `player.ts` | 11 | `player_get` `player_set` `player_teleport` `player_enter_vehicle` `player_give_weapon` `player_remove_weapon` `player_clear_weapons` `player_set_skin` `player_set_stat` `player_get_stat` `player_clear_wanted` |
| `vehicle.ts` | 10 | `vehicle_spawn` `vehicle_get` `vehicle_set` `vehicle_set_color` `vehicle_tune` `vehicle_pop_tire` `vehicle_set_door_state` `vehicle_teleport` `vehicle_fix` `vehicle_remove` |
| `ped.ts` | 9 | `ped_spawn` `ped_get` `ped_set` `ped_set_task` `ped_clear_tasks` `ped_give_weapon` `ped_teleport` `ped_resurrect` `ped_remove` |
| `world.ts` | 18 | time, weather, timescale, gravity, density, explosions, objects, pickups, fire, pool dump, radar blips |
| `camera.ts` | 7 | `camera_get` `camera_set_pos` `camera_point_at` `camera_restore` `camera_fade` `camera_shake` `camera_set_mode` |
| `audio.ts` | 2 | `audio_play_sound` `audio_set_radio` |
| `plugin.ts` | 4 | `plugin_load` `plugin_unload` `plugin_reload` `plugin_log_read` |
| `memory.ts` | 3 | `memory_read` `memory_write` `memory_nop` |
| `script.ts` | 1 | `script_call_opcode` — typed SCM inputs and typed output variables |
| `helper.ts` | 1 | `sdk_lookup` — generated enum/model registry |

Notes:

- `screenshot` / `frame_capture` return both MCP image content and the PNG path.
- `plugin_unload` / `plugin_reload` confirm the module is actually gone after `FreeLibrary`; if a reference count or callback keeps it loaded they fail with `MODULE_STILL_LOADED`.
- `script_call_opcode` rejects unknown argument types, bounds-checks its buffer, and returns outputs, e.g. `{ opcode: "0x01BD", outputs: ["int"] }`.
- `call_function` only accepts signatures verified against the 1.0 US exe and listed in the bridge registry; pass `list: true` to enumerate.
- `audio_set_radio` uses gta-reversed `eRadioID` (0=emergency, 1=Playback FM, ..., 13=OFF); weather and stat IDs come from `data/registry.json`.

---

## Plugin test harness

`sdk/gta_mcp_test.h` provides the plugin-side contract:

```cpp
#include <gta_mcp_test.h>

// After including declarations once, configure the manifest in one TU:
static const GtaMcpPatchEntry kPatches[] = {
    { 0x558E40, 5, "CStats::GetStatValue inline hook" },
};

#define GTA_MCP_TEST_IMPLEMENTATION
#define GTA_MCP_MANIFEST_NAME "myplugin.asi"
#define GTA_MCP_MANIFEST_PATCHES kPatches
#define GTA_MCP_MANIFEST_PATCH_COUNT 1
#include <gta_mcp_test.h>

// In the plugin ctor:
enum : unsigned int { HOOK_TICK = 0x4501 };
Events::gameProcessEvent.AddAfterAtId(HOOK_TICK, OnTick);
GTA_MCP_HIT("onTick");
GTA_MCP_ASSERT(condition, "failure message");
GTA_MCP_LOG("value=%d", value);
GTA_MCP_SET_UNLOAD([] {
    Events::gameProcessEvent.RemoveAfterById(HOOK_TICK);
    // restore every hook/patch here
});
```

Exports added by the header: `GtaMcpGetManifest`, `GtaMcpTestStatus`, `GtaMcpTestReset`, `GtaMcpUnload`. `plugin_test_status` returns the manifest, hit counters, assertion pass/fail log, and a log with an explicit truncation flag (old `GtaMcpDebugLog` / `GtaMcpDebugLen` is still supported, with negative lengths rejected).

See `examples/test_plugin/` for a complete plugin that hooks `CStats::GetStatValue`, reports hits, and restores bytes on unload.

### Recommended plugin workflow

```text
game_state
plugin_test_status({ pluginName: "myplugin.asi", reset: true })
plugin_load({ path: "mcp_plugins/myplugin.asi" })      # keep test plugins out of the top-level game folder
run_tests({ file: "plugin_test_plugin.json" })
hook_inspect({ address: 0x558E40 })
conflict_check({ addresses: [0x558E40] })
plugin_unload({ pluginName: "myplugin.asi" })
hook_inspect({ address: 0x558E40 })                     # restoredToOriginal should be true
```

Build test plugins to a subfolder (e.g. `mcp_plugins/`) so the ASI loader does not auto-load them at startup and inflate reference counts.

---

## Scenarios

Declarative scenarios live in `scenarios/*.json`. A scenario has optional `setup`, `steps` and `cleanup`; each step is one of:

`command`, `assert_state`, `wait_until`, `wait_frames`, `step_frames`, `screenshot`, `save_load`, `plugin_load`, `plugin_reload`, `plugin_unload`, `key_tap`, `pad_input`, `call_function`, `expect_error`.

`run_tests` runs one or more scenarios and returns per-step pass/fail logs, screenshot paths/image content, and the crash report/dump path if the game crashed. Cleanup always runs unless the process is gone.

Included scenarios: `smoke.json`, `plugin_test_plugin.json`, `save_load.json`, `edge_errors.json`, `edge_input_lifecycle.json`.

---

## Build the bridge and plugin SDK dependency

Needs **Visual Studio 2022+** with `v145` toolset and the Dryxio plugin-sdk fork, pinned to commit `b55e89b3`:

```bash
git clone https://github.com/Dryxio/plugin-sdk-sa ../plugin-sdk-sa
git -C ../plugin-sdk-sa checkout b55e89b3
```

```powershell
# sibling layout (default)
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32

# custom SDK location
$env:PLUGIN_SDK_ROOT = "C:\dev\plugin-sdk-sa"
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32

# example test plugin
msbuild examples/test_plugin/test_plugin.vcxproj /p:Configuration=Release /p:Platform=Win32
```

Output: `bridge/Release/debug_bridge.asi`. `Platform=Win32` is mandatory.

Bridge sources: `bridge/Main.cpp`, `bridge/Harness.inl`, `bridge/generated_registry.h`, `bridge/third_party/json.hpp` (nlohmann/json 3.11.3).

### Tests and CI

```bash
bun run typecheck
bun test
bun run gen-registry
```

CI runs the TypeScript typecheck and fake-bridge tests without the game (`.github/workflows/ci.yml`). The fake bridge implements the same v2 protocol and covers bad input, control characters, timeouts and disconnects.

### Debugging without the MCP layer

```bash
bun run tools/pipe-test.ts game_state
bun run tools/pipe-test.ts player_teleport x=2495 y=-1687 z=13
bun run tools/pipe-test.ts hook_inspect address=0x558E40 size=16
```

---

## Architecture

```text
agent -> stdio MCP -> src/index.ts -> \\.\pipe\gtasa_mcp_<pid> -> debug_bridge.asi -> GTA SA
```

- `src/pipe.ts` — protocol v2 client, structured `BridgeError`, pending-call cleanup, process watcher (`GAME_CRASHED`), 100 ms state cache
- `src/fake-bridge.ts` — in-process pipe server for CI
- `src/process.ts` — launch/detect/kill by PID, sentinel files, crash-report reader
- `src/registry.ts` + `data/registry.json` — single enum/ID source
- `src/tools/*.ts` — one file per domain
- `bridge/Main.cpp` — JSON/protocol, command handlers, pipe server, crash handler, headless patches
- `bridge/Harness.inl` — input hooks, mutation/lifecycle state, manifests, hook inspection, call registry, conditions
- `sdk/gta_mcp_test.h` — plugin-side manifest/test/unload header
- `scenarios/` — declarative test scenarios

**Threading.** Commands arrive on the pipe thread and are queued only while holding the queue mutex; handlers and `WriteFile` run without the mutex. `game_state` is answered on the pipe thread. Queue/watch/frame-wait expiry runs in the pipe thread so stale commands expire even in menus where `gameProcessEvent` does not fire. Responses are moved out under lock and written outside it.

**Protocol.**

```jsonc
// request
{"v":2,"id":1,"cmd":"vehicle_spawn","params":{"modelId":411}}
// success
{"v":2,"id":1,"ok":true,"data":{"handle":12}}
// failure
{"v":2,"id":1,"ok":false,"error":{"code":"BAD_HANDLE","message":"...","details":null}}
```

Error codes include `NOT_IN_GAME`, `BAD_ARGUMENT`, `BAD_HANDLE`, `TIMEOUT`, `GAME_CRASHED`, `GAME_FAULT`, `MODULE_NOT_LOADED`, `MODULE_STILL_LOADED`, `LOAD_FAILED`, `UNLOAD_FAILED`, `SAVE_INVALID`, `CAPTURE_FAILED`, `DEVICE_LOST`.

---

## Environment variables

| Variable | Default | Purpose |
|---|---|---|
| `GTASA_PATH` | (registry) | Game directory |
| `GTASA_PID` | (auto) | Target a specific `gta_sa.exe` process |
| `GTASA_HEADLESS` | `1` | Default for `game_launch`; `0` = visible/audible |
| `GTASA_PIPE_TIMEOUT` | `5000` | Pipe connect timeout (ms) |
| `GTASA_IDLE_KILL_MINUTES` | `15` | Close server-spawned game after idle minutes; `0` disables |
| `GTASA_AUTO_KILL` | `1` | Auto-close spawned game on idle, stale-orphan startup, and server exit; `0` disables |
| `PLUGIN_SDK_ROOT` | `../plugin-sdk-sa` | plugin-sdk location, build time only |

---

## Limits

This harness cannot prove a plugin is bug-free. Visual quality, feel, timing races, and other people's mod setups still need manual testing. Full isolation fallback: run the game in a VM or on a second PC.
