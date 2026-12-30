# Architecture

```text
agent -> stdio MCP -> src/index.ts -> \\.\pipe\gtasa_mcp_<pid> -> debug_bridge.asi -> GTA SA
```

## Modules

- `src/index.ts`: MCP server wiring, startup orphan reap, idle-kill timer and shutdown cleanup
- `src/config.ts`: CLI, environment and registry config resolution
- `src/pipe.ts`: protocol v2 client, `BridgeError`, pending-call cleanup, process watcher (`GAME_CRASHED`), 100 ms state cache and activity tracking
- `src/process.ts`: launch, detect and kill by PID; server-spawned PID tracking; sentinel files; crash-report reader
- `src/idle-kill.ts`: server-spawned game lifecycle (15-minute idle auto-kill, startup orphan reap, exit cleanup)
- `src/fake-bridge.ts`: in-process pipe server for CI
- `src/registry.ts` and `data/registry.json`: single source for enum and model IDs
- `src/tools/*.ts`: one file per tool domain
- `bridge/Main.cpp`: JSON protocol, command handlers, pipe server, crash handler and headless patches
- `bridge/Harness.inl`: input, activation and cursor hooks; manifests; hook inspection; call registry; conditions; deferred plugin actions
- `sdk/gta_mcp_test.h`: plugin-side manifest, test and unload header
- `scenarios/`: declarative test scenarios

## Threading

Commands arrive on the pipe thread and enter the queue under the queue mutex. Handlers and `WriteFile` run outside that mutex. `game_state` answers on the pipe thread directly. Queue, watch and frame-wait expiry run on the pipe thread so stale commands expire even in menus where `gameProcessEvent` does not fire. Responses are moved out under the lock and written after it is released.

Plugin load, unload and reload requests are queued from the pipe thread and run from `drawingEvent` on the game thread, so plugin-sdk event lists are not mutated while `gameProcessEvent` is iterating them.

## Protocol

```jsonc
// request
{"v":2,"id":1,"cmd":"vehicle_spawn","params":{"modelId":411}}
// success
{"v":2,"id":1,"ok":true,"data":{"handle":12}}
// failure
{"v":2,"id":1,"ok":false,"error":{"code":"BAD_HANDLE","message":"...","details":null}}
```

Error codes include `NOT_IN_GAME`, `BAD_ARGUMENT`, `BAD_HANDLE`, `TIMEOUT`, `GAME_CRASHED`, `GAME_FAULT`, `MODULE_NOT_LOADED`, `MODULE_STILL_LOADED`, `LOAD_FAILED`, `UNLOAD_FAILED`, `SAVE_INVALID`, `CAPTURE_FAILED` and `DEVICE_LOST`.
