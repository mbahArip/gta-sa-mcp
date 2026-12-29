# Architecture

```text
agent -> stdio MCP -> src/index.ts -> \\.\pipe\gtasa_mcp_<pid> -> debug_bridge.asi -> GTA SA
```

## Modules

- `src/index.ts` — MCP server wiring, startup orphan reap, idle-kill timer, shutdown cleanup
- `src/config.ts` — CLI/env/registry config resolution
- `src/pipe.ts` — protocol v2 client, structured `BridgeError`, pending-call cleanup, process watcher (`GAME_CRASHED`), 100 ms state cache, activity tracking
- `src/process.ts` — launch/detect/kill by PID, server-spawned PID tracking, sentinel files, crash-report reader
- `src/idle-kill.ts` — server-spawned game lifecycle: 15-minute idle auto-kill, startup orphan reap, exit cleanup
- `src/fake-bridge.ts` — in-process pipe server for CI
- `src/registry.ts` + `data/registry.json` — single enum/ID source
- `src/tools/*.ts` — one file per domain
- `bridge/Main.cpp` — JSON/protocol, command handlers, pipe server, crash handler, headless patches
- `bridge/Harness.inl` — input/activation/cursor hooks, manifests, hook inspection, call registry, conditions
- `sdk/gta_mcp_test.h` — plugin-side manifest/test/unload header
- `scenarios/` — declarative test scenarios

## Threading

Commands arrive on the pipe thread and are queued only while holding the queue mutex; handlers and `WriteFile` run without the mutex. `game_state` is answered on the pipe thread. Queue/watch/frame-wait expiry runs in the pipe thread so stale commands expire even in menus where `gameProcessEvent` does not fire. Responses are moved out under lock and written outside it.

## Protocol

```jsonc
// request
{"v":2,"id":1,"cmd":"vehicle_spawn","params":{"modelId":411}}
// success
{"v":2,"id":1,"ok":true,"data":{"handle":12}}
// failure
{"v":2,"id":1,"ok":false,"error":{"code":"BAD_HANDLE","message":"...","details":null}}
```

Error codes include `NOT_IN_GAME`, `BAD_ARGUMENT`, `BAD_HANDLE`, `TIMEOUT`, `GAME_CRASHED`, `GAME_FAULT`, `MODULE_NOT_LOADED`, `MODULE_STILL_LOADED`, `LOAD_FAILED`, `UNLOAD_FAILED`, `SAVE_INVALID`, `CAPTURE_FAILED`, `DEVICE_LOST`.
