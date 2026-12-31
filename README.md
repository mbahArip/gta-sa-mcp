# gta-sa-mcp

MCP server and in-process bridge for testing GTA San Andreas 1.0 US ASI plugins from a coding agent. The agent can start the game headless, load and drive your plugin, inject input, read game state, capture frames and hot-reload the plugin in-process.

- 90 tools across 13 modules; see [`docs/COMMANDS.md`](docs/COMMANDS.md)
- Headless by default: hidden window, muted audio, injected input, no focus steal, isolated cursor
- Screenshots, full-frame video recording (`video_start`/`video_stop`) and test artifacts grouped per session under `_debug/<mod>/<timestamp>/`
- Protocol v2 over a per-process named pipe (`\\.\pipe\gtasa_mcp_<pid>`)
- Structured error codes, crash dumps and a declarative scenario runner
- Plugin test header for manifests, hit counters, assertions, logs and safe unload

## Install

### Requirements

- GTA San Andreas 1.0 US (Compact or Hoodlum exe)
- An ASI Loader in the game folder, such as [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases)
- [Bun](https://bun.sh) 1.0 or newer
- Windows (the bridge is Win32-only)
- Optional: [ffmpeg](https://ffmpeg.org) to encode MP4 clips. Without it you can let the missing-ffmpeg prompt install it via winget, save GIF clips, or skip the clip; see [Captures, clips and test artifacts](#captures-clips-and-test-artifacts)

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
| `GTASA_FFMPEG` | (auto) | Path to the `ffmpeg` executable for MP4 clips; falls back to `ffmpeg` on PATH, `tools/ffmpeg.exe`, `<game_path>/ffmpeg.exe`, then the WinGet install location |
| `GTASA_WINGET` | (winget) | Override the `winget` executable used by the missing-ffmpeg install prompt |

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
| Video | `video_start` writes every presented frame as JPEG q95 on the same Present hook; `video_stop` finalizes it as MP4 or GIF |

Bridge patches are recorded and reported by `hook_inspect` and `conflict_check`, with source addresses verified against the exe.

## Captures, clips and test artifacts

Each session writes into `<game_path>/_debug/<mod_name>/<session_timestamp>/`:

```text
capture/shot-0001.png              screenshots (numbered, optional label suffix)
clip/clip-0001.mp4 or .gif         finalized recordings
clip/temp/frame-000001.jpg         temporary JPEG q95 frames while recording
summary.md                         session summary and run_tests results
verbose.log                        server events and bridge log since session start
```

`mod_name` comes from `session_start`, `plugin_load`, `plugin_reload` or `run_tests({ modName })`; otherwise it is `adhoc`. The newest 5 sessions per mod are kept, older ones are pruned.

- `screenshot` and `frame_capture` save into `capture/` and return the PNG image plus its path.
- `video_start` records every presented frame as JPEG q95 into `clip/temp/`, capped by `maxFrames` (default 3600, about 60 seconds at 60 fps). Encoding runs inside the render loop, so the game's frame rate can drop while a recording is active; clips use the measured capture rate so playback speed stays real-time.
- `video_stop({ format })` finalizes the recording:
  - `auto` (default) or `mp4` encodes every frame to H.264 with ffmpeg.
  - `gif` builds an animated GIF from every 5th frame (every 10th above 600 frames) at the game's native resolution, with an adaptive 256-colour palette built from the clip's frames (median cut) and a built-in encoder.
  - `skip` deletes the temporary frames.
  - After a successful encode (non-empty output) or skip, `clip/temp/` is removed. If encoding fails, the frames stay for a retry.
- When ffmpeg is missing, `video_stop` prompts the user through MCP elicitation to choose: install ffmpeg via winget (then verifies it and encodes the MP4), fall back to an animated GIF, or skip and delete the temporary frames. Clients without elicitation support receive `FFMPEG_NOT_FOUND` with `askUser`, `install: "winget install --id Gyan.FFmpeg -e"` and `options: ["install", "gif", "skip"]`, so the agent can ask the same question, then run the winget install and retry `video_stop({ format: "mp4" })`, or call `video_stop({ format: "gif" | "skip" })`.
- `run_tests` creates the session folder, writes `summary.md` (pass/fail per scenario and step, capture and clip counts) and `verbose.log`, and returns the session paths. The `record` and `stop_record` scenario steps bracket a clip automatically.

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

- [`docs/COMMANDS.md`](docs/COMMANDS.md): all 90 tools, module index, usage notes, protocol and lookup tables (generated)
- [`docs/TESTING.md`](docs/TESTING.md): plugin test header, hot reload, session artifacts, workflow and test scenarios
- [`docs/BUILD.md`](docs/BUILD.md): bridge build, tests/CI, pre-commit hook, pipe-test debugging
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md): pipeline, modules, threading and protocol

## Limits

This harness cannot prove a plugin is bug-free. Visual quality, feel, timing races and other people's mod setups still need manual testing. For full isolation, run the game in a VM or on a second PC.

## Acknowledgments

- [Dryxio/plugin-sdk-sa](https://github.com/Dryxio/plugin-sdk-sa): plugin SDK headers and libraries
- [gta-reversed-modern](https://github.com/gta-reversed/gta-reversed-modern): behavior references and type definitions
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader): ASI loading
- [nlohmann/json](https://github.com/nlohmann/json): JSON library for the bridge
