# Testing Plugins

`sdk/gta_mcp_test.h` provides the plugin-side contract for manifests, hit counters, assertions, logs and safe hot-unload. A complete example lives in [`examples/test_plugin/`](../examples/test_plugin/).

## Plugin test header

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

## Recommended workflow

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

## Test scenarios

Declarative scenarios live in `scenarios/*.json`. A scenario has optional `setup`, `steps` and `cleanup`; each step is one of:

`command`, `assert_state`, `wait_until`, `wait_frames`, `step_frames`, `screenshot`, `save_load`, `plugin_load`, `plugin_reload`, `plugin_unload`, `key_tap`, `pad_input`, `call_function`, `expect_error`.

`run_tests` runs one or more scenarios and returns per-step pass/fail logs, screenshot paths/image content, and the crash report/dump path if the game crashed. Cleanup always runs unless the process is gone.

Included scenarios: `smoke.json`, `plugin_test_plugin.json`, `save_load.json`, `edge_errors.json`, `edge_input_lifecycle.json`, `edge_vehicles.json`.
