# Testing Plugins

`sdk/gta_mcp_test.h` is the plugin-side contract for manifests, hit counters, assertions, logs and safe hot-unload. [`examples/test_plugin/`](../examples/test_plugin/) is a complete working plugin that hooks `CStats::GetStatValue`, reports hits and restores the original bytes on unload.

## Plugin test header

Include the header once for declarations, then define the manifest and implementation in one translation unit:

```cpp
#include <gta_mcp_test.h>

static const GtaMcpPatchEntry kPatches[] = {
    { 0x558E40, 5, "CStats::GetStatValue inline hook" },
};

#define GTA_MCP_TEST_IMPLEMENTATION
#define GTA_MCP_MANIFEST_NAME "myplugin.asi"
#define GTA_MCP_MANIFEST_PATCHES kPatches
#define GTA_MCP_MANIFEST_PATCH_COUNT 1
#include <gta_mcp_test.h>

// In the plugin constructor:
enum : unsigned int { HOOK_TICK = 0x4501 };
Events::gameProcessEvent.AddAfterAtId(HOOK_TICK, OnTick);
GTA_MCP_HIT("onTick");
GTA_MCP_ASSERT(condition, "failure message");
GTA_MCP_LOG("value=%d", value);
GTA_MCP_SET_UNLOAD([] {
    Events::gameProcessEvent.RemoveAfterById(HOOK_TICK);
    // restore every hook and patch here
});
```

The header exports `GtaMcpGetManifest`, `GtaMcpTestStatus`, `GtaMcpTestReset` and `GtaMcpUnload`. `plugin_test_status` returns the manifest, hit counters, assertion results and a log with an explicit truncation flag. The old `GtaMcpDebugLog` / `GtaMcpDebugLen` pair is still read by `plugin_log_read`; negative lengths are rejected.

## Recommended workflow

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

Build test plugins into a subfolder such as `mcp_plugins/` so the ASI loader does not auto-load them at startup and hold extra references to the module.

Artifacts from a run go to `<game_path>/_debug/<mod_name>/<session_timestamp>/`: `plugin_load` and `plugin_reload` set `mod_name` from the plugin filename, so a typical plugin test lands under `_debug/myplugin/`. See [Session artifacts and video capture](#session-artifacts-and-video-capture).

## Hot reload

`plugin_reload` swaps a loaded plugin for a fresh build without restarting GTA SA. It unloads the old module, verifies the module is gone from memory, then loads the new file:

1. The bridge calls the module's unload export: `GtaMcpUnload` (from the test header), or `PluginUnload` / `OnUnload` if the first is missing.
2. It calls `FreeLibrary` and checks `GetModuleHandleA(moduleName)` after a short wait.
3. If the module is still mapped, it fails with `MODULE_STILL_LOADED` and does not load the replacement. On success it loads the new path with `LoadLibraryA`.

Load, unload and reload requests are queued on the pipe thread and run on the game thread from `drawingEvent`, not during `gameProcessEvent`. This avoids mutating plugin-sdk event lists while they are being iterated. `debug_bridge.asi` itself cannot be unloaded or reloaded; the bridge returns `BAD_ARGUMENT`.

### Make a plugin hot-reloadable

1. Include `sdk/gta_mcp_test.h` with `GTA_MCP_TEST_IMPLEMENTATION` in one translation unit so the module exports `GtaMcpUnload`.
2. Register every event with an explicit ID (`AddAfterAtId`) and remove it in the unload callback (`RemoveAfterById`).
3. Restore every byte patch and free every trampoline or allocation in the unload callback. `examples/test_plugin/Main.cpp` shows a manual inline-hook install and restore.
4. Stop and join any threads, close handles, release device resources and undo WndProc subclasses before returning from the unload callback.
5. Call `GTA_MCP_SET_UNLOAD` with the cleanup lambda, or export `GtaMcpUnload` yourself.
6. Build to a path that is not currently loaded. For example, load the plugin from `mcp_plugins/myplugin.asi` and rebuild the project's `Release/myplugin.asi`, or call `plugin_unload` before rebuilding the loaded file. Windows keeps a loaded DLL locked for writing.

### Reload loop

1. Edit the plugin and build a fresh `.asi`.
2. Call `plugin_reload({ pluginName: "myplugin.asi", path: "mcp_plugins/myplugin.asi" })`. `path` defaults to `pluginName`; relative paths resolve from the game directory.
3. Verify the reload with `plugin_test_status({ pluginName: "myplugin.asi", reset: true })`, `hook_inspect`, `conflict_check`, or a `frame_capture`.

To unload and load in separate steps, use `plugin_unload` then `plugin_load`.

### When reload fails

- **`MODULE_STILL_LOADED`**: `FreeLibrary` ran but the module stayed mapped. An event registration, callback, thread, WndProc subclass or other reference is still alive. Check the unload callback ran (`plugin_test_status` log or `debug_bridge.log`), remove the remaining reference, then try again. The replacement is not loaded while the old module is mapped.
- **`UNLOAD_FAILED`**: the unload export raised an exception. Fix the cleanup path and relaunch the game; the old module may be partially torn down.
- **`LOAD_FAILED`**: `LoadLibraryA` failed. Check the path, make sure the build is Win32 (`Platform=Win32`), and confirm the file was not locked by the previous build step.
- **Crash during unload or load**: hot reload cannot recover a dead process. Read `crash_report` for the faulting module and address, fix the cleanup, and relaunch the game.

## Session artifacts and video capture

Every session writes into `<game_path>/_debug/<mod_name>/<session_timestamp>/`:

```text
capture/shot-0001.png              screenshots, numbered with an optional label suffix
clip/clip-0001.mp4 or .gif         finalized recordings
clip/temp/frame-000001.jpg         temporary JPEG q95 frames while recording
summary.md                         session summary and the latest run_tests result
verbose.log                        server events and bridge log since session start
```

`mod_name` is set by `session_start({ modName })`, `plugin_load`, `plugin_reload` or `run_tests({ modName })`, and defaults to `adhoc`. The newest 5 sessions per mod are kept; older ones are pruned.

### Screenshots

`screenshot` and `frame_capture` capture the D3D9 back buffer on the Present hook and save the PNG into `capture/`. The MCP result still includes the image content; the text block adds `path`, `relative` and `session`.

A screenshot taken before gameplay is fully loaded (for example during the new-game fade or intro skip) can be a black frame. Wait for `boot: gameplay reached` in `debug_bridge.log`, or a few seconds after `game_state` reports `in_game`, before capturing.

### Recording clips

```text
video_start({ maxFrames: 600, fps: 60 })     # records every presented frame to clip/temp/
video_status()                                # active flag, frame count, ffmpeg path
video_stop({ format: "auto" })                # auto = MP4 via ffmpeg (prompts to install if missing); gif = built-in GIF; skip = delete frames
```

- `video_start` writes every presented frame as JPEG q95 into `clip/temp/frame-NNNNNN.jpg`, up to `maxFrames` (default 3600, about 60 seconds at 60 fps). Encoding runs inside the render loop, so the game's frame rate can drop while recording; `video_stop` uses the measured capture rate so clip playback speed stays real-time.
- `video_stop({ format })` accepts:
  - `auto` (default) or `mp4`: encodes every frame to H.264 with ffmpeg.
  - `gif`: builds an animated GIF from every 5th frame (every 10th above 600 frames) at the game's native resolution (1600×900 in the default setup). Uses a built-in encoder with an adaptive 256-colour palette (median cut over sampled frames) and Windows PowerShell for raw-frame conversion; no external tool. Native resolution keeps colours and detail intact but makes long clips large and slower to assemble than MP4; prefer MP4 for longer recordings.
  - `skip`: deletes the temporary frames.
- A successful encode verifies a non-empty output before removing `clip/temp/`. A failed encode or `FFMPEG_NOT_FOUND` keeps the frames, so you can retry with `video_stop({ format: "mp4" })`, fall back with `format: "gif"`, or discard with `format: "skip"`.
- ffmpeg lookup order: `GTASA_FFMPEG`, `ffmpeg` on `PATH`, `tools/ffmpeg.exe`, `<game_path>/ffmpeg.exe`, then the WinGet install location (`%LOCALAPPDATA%\Microsoft\WinGet\Links` and the `Gyan.FFmpeg` package folder). When none is found, `video_stop` asks the user via MCP elicitation: `install` (runs `winget install --id Gyan.FFmpeg -e` with `GTASA_WINGET` override support, verifies ffmpeg, retries the MP4 encode), `gif` (encodes GIF), or `skip` (deletes temp frames). If the client cannot show prompts, the tool returns `FFMPEG_NOT_FOUND` with `askUser`, `install` and `options: ["install", "gif", "skip"]` instead.

### Summaries and logs

`run_tests` writes `summary.md` (pass/fail per scenario and step, step details, screenshot and clip counts, crash report if any) and `verbose.log` (server events plus the bridge log lines written since session start) in the session folder. The `run_tests` response includes a `session` block with `root`, `summaryPath`, `verbosePath`, `captures` and `clips`.

## Test scenarios

Declarative scenarios live in `scenarios/*.json`. A scenario has optional `setup`, `steps` and `cleanup`; each step is one of:

`command`, `assert_state`, `wait_until`, `wait_frames`, `step_frames`, `screenshot`, `record`, `stop_record`, `save_load`, `plugin_load`, `plugin_reload`, `plugin_unload`, `key_tap`, `pad_input`, `call_function`, `expect_error`.

`record` takes optional `maxFrames` (default 3600) and `fps` (default 60); `stop_record` takes optional `format` (`auto`, `mp4`, `gif`, `skip`, default `auto`) and fails the step with the returned error code when finalizing fails. Scenario steps never prompt: with `auto`/`mp4` and no ffmpeg available, `stop_record` fails with `FFMPEG_NOT_FOUND` and keeps the frames — use `format: "gif"`, install ffmpeg, or call `video_stop` directly to get the interactive prompt.

`run_tests` runs one or more scenarios and returns per-step pass/fail logs, screenshot paths and image content, the session folder paths, plus the crash report and dump path if the game crashed. Cleanup runs even after a failed step unless the process is gone. Inline screenshot images share a 6 MB base64 budget per response (a single MCP stdio message above ~8 MB fails on Windows); screenshots beyond the budget stay on disk, report `inlineImage: false`, and are counted in `omittedInlineImages`. Pass `inlineImages: false` to return paths only.

Included scenarios: `smoke.json`, `plugin_test_plugin.json`, `save_load.json`, `edge_errors.json`, `edge_input_lifecycle.json`, `edge_vehicles.json`.
