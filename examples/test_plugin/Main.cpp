#include <plugin.h>
#include <gta_mcp_test.h>

using namespace plugin;

// Manual 5-byte inline hook for CStats::GetStatValue (0x558E40):
//   66 8b 44 24 04   mov ax, [esp+4]
//   66 3d 52 00      cmp ax, 0x52
// The first instruction is exactly 5 bytes, so a rel32 JMP replaces it cleanly.
static constexpr uintptr_t kGetStatValue = 0x558E40;
static constexpr uintptr_t kGetStatValueReturn = 0x558E45;
static uint8_t g_originalBytes[5];
static uint8_t* g_trampoline = nullptr;
static float(__cdecl* g_origGetStat)(unsigned short) = nullptr;

static float __cdecl HookGetStat(unsigned short stat) {
    GTA_MCP_HIT("GetStatValue");
    if (stat == 21) GTA_MCP_LOG("GetStatValue(21) observed");
    return g_origGetStat(stat) + 1000.0f;
}

static bool InstallStatHook() {
    static const uint8_t expected[5] = { 0x66, 0x8B, 0x44, 0x24, 0x04 };
    if (memcmp(reinterpret_cast<void*>(kGetStatValue), expected, sizeof(expected)) != 0) {
        GTA_MCP_LOG("unexpected bytes at CStats::GetStatValue");
        return false;
    }
    memcpy(g_originalBytes, reinterpret_cast<void*>(kGetStatValue), sizeof(g_originalBytes));
    g_trampoline = reinterpret_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_trampoline) return false;
    memcpy(g_trampoline, g_originalBytes, 5);
    g_trampoline[5] = 0xE9;
    int32_t backRel = (int32_t)(kGetStatValueReturn - (reinterpret_cast<uintptr_t>(g_trampoline) + 10));
    memcpy(g_trampoline + 6, &backRel, 4);
    g_origGetStat = reinterpret_cast<float(__cdecl*)(unsigned short)>(g_trampoline);

    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(kGetStatValue), 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    uint8_t patch[5] = { 0xE9, 0, 0, 0, 0 };
    int32_t hookRel = (int32_t)(reinterpret_cast<uintptr_t>(&HookGetStat) - (kGetStatValue + 5));
    memcpy(patch + 1, &hookRel, 4);
    memcpy(reinterpret_cast<void*>(kGetStatValue), patch, 5);
    VirtualProtect(reinterpret_cast<void*>(kGetStatValue), 5, old, &old);
    return true;
}

static void RemoveStatHook() {
    if (!g_origGetStat) return;
    DWORD old = 0;
    if (VirtualProtect(reinterpret_cast<void*>(kGetStatValue), 5, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(reinterpret_cast<void*>(kGetStatValue), g_originalBytes, 5);
        VirtualProtect(reinterpret_cast<void*>(kGetStatValue), 5, old, &old);
    }
    if (g_trampoline) {
        VirtualFree(g_trampoline, 0, MEM_RELEASE);
        g_trampoline = nullptr;
    }
    g_origGetStat = nullptr;
}

enum : unsigned int { HOOK_TICK = 0x4501 };

static void OnTick() {
    static int frames = 0;
    if (++frames == 1) GTA_MCP_HIT("gameProcess");
}

class TestPlugin {
public:
    TestPlugin() {
        bool installed = InstallStatHook();
        GTA_MCP_LOG("GetStatValue hook %s", installed ? "installed" : "FAILED");
        Events::gameProcessEvent.AddAfterAtId(HOOK_TICK, OnTick);
        GTA_MCP_ASSERT(installed, "GetStatValue hook installed");
        GTA_MCP_SET_UNLOAD([] {
            Events::gameProcessEvent.RemoveAfterById(HOOK_TICK);
            RemoveStatHook();
        });
    }
} testPlugin;

static const GtaMcpPatchEntry kPatches[] = {
    { 0x558E40, 5, "CStats::GetStatValue inline hook (+1000 test bias)" },
};

#define GTA_MCP_TEST_IMPLEMENTATION
#define GTA_MCP_MANIFEST_NAME "test_plugin.asi"
#define GTA_MCP_MANIFEST_PATCHES kPatches
#define GTA_MCP_MANIFEST_PATCH_COUNT 1
#include <gta_mcp_test.h>
