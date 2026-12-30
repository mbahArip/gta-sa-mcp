# gta-sa-mcp

MCP server and in-process bridge for testing GTA San Andreas 1.0 US ASI plugins from a coding agent. The agent can start the game headless, load and drive your plugin, inject input, read game state, capture frames and hot-reload the plugin in-process.

- 85 tools across 12 modules; see [`docs/COMMANDS.md`](docs/COMMANDS.md)
- Headless by default: hidden window, muted audio, injected input, no focus steal, isolated cursor
- Protocol v2 over a per-process named pipe (`\\.\pipe\gtasa_mcp_<pid>`)
- Structured error codes, crash dumps and a declarative scenario runner
- Plugin test header for manifests, hit counters, assertions, logs and safe unload

## Install

### Requirements

- GTA San Andreas 1.0 US (Compact or Hoodlum exe)
- An ASI Loader in the game folder, such as [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases)
- [Bun](https://bun.sh) 1.0 or newer
- Windows (the bridge is Win32-only)

### Drop in the bridge

Download `debug_bridge.asi` from [Releases](https://github.com/mbahArip/gta-sa-mcp/releases) and copy it next to `gta_sa.exe`. To build it instead, see [`docs/BUILD.md`](docs/BUILD.md). The bridge stays dormant unless `mcp_debug.lock` exists in the game directory.

### Get the server

```bash
git clone https://github.com/mbahArip/gta-sa-mcp.git
cd gta-sa-mcp
bun install
```

### Point it at your game

The server checks `--gamePath=`, then `GTASA_PATH`, then the Windows registry. To target a specific process, pass `--pid=<pid>` or set `GTASA_PID`; each game process serves its own pipe. All environment variables are listed under [Configuration](#configuration).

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

`game_launch` creates `mcp_debug.lock` and `mcp_headless.lock`, launches `gta_sa.exe`, skips the intro and waits for the pipe. A spawned game starts as a fresh new game at the center of Grove Street instead of loading a save, in an unlocked sandbox state: all 43 weapons with full ammo, full health and armour, wanted cleared, all cities open, full progress display (187/187), max respect and $1,000,000. Mission and collectible progress stays at a fresh new game. Pass `headless: false` when you want a visible, audible window. Server-spawned games close automatically after 15 minutes of MCP inactivity, when the server exits, and on startup if a stale sentinel is left behind with a dead bridge pipe.

### The one rule

Gameplay commands execute only when `scene === "in_game"`. Commands queue during loading, menus, pause and cutscenes, and expire after 15 seconds even if the game loop is not firing `gameProcessEvent`. `game_state` always answers immediately.

### Configuration

| Variable | Default | Purpose |
|---|---|---|
| `GTASA_PATH` | (registry) | Game directory |
| `GTASA_PID` | (auto) | Target a specific `gta_sa.exe` process |
| `GTASA_HEADLESS` | `1` | Default for `game_launch`; `0` = visible/audible |
| `GTASA_PIPE_TIMEOUT` | `5000` | Pipe connect timeout (ms) |
| `GTASA_IDLE_KILL_MINUTES` | `15` | Close server-spawned game after idle minutes; `0` disables |
| `GTASA_AUTO_KILL` | `1` | Auto-close spawned game on idle, stale-orphan startup, and server exit; `0` disables |

Build-time variables are listed in [`docs/BUILD.md`](docs/BUILD.md).

## Headless mode

The bridge applies these before the window appears. If a required hook or patch cannot be installed, headless launch aborts.

| Risk | Behavior |
|---|---|
| Focus stealing | `ShowWindow`, `SetForegroundWindow` and `SetActiveWindow` hooks suppress activation for the game window; the hidden window never enters Alt-Tab or the taskbar |
| Unfocused pause | Verified 1.0 US byte patches make `IsForegroundApp()` return true and NOP the background sleep branch (`0x748A8D`) |
| Mouse | Hidden window; the game never reads real mouse state; virtual pad input overwrites `CPad::NewState` after `UpdatePads` |
| Cursor | `SetCursorPos` and `ClipCursor` hooks are no-ops in headless mode; the hidden window at `(-32000,-32000)` would otherwise pull the desktop cursor to a screen corner on every gameplay frame |
| Keyboard and plugin hotkeys | `GetAsyncKeyState`, `GetKeyState` and `GetKeyboardState` hooks return only injected keys; `key_tap` also posts window messages and updates `CPad::NewKeyState` |
| Gamepad | `pad_input` writes sticks and buttons into `CPad::NewState` for N frames |
| Sound | Music and effects master volumes are forced to 0 (also after reload); radio auto-retune is off |
| Crash dialogs | `SetErrorMode` suppresses dialogs; `SetUnhandledExceptionFilter` writes a minidump and JSON crash report |
| Screenshot | D3D9 back buffer is captured in-process on the Present hook, including HUD; device loss and reset are handled |

Bridge patches are recorded and reported by `hook_inspect` and `conflict_check`, with source addresses verified against the exe.

## Testing plugins

The plugin-side contract lives in `sdk/gta_mcp_test.h`: manifest exports, hit counters, assertions, logs and safe unload. [`docs/TESTING.md`](docs/TESTING.md) covers the header contract, the hot-reload guide and test scenarios.

```text
game_state
plugin_load({ path: "mcp_plugins/myplugin.asi" })      # keep test plugins out of the top-level game folder
plugin_test_status({ pluginName: "myplugin.asi", reset: true })
run_tests({ file: "plugin_test_plugin.json" })
hook_inspect({ address: 0x558E40 })
conflict_check({ addresses: [0x558E40] })
plugin_unload({ pluginName: "myplugin.asi" })
hook_inspect({ address: 0x558E40 })                     # restoredToOriginal should be true
```

To iterate on a loaded plugin, rebuild it and call `plugin_reload` with the fresh build path. See [Hot reload](docs/TESTING.md#hot-reload) for the unload contract and failure modes.

## Build from source

```powershell
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32
```

See [`docs/BUILD.md`](docs/BUILD.md) for the pinned plugin-sdk fork, example plugin build, CI, pre-commit hook (`bun run setup`) and `pipe-test` debugging.

## Docs

- [`docs/COMMANDS.md`](docs/COMMANDS.md): all 85 tools, module index, usage notes, protocol and lookup tables (generated)
- [`docs/TESTING.md`](docs/TESTING.md): plugin test header, hot reload, workflow and test scenarios
- [`docs/BUILD.md`](docs/BUILD.md): bridge build, tests/CI, pre-commit hook, pipe-test debugging
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md): pipeline, modules, threading and protocol

## Limits

This harness cannot prove a plugin is bug-free. Visual quality, feel, timing races and other people's mod setups still need manual testing. For full isolation, run the game in a VM or on a second PC.

## Acknowledgments

- [Dryxio/plugin-sdk-sa](https://github.com/Dryxio/plugin-sdk-sa): plugin SDK headers and libraries
- [gta-reversed-modern](https://github.com/gta-reversed/gta-reversed-modern): behavior references and type definitions
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader): ASI loading
- [nlohmann/json](https://github.com/nlohmann/json): JSON library for the bridge
