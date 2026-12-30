# gta-sa-mcp

MCP server and in-process bridge that turn a live **GTA San Andreas 1.0 US** process into an unattended test harness for ASI plugins: build, load, inject input, run scenarios, inspect patches, capture frames, and hot-reload without touching the user's desktop.

- **85 tools** across 12 modules — see [`docs/COMMANDS.md`](docs/COMMANDS.md)
- Headless by default: hidden window, muted audio, in-process input injection, no focus steal, cursor isolated
- Protocol v2 over a per-process named pipe (`\\.\pipe\gtasa_mcp_<pid>`)
- Structured error codes, crash minidumps, and deterministic scenario runner
- Plugin test header with manifests, hit counters, assertions and unload export

## Install

### 1. Requirements

- **GTA San Andreas 1.0 US** (Compact or Hoodlum exe)
- **ASI Loader** in the game folder — [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases)
- **[Bun](https://bun.sh) >= 1.0**
- Windows (the bridge is Win32-only)

### 2. Drop in the bridge

Download `debug_bridge.asi` from [Releases](https://github.com/mbahArip/gta-sa-mcp/releases) and copy it next to `gta_sa.exe` (or build it from source — see [`docs/BUILD.md`](docs/BUILD.md)). The bridge stays dormant unless `mcp_debug.lock` exists in the game directory.

### 3. Get the server

```bash
git clone https://github.com/mbahArip/gta-sa-mcp.git
cd gta-sa-mcp
bun install
```

### 4. Point it at your game

Resolution order: `--gamePath=` arg -> `GTASA_PATH` env -> Windows registry -> error. Multiple game instances can be targeted with `--pid=<pid>` or `GTASA_PID`; each game process serves a unique pipe named after its PID. See [Configuration](#configuration) for all environment variables.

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

`game_launch` creates `mcp_debug.lock` + `mcp_headless.lock`, launches `gta_sa.exe`, skips the intro and waits for the pipe. A spawned game starts as a fresh new game at the center of Grove Street instead of loading a save, with the story intro skipped and an unlocked sandbox state: all 43 weapons with full ammo, full health and armour, wanted cleared, all cities open, full progress display (187/187), max respect and $1,000,000. Mission and collectible progress stays at a fresh new game. Pass `headless: false` only when a visible, audible window is intentional. Server-spawned games are closed automatically after 15 minutes of MCP inactivity, when the server exits, or on startup if a stale sentinel is left behind with a dead bridge pipe.

### The one rule

**Gameplay commands only execute when `scene === "in_game"`.** Commands queue during loading/menu/pause/cutscene and expire after 15 s even if the game loop is not firing `gameProcessEvent`. `game_state` always answers immediately.

### Configuration

| Variable | Default | Purpose |
|---|---|---|
| `GTASA_PATH` | (registry) | Game directory |
| `GTASA_PID` | (auto) | Target a specific `gta_sa.exe` process |
| `GTASA_HEADLESS` | `1` | Default for `game_launch`; `0` = visible/audible |
| `GTASA_PIPE_TIMEOUT` | `5000` | Pipe connect timeout (ms) |
| `GTASA_IDLE_KILL_MINUTES` | `15` | Close server-spawned game after idle minutes; `0` disables |
| `GTASA_AUTO_KILL` | `1` | Auto-close spawned game on idle, stale-orphan startup, and server exit; `0` disables |

Build-time environment variables are listed in [`docs/BUILD.md`](docs/BUILD.md).

## Headless mode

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

## Testing plugins

The plugin-side contract lives in `sdk/gta_mcp_test.h` (manifest exports, hit counters, assertions, logs, safe unload). See [`docs/TESTING.md`](docs/TESTING.md) for the header contract, workflow and test scenarios.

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

## Build from source

```powershell
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32
```

See [`docs/BUILD.md`](docs/BUILD.md) for the pinned plugin-sdk fork, example plugin build, CI, pre-commit hook (`bun run setup`) and debugging tips.

## Docs

- [`docs/COMMANDS.md`](docs/COMMANDS.md) — all 85 tools, module index, usage notes, protocol and lookup tables (generated)
- [`docs/TESTING.md`](docs/TESTING.md) — plugin test header, workflow, test scenarios
- [`docs/BUILD.md`](docs/BUILD.md) — bridge build, tests/CI, pre-commit hook, pipe-test debugging
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — pipeline, modules, threading, protocol

## Limits

This harness cannot prove a plugin is bug-free. Visual quality, feel, timing races, and other people's mod setups still need manual testing. Full isolation fallback: run the game in a VM or on a second PC.

## Acknowledgments

- [Dryxio/plugin-sdk-sa](https://github.com/Dryxio/plugin-sdk-sa) — plugin SDK headers and libraries
- [gta-reversed-modern](https://github.com/gta-reversed/gta-reversed-modern) — behavior references and type definitions
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) — ASI loading
- [nlohmann/json](https://github.com/nlohmann/json) — JSON library for the bridge
