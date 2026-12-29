# Building

## Requirements

- **Visual Studio 2022+** with the `v145` toolset
- [Dryxio/plugin-sdk-sa](https://github.com/Dryxio/plugin-sdk-sa) fork pinned to commit `b55e89b3`

```bash
git clone https://github.com/Dryxio/plugin-sdk-sa ../plugin-sdk-sa
git -C ../plugin-sdk-sa checkout b55e89b3
```

## Build the bridge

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

## Tests, CI and pre-commit hook

```bash
bun run typecheck
bun test
bun run gen-registry
```

CI (`.github/workflows/ci.yml`) runs the TypeScript typecheck and fake-bridge tests without the game, regenerates the registry/docs, and fails if `bridge/generated_registry.h` or `docs/COMMANDS.md` are stale. The fake bridge implements the same v2 protocol and covers bad input, control characters, timeouts and disconnects.

Enable the optional local pre-commit hook once per clone:

```bash
bun run setup   # git config core.hooksPath .githooks
```

On every commit the hook regenerates `bridge/generated_registry.h` and `docs/COMMANDS.md` (auto-staging them), then runs `typecheck` and `bun test`. CI remains the enforcement layer for pushes and PRs.

## Debugging without the MCP layer

```bash
bun run tools/pipe-test.ts game_state
bun run tools/pipe-test.ts player_teleport x=2495 y=-1687 z=13
bun run tools/pipe-test.ts hook_inspect address=0x558E40 size=16
```

## Build-time environment variables

| Variable | Default | Purpose |
|---|---|---|
| `PLUGIN_SDK_ROOT` | `../plugin-sdk-sa` | plugin-sdk location |
