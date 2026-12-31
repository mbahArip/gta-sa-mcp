# Building

## Requirements

- Visual Studio 2022 or newer with the `v145` toolset
- [Dryxio/plugin-sdk-sa](https://github.com/Dryxio/plugin-sdk-sa) pinned to commit `b55e89b3`

Clone the plugin SDK next to this repository:

```bash
git clone https://github.com/Dryxio/plugin-sdk-sa ../plugin-sdk-sa
git -C ../plugin-sdk-sa checkout b55e89b3
```

## Build the bridge

```powershell
# sibling SDK layout (default)
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32

# custom SDK location
$env:PLUGIN_SDK_ROOT = "C:\dev\plugin-sdk-sa"
msbuild bridge/debug_bridge.vcxproj /p:Configuration=Release /p:Platform=Win32

# example test plugin
msbuild examples/test_plugin/test_plugin.vcxproj /p:Configuration=Release /p:Platform=Win32
```

The output is `bridge/Release/debug_bridge.asi`. `Platform=Win32` is required.

Bridge sources: `bridge/Main.cpp`, `bridge/Harness.inl`, `bridge/generated_registry.h` and `bridge/third_party/json.hpp` (nlohmann/json 3.11.3).

GIF clips need no external tools; they use a built-in TypeScript encoder plus `tools/frames_to_raw.ps1` (Windows PowerShell + GDI+) to convert the captured frames to tight raw RGB rows. GIFs are encoded at native resolution with an adaptive 256-colour palette. MP4 clips need `ffmpeg`, resolved from `GTASA_FFMPEG`, `PATH`, `tools/ffmpeg.exe`, `<game_path>/ffmpeg.exe`, or the WinGet install location; when missing, `video_stop` prompts to install it via `winget` (`GTASA_WINGET` override), fall back to GIF, or skip.

## Tests, CI and pre-commit hook

Run these before pushing:

```bash
bun run typecheck
bun test
bun run gen-registry
```

CI (`.github/workflows/ci.yml`) runs the TypeScript typecheck and fake-bridge tests without the game, regenerates the registry and docs, and fails if `bridge/generated_registry.h` or `docs/COMMANDS.md` are stale. The fake bridge speaks the same v2 protocol and covers bad input, control characters, timeouts and disconnects.

To run the same checks in a pre-commit hook, enable it once per clone:

```bash
bun run setup   # git config core.hooksPath .githooks
```

On each commit the hook regenerates `bridge/generated_registry.h` and `docs/COMMANDS.md`, stages them, then runs `typecheck` and `bun test`. CI still enforces the same checks on pushes and pull requests.

## Debugging without the MCP layer

`tools/pipe-test.ts` sends raw commands to the bridge pipe:

```bash
bun run tools/pipe-test.ts game_state
bun run tools/pipe-test.ts player_teleport x=2495 y=-1687 z=13
bun run tools/pipe-test.ts hook_inspect address=0x558E40 size=16
```

## Build-time environment variables

| Variable | Default | Purpose |
|---|---|---|
| `PLUGIN_SDK_ROOT` | `../plugin-sdk-sa` | Plugin SDK location |
