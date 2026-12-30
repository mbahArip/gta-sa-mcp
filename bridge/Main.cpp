/*
    debug_bridge.asi — GTA SA MCP Debug Bridge
    
    Activates only when mcp_debug.lock exists in the game directory.
    Opens a named pipe server, processes MCP commands each frame.
    
    Protocol: newline-delimited JSON over \\.\pipe\gtasa_mcp_bridge
      Request:  {"id":N,"cmd":"...","field":...}
      Response: {"id":N,"ok":true,"data":{...}}
               {"id":N,"ok":false,"error":"..."}

    Build: add to Plugin_SA.vcxproj or build standalone as a separate .asi
    Requires: plugin-sdk headers (same include paths as any plugin)
*/
#include <plugin.h>
#include <GameVersion.h>
#include <CWorld.h>
#include <CTimer.h>
#include <CClock.h>
#include <CPools.h>
#include <CPlayerPed.h>
#include <CVehicle.h>
#include <CAutomobile.h>
#include <CBike.h>
#include <CBmx.h>
#include <CBoat.h>
#include <CHeli.h>
#include <CMonsterTruck.h>
#include <CPlane.h>
#include <CQuadBike.h>
#include <CTrailer.h>
#include <CTrain.h>
#include <CCivilianPed.h>
#include <CObject.h>
#include <CPickups.h>
#include <CFireManager.h>
#include <CAudioEngine.h>
#include <CCheat.h>
#include <CStats.h>
#include <CCamera.h>
#include <CStreaming.h>
#include <CModelInfo.h>
#include <CTheScripts.h>
#include <CRunningScript.h>
#include <CWanted.h>
#include <CTaskComplexWanderStandard.h>
#include <CTaskComplexKillPedOnFoot.h>
#include <CTaskComplexEnterCarAsDriver.h>
#include <CTaskComplexLeaveCar.h>
#include <CTaskComplexSeekEntityMove.h>
#include <CTaskSimpleRunNamedAnim.h>
#include <CTaskSimpleDuck.h>
#include <CTaskSimpleJetPack.h>
#include <CExplosion.h>
#include <CWeather.h>
#include <CTaskSimpleStandStill.h>
#include <CTaskComplexDie.h>
#include <CMenuManager.h>
#include <CCutsceneMgr.h>
#include <CRadar.h>
#include <CAnimManager.h>
#include <CAnimBlock.h>
#include <CFileMgr.h>
#include <C_PcSave.h>
#include <CGenericGameStorage.h>
#include <CGame.h>
#include <extensions/PoolIterator.h>
#include <extensions/ScriptCommands.h>
#include <CWeaponInfo.h>
#include <enums/eWeaponType.h>
#include <enums/eTaskType.h>
#include <enums/eAnimations.h>
#include <enums/eScriptCommands.h>
#include <enums/eStats.h>
#include <enums/eCamMode.h>
#include <Patch.h>
#include <safetyhook.hpp>
#include <d3d9.h>
#include <gdiplus.h>
#include <dbghelp.h>
#include <psapi.h>

#include <third_party/json.hpp>
#include "generated_registry.h"

#include <windows.h>
#include <string>
#include <deque>
#include <vector>
#include <mutex>
#include <thread>
#include <sstream>
#include <iomanip>
#include <cstdio>
#include <cstdarg>
#include <algorithm>
#include <cstdint>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstring>
#include <optional>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <map>
#include <set>

using Json = nlohmann::json;

static void BridgeLog(const char* fmt, ...) {
    static FILE* f = nullptr;
    static std::mutex logMutex;
    std::lock_guard<std::mutex> lock(logMutex);
    if (!f) {
        char dir[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, dir, MAX_PATH);
        char* slash = strrchr(dir, '\\');
        if (slash) *slash = '\0';
        char path[MAX_PATH] = {};
        snprintf(path, sizeof(path), "%s\\debug_bridge.log", dir);
        f = fopen(path, "w");
        if (!f) return;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}

// ---- structured bridge errors ---------------------------------------------

struct BridgeError : std::exception {
    std::string code;
    std::string message;
    std::string details;

    BridgeError(std::string c, std::string m, std::string d = "")
        : code(std::move(c)), message(std::move(m)), details(std::move(d)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

static void require(bool condition, const char* code, const char* message) {
    if (!condition) throw BridgeError(code, message);
}

// Window/audio setup is deferred until the game loop is running so the audio
// engine and D3D device are fully initialized when we touch them.

// ---- injected-input state (processed per frame on the game thread) --------

struct VirtualPadState {
    bool active = false;
    int framesLeft = 0;
    int leftX = 0, leftY = 0, rightX = 0, rightY = 0;
    int l1 = 0, l2 = 0, r1 = 0, r2 = 0;
    int dpadUp = 0, dpadDown = 0, dpadLeft = 0, dpadRight = 0;
    int start = 0, select = 0;
    int square = 0, triangle = 0, cross = 0, circle = 0;
    int l3 = 0, r3 = 0;
};
static VirtualPadState g_virtualPad;
static std::atomic<int> g_keyFrames[256];
static std::atomic<bool> g_headlessAtomic{ false };
static std::atomic<bool> g_forceCrashRequested{ false };
static std::atomic<bool> g_restoreGameDirAfterLoad{ false };

// ---- headless mode (mcp_headless.lock present at boot) --------------------
static bool g_headless = false;
static bool g_headlessWindowDone = false;
static HWND g_gameHwnd = nullptr;
static int  g_fastbootStableFrames = 0;
static bool g_fastbootWaitCutscene = true;
static ULONGLONG g_fastbootWaitStarted = 0;

// ---- fast-boot -------------------------------------------------------------
static bool g_fastboot = false;
static int  g_fastbootTimer = 0;
static const int kNewGameMoney = 1000000;
static int  g_moneySettleFrames = 0;
static bool g_moneyResetLogged = false;
static const ULONGLONG kQueueTtlMs = 15000;
static const int kProtocolVersion = 2;

// ---- JSON helpers ---------------------------------------------------------

static std::string jsonStr(const std::string& s) {
    return Json(s).dump();
}

static std::string fmtf(float v) {
    if (!std::isfinite(v)) return "null";
    char buf[32];
    sprintf_s(buf, "%.4f", v);
    return buf;
}

// Arguments are stored as a canonical JSON object string while legacy string
// handlers are migrated. Parsing through nlohmann means escaped strings and
// keys inside values are handled correctly.
static thread_local std::string t_cachedArgsKey;
static thread_local Json t_cachedArgs = Json::object();

static const Json& parsedArgs(const std::string& raw) {
    if (raw != t_cachedArgsKey) {
        t_cachedArgsKey = raw;
        t_cachedArgs = Json::object();
        if (!raw.empty()) {
            Json parsed = Json::parse(raw, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) t_cachedArgs = std::move(parsed);
        }
    }
    return t_cachedArgs;
}

static std::string jsonGetStr(const std::string& raw, const std::string& key, const std::string& def = "") {
    const Json& j = parsedArgs(raw);
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return def;
    if (!it->is_string()) throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must be a string");
    return it->get<std::string>();
}

static double jsonGetNum(const std::string& raw, const std::string& key, double def = 0.0) {
    const Json& j = parsedArgs(raw);
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return def;
    if (!it->is_number()) throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must be a number");
    double v = it->get<double>();
    if (!std::isfinite(v)) throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must be finite");
    return v;
}

static bool jsonHasKey(const std::string& raw, const std::string& key) {
    const Json& j = parsedArgs(raw);
    auto it = j.find(key);
    return it != j.end() && !it->is_null();
}

static bool jsonGetBool(const std::string& raw, const std::string& key, bool def = false) {
    const Json& j = parsedArgs(raw);
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return def;
    if (!it->is_boolean()) throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must be a boolean");
    return it->get<bool>();
}

static std::string jsonGetStringArrayJoined(const std::string& raw, const std::string& key, char sep = ',') {
    const Json& j = parsedArgs(raw);
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return "";
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number() || it->is_boolean()) {
        return it->is_boolean() ? (it->get<bool>() ? "true" : "false") : it->dump();
    }
    if (!it->is_array()) throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must be a scalar or array");
    std::string out;
    for (const auto& item : *it) {
        if (!(item.is_string() || item.is_number() || item.is_boolean()))
            throw BridgeError("BAD_ARGUMENT", "argument '" + key + "' must contain scalars");
        if (!out.empty()) out.push_back(sep);
        out += item.is_string() ? item.get<std::string>() : item.dump();
    }
    return out;
}

// ---- protocol response helpers -------------------------------------------

struct BridgeCommand { int id; std::string cmd; std::string Json; ULONGLONG receivedAtMs; };
struct Response { std::string line; };

static std::deque<BridgeCommand> g_cmdQueue;
static std::deque<Response>      g_respQueue;
static std::mutex                g_mutex;

static thread_local int g_activeCommandId = -1;
static thread_local bool g_activeCommandDeferred = false;

static std::string makeOkLine(int id, const Json& data) {
    Json msg = {{"v", kProtocolVersion}, {"id", id}, {"ok", true}, {"data", data}};
    return msg.dump(-1, ' ', false, Json::error_handler_t::replace);
}

static std::string makeErrLine(int id, const std::string& code, const std::string& message, const Json& details = nullptr) {
    Json err = {{"code", code}, {"message", message}};
    if (!details.is_null()) err["details"] = details;
    Json msg = {{"v", kProtocolVersion}, {"id", id}, {"ok", false}, {"error", err}};
    return msg.dump(-1, ' ', false, Json::error_handler_t::replace);
}

static void enqueueLineLocked(const std::string& line) {
    g_respQueue.push_back({ line });
}

static void enqueueLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_mutex);
    enqueueLineLocked(line);
}

static void enqueueOk(int id, const Json& data) {
    enqueueLine(makeOkLine(id, data));
}

static void enqueueError(int id, const std::string& code, const std::string& message, const Json& details = nullptr) {
    enqueueLine(makeErrLine(id, code, message, details));
}

static void deferCurrentCommand() {
    g_activeCommandDeferred = true;
}

static bool startsWith(const std::string& value, const char* prefix) {
    return value.rfind(prefix, 0) == 0;
}

// ---- crash reporting ------------------------------------------------------

static std::string g_gameDir;
static std::string g_crashReportPath;
static std::string g_crashDumpPath;
static std::atomic<bool> g_crashReported{ false };

static void WriteCrashReport(EXCEPTION_POINTERS* info) {
    if (g_crashReported.exchange(true)) return;
    const DWORD pid = GetCurrentProcessId();
    char reportPath[MAX_PATH] = {};
    char dumpPath[MAX_PATH] = {};
    snprintf(reportPath, sizeof(reportPath), "%s\\debug_bridge_crash.Json", g_gameDir.c_str());
    snprintf(dumpPath, sizeof(dumpPath), "%s\\debug_bridge_crash_%lu.dmp", g_gameDir.c_str(), pid);

    HANDLE hFile = CreateFileA(dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool dumpOk = false;
    if (hFile != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = info;
        mei.ClientPointers = FALSE;
        dumpOk = MiniDumpWriteDump(GetCurrentProcess(), pid, hFile, MiniDumpWithDataSegs, info ? &mei : nullptr, nullptr, nullptr) != FALSE;
        CloseHandle(hFile);
    }

    DWORD code = 0;
    uintptr_t address = 0;
    if (info && info->ExceptionRecord) {
        code = info->ExceptionRecord->ExceptionCode;
        address = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    }
    char moduleName[MAX_PATH] = {};
    uintptr_t moduleBase = 0;
    HMODULE hModule = nullptr;
    if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(address), &hModule) && hModule) {
        GetModuleFileNameA(hModule, moduleName, MAX_PATH);
        moduleBase = reinterpret_cast<uintptr_t>(hModule);
    }

    Json report = {
        {"pid", pid},
        {"exceptionCode", code},
        {"address", address},
        {"module", moduleName},
        {"moduleBase", moduleBase},
        {"moduleOffset", address >= moduleBase ? address - moduleBase : 0},
        {"dumpPath", dumpPath},
        {"dumpWritten", dumpOk}
    };
    std::string text = report.dump();
    HANDLE hReport = CreateFileA(reportPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hReport != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hReport, text.c_str(), (DWORD)text.size(), &written, nullptr);
        CloseHandle(hReport);
    }
    g_crashDumpPath = dumpPath;
    g_crashReportPath = reportPath;
    BridgeLog("CRASH code=0x%lx address=0x%lx module=%s dump=%s", static_cast<unsigned long>(code), static_cast<unsigned long>(address), moduleName, dumpPath);
}

static LONG WINAPI UnhandledExceptionFilterBridge(EXCEPTION_POINTERS* info) {
    WriteCrashReport(info);
    return EXCEPTION_EXECUTE_HANDLER;
}

// ---- exe verification + bridge patch bookkeeping --------------------------

struct BridgePatchRecord {
    uintptr_t address;
    size_t size;
    std::vector<uint8_t> original;
    std::vector<uint8_t> patched;
    std::string purpose;
};
static std::vector<BridgePatchRecord> g_bridgePatches;
static std::mutex g_patchMutex;

static void AddBridgePatch(uintptr_t address, const std::vector<uint8_t>& bytes, const std::string& purpose) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(address), bytes.size(), PAGE_EXECUTE_READWRITE, &old)) {
        throw BridgeError("PATCH_FAILED", "VirtualProtect failed while installing bridge patch");
    }
    BridgePatchRecord rec{};
    rec.address = address;
    rec.size = bytes.size();
    rec.original.resize(bytes.size());
    memcpy(rec.original.data(), reinterpret_cast<void*>(address), bytes.size());
    memcpy(reinterpret_cast<void*>(address), bytes.data(), bytes.size());
    VirtualProtect(reinterpret_cast<void*>(address), bytes.size(), old, &old);
    rec.patched = bytes;
    rec.purpose = purpose;
    std::lock_guard<std::mutex> lk(g_patchMutex);
    g_bridgePatches.push_back(std::move(rec));
    BridgeLog("patch: 0x%08lx (%u bytes) %s", static_cast<unsigned long>(address), (unsigned)bytes.size(), purpose.c_str());
}

static bool VerifyBytes(uintptr_t address, const std::vector<uint8_t>& expected) {
    if (IsBadReadPtr(reinterpret_cast<void*>(address), expected.size())) return false;
    return memcmp(reinterpret_cast<void*>(address), expected.data(), expected.size()) == 0;
}

// ---- headless helpers -----------------------------------------------------

static void ApplyHeadlessMute() {
    AudioEngine.SetMusicMasterVolume(0);
    AudioEngine.SetEffectsMasterVolume(0);
    AudioEngine.SetRadioAutoRetuneOnOff(false);
    // Menu prefs restored by CGame::InitialiseWhenRestarting; keep them at 0
    // too so a reload cannot briefly unmute before the next tick.
    auto* menu = reinterpret_cast<uint8_t*>(&FrontEndMenuManager);
    menu[0x4F] = 0; // m_nPrefsSfxVolume
    menu[0x50] = 0; // m_nPrefsMusicVolume
}

static HWND FindGameWindow() {
    struct Ctx { DWORD pid; HWND hwnd; };
    static Ctx* s_ctx = nullptr;
    static auto enumProc = [](HWND h, LPARAM) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != s_ctx->pid) return TRUE;
        char title[256] = {};
        char cls[128] = {};
        GetWindowTextA(h, title, sizeof(title));
        GetClassNameA(h, cls, sizeof(cls));
        if (strstr(title, "San Andreas") || _stricmp(cls, "Grand theft auto San Andreas") == 0 || IsWindowVisible(h)) {
            s_ctx->hwnd = h;
            return FALSE;
        }
        return TRUE;
    };
    Ctx ctx = { GetCurrentProcessId(), nullptr };
    s_ctx = &ctx;
    EnumWindows(enumProc, 0);
    s_ctx = nullptr;
    return ctx.hwnd;
}

static void ConfigureHeadlessWindow(HWND h);
static void ApplyNewGameSetup();

// MCP-fastboot new-game setup: place CJ at Grove Street and apply an unlocked
// sandbox state (all weapons, max ammo, cleared wanted, full health/armour,
// max respect, full progress display, all cities open, money). Mission and
// collectible state stays at a fresh new game.
static void ApplyNewGameSetup() {
    g_keyFrames[VK_CONTROL].store(0);
    CPlayerPed* player = FindPlayerPed(0);
    if (!player) return;
    if (player->bInVehicle && player->m_pVehicle) {
        player->m_pVehicle->RemoveDriver(false);
        player->bInVehicle = false;
    }
    const CVector grove{ 2495.0f, -1678.0f, 13.0f };
    player->m_nAreaCode = 0;
    CGame::currArea = 0;
    player->Teleport(grove, false);
    CStreaming::LoadScene(&grove);

    int weaponCount = 0;
    for (int id : kGtaWeaponIds) {
        if (id <= 0) continue;
        CWeaponInfo* wi = CWeaponInfo::GetWeaponInfo((eWeaponType)id);
        if (wi && wi->m_nModelId > 0) {
            CStreaming::RequestModel(wi->m_nModelId, GAME_REQUIRED);
            CStreaming::LoadAllRequestedModels(false);
            CStreaming::SetModelIsDeletable(wi->m_nModelId);
        }
        player->GiveWeapon((eWeaponType)id, 999u, true);
        ++weaponCount;
    }
    player->SetCurrentWeapon((eWeaponType)31); // M4

    if (player->m_pPlayerData && player->m_pPlayerData->m_pWanted) {
        player->m_pPlayerData->m_pWanted->SetWantedLevel(0);
    }
    player->m_fHealth = player->m_fMaxHealth;
    player->m_fArmour = 100.0f;
    const int moneyBefore = CWorld::Players[0].m_nMoney;
    CWorld::Players[0].m_nMoney = kNewGameMoney;
    CWorld::Players[0].m_nDisplayMoney = kNewGameMoney;
    CStats::SetStatValue((unsigned short)STAT_TOTAL_PROGRESS, 187.0f);
    CStats::SetStatValue((unsigned short)STAT_PROGRESS_MADE, 187.0f);
    CStats::SetStatValue((unsigned short)STAT_CITY_UNLOCKED, 4.0f);
    CStats::SetStatValue((unsigned short)STAT_RESPECT, 1000.0f);
    CStats::SetStatValue((unsigned short)STAT_TOTAL_RESPECT, 1000.0f);
    // The new-game script awards +$1,000,000 right after the intro is skipped;
    // hold the sandbox money for a few seconds so it settles at our value.
    g_moneySettleFrames = 300;
    g_moneyResetLogged = false;
    BridgeLog("new game setup: grove spawn, weapons=%d, sandbox unlocked, moneyBefore=%d, money=%d",
        weaponCount, moneyBefore, kNewGameMoney);
}

static void BackgroundGameWindow(HWND h) {
    if (!h) return;
    // Hide on the game thread (safe), keeping the off-screen/non-activating style.
    ConfigureHeadlessWindow(h);
    if (IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
}

// GDI+ takes UTF-16 paths; bridge JSON strings are UTF-8, so widen properly
// instead of byte-casting (which breaks non-ASCII user/game folders).
static std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    int needed = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0);
    if (needed <= 0) return std::wstring(text.begin(), text.end());
    std::wstring wide((size_t)needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), &wide[0], needed);
    return wide;
}

static bool EnsureGdiplus() {
    static bool s_gdiplusReady = false;
    if (!s_gdiplusReady) {
        Gdiplus::GdiplusStartupInput input;
        ULONG_PTR token = 0;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return false;
        s_gdiplusReady = true;
    }
    return true;
}

// Encode a 32-bit BGRA pixel buffer as PNG via GDI+.
static bool SaveBgraAsPng(const std::string& path, const unsigned char* bgra, UINT width, UINT height, UINT stride) {
    if (!EnsureGdiplus()) return false;
    Gdiplus::Bitmap bmp(width, height, stride, PixelFormat32bppARGB,
        const_cast<BYTE*>(bgra));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;

    CLSID pngClsid = {};
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;
    std::vector<BYTE> buf(size);
    Gdiplus::ImageCodecInfo* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < num; i++) {
        if (wcscmp(info[i].MimeType, L"image/png") == 0) { pngClsid = info[i].Clsid; break; }
    }
    std::wstring wpath = Utf8ToWide(path);
    return bmp.Save(wpath.c_str(), &pngClsid, nullptr) == Gdiplus::Ok;
}

// Encode a 32-bit BGRA pixel buffer as JPEG via GDI+ at the given quality (1-100).
static bool SaveBgraAsJpeg(const std::string& path, const unsigned char* bgra, UINT width, UINT height, UINT stride, ULONG quality) {
    if (!EnsureGdiplus()) return false;
    Gdiplus::Bitmap bmp(width, height, stride, PixelFormat32bppARGB, const_cast<BYTE*>(bgra));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;

    // The encoder table never changes while the process runs; look it up once
    // instead of per recorded frame.
    static CLSID s_jpegClsid = {};
    static bool s_jpegClsidResolved = false;
    if (!s_jpegClsidResolved) {
        UINT num = 0, size = 0;
        Gdiplus::GetImageEncodersSize(&num, &size);
        if (size == 0) return false;
        std::vector<BYTE> buf(size);
        Gdiplus::ImageCodecInfo* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
        if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return false;
        bool found = false;
        for (UINT i = 0; i < num; i++) {
            if (wcscmp(info[i].MimeType, L"image/jpeg") == 0) { s_jpegClsid = info[i].Clsid; found = true; break; }
        }
        if (!found) return false;
        s_jpegClsidResolved = true;
    }

    Gdiplus::EncoderParameters params;
    params.Count = 1;
    params.Parameter[0].Guid = Gdiplus::EncoderQuality;
    params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &quality;

    std::wstring wpath = Utf8ToWide(path);
    return bmp.Save(wpath.c_str(), &s_jpegClsid, &params) == Gdiplus::Ok;
}

// Read the D3D9 back buffer into a BGRA pixel buffer.
// Runs inside the Present hook, so the back buffer holds the finished frame
// instead of the undefined (often black) contents left after Present discards it.
static bool GrabBackBufferBgra(IDirect3DDevice9* dev, std::vector<unsigned char>& bgra, UINT& outW, UINT& outH, std::string& error) {
    if (!dev) { error = "no d3d9 device"; return false; }

    IDirect3DSurface9* back = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || !back)
        { error = "GetBackBuffer failed"; return false; }

    D3DSURFACE_DESC desc = {};
    if (FAILED(back->GetDesc(&desc))) { back->Release(); error = "GetDesc failed"; return false; }

    IDirect3DSurface9* dst = nullptr;
    HRESULT hr = dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &dst, nullptr);
    if (FAILED(hr) || !dst) { back->Release(); error = "CreateOffscreenPlainSurface failed"; return false; }

    hr = dev->GetRenderTargetData(back, dst);
    if (FAILED(hr)) { dst->Release(); back->Release(); error = "GetRenderTargetData failed"; return false; }

    D3DLOCKED_RECT locked = {};
    if (FAILED(dst->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
        dst->Release(); back->Release();
        error = "LockRect failed"; return false;
    }

    const UINT w = desc.Width, h = desc.Height;
    if (w == 0 || h == 0) {
        dst->UnlockRect(); dst->Release(); back->Release();
        error = "empty back buffer"; return false;
    }
    bgra.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; y++) {
        const unsigned char* src = reinterpret_cast<const unsigned char*>(locked.pBits) + (size_t)y * locked.Pitch;
        unsigned char* out = bgra.data() + (size_t)y * w * 4;
        if (desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8) {
            for (UINT x = 0; x < w; x++) {
                out[x * 4 + 0] = src[x * 4 + 0];
                out[x * 4 + 1] = src[x * 4 + 1];
                out[x * 4 + 2] = src[x * 4 + 2];
                out[x * 4 + 3] = 0xFF;
            }
        } else if (desc.Format == D3DFMT_A8B8G8R8) {
            for (UINT x = 0; x < w; x++) {
                out[x * 4 + 0] = src[x * 4 + 2];
                out[x * 4 + 1] = src[x * 4 + 1];
                out[x * 4 + 2] = src[x * 4 + 0];
                out[x * 4 + 3] = 0xFF;
            }
        } else {
            dst->UnlockRect(); dst->Release(); back->Release();
            error = "unsupported back buffer format"; return false;
        }
    }
    dst->UnlockRect();
    dst->Release();
    back->Release();
    outW = w;
    outH = h;
    return true;
}

static Json CaptureBackBuffer(IDirect3DDevice9* dev, const std::string& path) {
    std::vector<unsigned char> bgra;
    UINT w = 0, h = 0;
    std::string error;
    if (!GrabBackBufferBgra(dev, bgra, w, h, error)) return {{"error", error}};
    if (!SaveBgraAsPng(path, bgra.data(), w, h, w * 4))
        return {{"error", "png encode failed"}};
    return {{"path", path}, {"width", w}, {"height", h}};
}

// ---- Present hook: capture the finished frame before Present discards it ----

using PresentFn = HRESULT (STDMETHODCALLTYPE *)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
static PresentFn g_origPresent = nullptr;
static bool g_presentHooked = false;
static bool g_deviceLost = false;
static std::mutex g_shotMutex;
static std::string g_shotPath;
static int g_shotCommandId = -1;
static std::atomic<bool> g_shotRequested{ false };

// Video frame recording: while active, every presented frame is written as JPEG q95.
static std::mutex g_recMutex;
static bool g_recActive = false;
static std::string g_recDir;
static int g_recMaxFrames = 0;
static int g_recFrames = 0;
static UINT g_recWidth = 0;
static UINT g_recHeight = 0;
static ULONGLONG g_recStartTick = 0;
static ULONGLONG g_recStopTick = 0;
static std::string g_recError;

static HRESULT STDMETHODCALLTYPE HookPresent(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND win, const RGNDATA* dirty) {
    {
        bool recordFrame = false;
        int frameIndex = 0;
        std::string dir;
        {
            std::lock_guard<std::mutex> lk(g_recMutex);
            if (g_recActive) {
                if (g_recMaxFrames > 0 && g_recFrames >= g_recMaxFrames) {
                    g_recActive = false;
                    if (g_recStopTick == 0) g_recStopTick = GetTickCount64();
                } else {
                    recordFrame = true;
                    frameIndex = g_recFrames + 1;
                    dir = g_recDir;
                }
            }
        }
        if (recordFrame && !g_deviceLost) {
            std::vector<unsigned char> bgra;
            UINT w = 0, h = 0;
            std::string err;
            bool ok = GrabBackBufferBgra(dev, bgra, w, h, err);
            if (ok) {
                char name[64];
                snprintf(name, sizeof(name), "frame-%06d.jpg", frameIndex);
                ok = SaveBgraAsJpeg(dir + "\\" + name, bgra.data(), w, h, w * 4, 95);
                if (!ok) err = "jpeg encode failed";
            }
            std::lock_guard<std::mutex> lk(g_recMutex);
            if (ok) {
                g_recFrames++;
                g_recWidth = w;
                g_recHeight = h;
                if (g_recMaxFrames > 0 && g_recFrames >= g_recMaxFrames) {
                    g_recActive = false;
                    if (g_recStopTick == 0) g_recStopTick = GetTickCount64();
                }
            } else {
                g_recError = err;
                g_recActive = false;
                if (g_recStopTick == 0) g_recStopTick = GetTickCount64();
            }
        }
    }
    if (g_shotRequested.exchange(false)) {
        std::string path;
        int id = -1;
        { std::lock_guard<std::mutex> lk(g_shotMutex); path = g_shotPath; id = g_shotCommandId; }
        if (g_deviceLost) {
            enqueueError(id, "DEVICE_LOST", "D3D9 device is lost");
        } else {
            Json result = CaptureBackBuffer(dev, path);
            if (result.contains("error")) enqueueError(id, "CAPTURE_FAILED", result["error"].get<std::string>());
            else enqueueOk(id, result);
        }
    }
    return g_origPresent(dev, src, dst, win, dirty);
}

static void EnsurePresentHook() {
    if (g_presentHooked || g_deviceLost) return;
    IDirect3DDevice9* dev = reinterpret_cast<IDirect3DDevice9*>(RwD3D9GetCurrentD3DDevice());
    if (!dev) return;
    void** vtbl = *reinterpret_cast<void***>(dev);
    if (!vtbl || !vtbl[17]) return;
    DWORD old = 0;
    VirtualProtect(&vtbl[17], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    g_origPresent = reinterpret_cast<PresentFn>(vtbl[17]);
    vtbl[17] = reinterpret_cast<void*>(&HookPresent);
    VirtualProtect(&vtbl[17], sizeof(void*), old, &old);
    g_presentHooked = true;
    BridgeLog("present hook installed");
}

// ---- command queue -------------------------------------------------------

// Queue storage and response helpers are defined in the core section above.

// ---- handle maps (ped, vehicle, object) ----------------------------------

static CPed* HandleToPed(int handle) {
    if (!CPools::ms_pPedPool) return nullptr;
    return CPools::ms_pPedPool->GetAtRef(handle);
}
static CVehicle* HandleToVehicle(int handle) {
    if (!CPools::ms_pVehiclePool) return nullptr;
    return CPools::ms_pVehiclePool->GetAtRef(handle);
}
static CObject* HandleToObject(int handle) {
    if (!CPools::ms_pObjectPool) return nullptr;
    return CPools::ms_pObjectPool->GetAtRef(handle);
}
static int PedToHandle(CPed* ped) {
    return CPools::ms_pPedPool ? CPools::ms_pPedPool->GetRef(ped) : -1;
}
static int VehicleToHandle(CVehicle* veh) {
    return CPools::ms_pVehiclePool ? CPools::ms_pVehiclePool->GetRef(veh) : -1;
}
static int ObjectToHandle(CObject* obj) {
    return CPools::ms_pObjectPool ? CPools::ms_pObjectPool->GetRef(obj) : -1;
}

// plugin-sdk reads ms_aInfoForModel from code bytes at 0x408B25, which is
// overwritten when a limit adjuster patches that reference. The 1.0 US exe keeps
// the actual pointer at 0x9654B4 (used by RequestModel/RemoveModel).
static CStreamingInfo& StreamingInfo(int modelId) {
    auto* base = *reinterpret_cast<CStreamingInfo**>(0x9654B4);
    if (!base) base = reinterpret_cast<CStreamingInfo*>(0x8E4CC0);
    return base[modelId];
}
static bool IsModelLoadedByBridge(int modelId) {
    return StreamingInfo(modelId).m_nLoadState == LOADSTATE_LOADED;
}

#include "Harness.inl"

// ---- dynamic SCM byte emitter -------------------------------------------

struct DynScriptCode {
    static constexpr unsigned int kCapacity = 1024;
    unsigned char data[kCapacity];
    unsigned int size;

    DynScriptCode(short commandId) : size(0) {
        Append(&commandId, sizeof(commandId));
    }

    void Append(const void* bytes, unsigned int count) {
        if (size + count > kCapacity)
            throw BridgeError("BUFFER_OVERFLOW", "script opcode arguments exceed 1024-byte buffer");
        memcpy(&data[size], bytes, count);
        size += count;
    }

    void AddInt(int val) {
        unsigned char type = SCRIPTPARAM_STATIC_INT_32BITS;
        Append(&type, 1);
        Append(&val, 4);
    }

    void AddFloat(float val) {
        unsigned char type = SCRIPTPARAM_STATIC_FLOAT;
        Append(&type, 1);
        Append(&val, 4);
    }

    void AddString(const char* str) {
        unsigned int len = (unsigned int)strlen(str);
        if (len > 255) throw BridgeError("BAD_ARGUMENT", "string argument exceeds 255 bytes");
        unsigned char type = SCRIPTPARAM_STATIC_PASCAL_STRING;
        Append(&type, 1);
        unsigned char length = (unsigned char)len;
        Append(&length, 1);
        Append(str, len);
    }

    void AddLocalVar(unsigned short offset, bool isString) {
        unsigned char type = isString ? SCRIPTPARAM_LOCAL_LONG_STRING_VARIABLE : SCRIPTPARAM_LOCAL_NUMBER_VARIABLE;
        Append(&type, 1);
        Append(&offset, 2);
    }

    void AddPed(CPed* ped) {
        int handle = CPools::ms_pPedPool ? CPools::ms_pPedPool->GetRef(ped) : 0;
        AddInt(handle);
    }

    void AddVehicle(CVehicle* veh) {
        int handle = CPools::ms_pVehiclePool ? CPools::ms_pVehiclePool->GetRef(veh) : 0;
        AddInt(handle);
    }

    void AddObject(CObject* obj) {
        int handle = CPools::ms_pObjectPool ? CPools::ms_pObjectPool->GetRef(obj) : 0;
        AddInt(handle);
    }
};

// ---- command handlers (run on game thread via gameProcessEvent) ----------

static std::string handleCommand(const std::string& cmd, const std::string& args) {
    const std::string& json = args;
    // ==========================================
    // PROTOCOL / HARNESS
    // ==========================================
    if (cmd == "bridge_info") {
        Json patches = Json::array();
        {
            std::lock_guard<std::mutex> lk(g_patchMutex);
            for (const auto& p : g_bridgePatches) {
                patches.push_back({{"address", p.address}, {"size", p.size}, {"purpose", p.purpose},
                                   {"originalBytes", BytesToJson(p.original)}, {"patchedBytes", BytesToJson(p.patched)}});
            }
        }
        Json functions = Json::array();
        for (const auto& fn : FunctionRegistry()) {
            Json argTypes = Json::array();
            for (const char* t : fn.argTypes) argTypes.push_back(t);
            functions.push_back({{"name", fn.name}, {"address", fn.address}, {"convention", fn.convention},
                                 {"args", argTypes}, {"returns", fn.returnType}, {"source", fn.source}});
        }
        char cwd[MAX_PATH] = {};
        GetCurrentDirectoryA(MAX_PATH, cwd);
        return Json({
            {"protocolVersion", kProtocolVersion},
            {"pid", GetCurrentProcessId()},
            {"headless", g_headless},
            {"cwd", cwd},
            {"pipe", std::string("gtasa_mcp_") + std::to_string(GetCurrentProcessId())},
            {"patches", patches},
            {"functions", functions},
            {"blockedRealKeyCalls", g_blockedRealKeyCalls.load()}
        }).dump();
    }

    if (cmd == "pad_input") {
        int frames = (int)jsonGetNum(json, "frames", 1);
        require(frames >= 1 && frames <= 600, "BAD_ARGUMENT", "frames must be 1..600");
        g_virtualPad = VirtualPadState{};
        g_virtualPad.active = true;
        g_virtualPad.framesLeft = frames;
        g_virtualPad.leftX = (int)jsonGetNum(json, "leftStickX", 0);
        g_virtualPad.leftY = (int)jsonGetNum(json, "leftStickY", 0);
        g_virtualPad.rightX = (int)jsonGetNum(json, "rightStickX", 0);
        g_virtualPad.rightY = (int)jsonGetNum(json, "rightStickY", 0);
        if (const Json& raw = parsedArgs(json); raw.contains("buttons") && raw["buttons"].is_array()) {
            for (const auto& item : raw["buttons"]) {
                if (!item.is_string()) throw BridgeError("BAD_ARGUMENT", "buttons must be strings");
                std::string b = item.get<std::string>();
                if (b == "l1") g_virtualPad.l1 = 1;
                else if (b == "l2") g_virtualPad.l2 = 1;
                else if (b == "r1") g_virtualPad.r1 = 1;
                else if (b == "r2") g_virtualPad.r2 = 1;
                else if (b == "up") g_virtualPad.dpadUp = 1;
                else if (b == "down") g_virtualPad.dpadDown = 1;
                else if (b == "left") g_virtualPad.dpadLeft = 1;
                else if (b == "right") g_virtualPad.dpadRight = 1;
                else if (b == "start") g_virtualPad.start = 1;
                else if (b == "select") g_virtualPad.select = 1;
                else if (b == "square") g_virtualPad.square = 1;
                else if (b == "triangle") g_virtualPad.triangle = 1;
                else if (b == "cross") g_virtualPad.cross = 1;
                else if (b == "circle") g_virtualPad.circle = 1;
                else if (b == "l3") g_virtualPad.l3 = 1;
                else if (b == "r3") g_virtualPad.r3 = 1;
                else throw BridgeError("BAD_ARGUMENT", "unknown pad button: " + b);
            }
        }
        return Json({{"applied", true}, {"frames", frames}}).dump();
    }

    if (cmd == "lifecycle_get") return handleLifecycleGet(json);
    if (cmd == "plugin_test_status") return HandlePluginTestStatus(json);
    if (cmd == "wait_frames" || cmd == "step_frames") return HandleWaitFrames(json);
    if (cmd == "debug_crash") {
        g_forceCrashRequested.store(true);
        return Json({{"scheduled", true}, {"note", "forced crash for crash_report verification"}}).dump();
    }
    if (cmd == "hook_inspect") return HandleHookInspect(json).dump();
    if (cmd == "conflict_check") return HandleConflictCheck(json).dump();
    if (cmd == "call_function") return HandleCallFunction(json);
    if (cmd == "save_load") return HandleSaveLoad(json);
    if (cmd == "assert_state") {
        Json result = EvaluateCondition(json);
        return result.dump();
    }
    if (cmd == "wait_until") {
        int timeoutMs = (int)jsonGetNum(json, "timeoutMs", 5000);
        require(timeoutMs >= 0 && timeoutMs <= 120000, "BAD_ARGUMENT", "timeoutMs must be 0..120000");
        // Validate the condition immediately so bad paths fail before waiting.
        Json initial = EvaluateCondition(json);
        if (initial["passed"].get<bool>()) {
            initial["matched"] = true;
            return initial.dump();
        }
        if (timeoutMs == 0) throw BridgeError("TIMEOUT", "condition not met (timeoutMs=0)");
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_watches.push_back({ g_activeCommandId, json, GetTickCount64() + (ULONGLONG)timeoutMs });
        }
        deferCurrentCommand();
        return "";
    }

    // ==========================================
    // PLAYER
    // ==========================================
    if (cmd == "player_get") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        CVector pos = player->GetPosition();
        CVehicle* veh = FindPlayerVehicle(0, false);
        std::ostringstream o;
        o << "{"
          << "\"x\":" << fmtf(pos.x) << ","
          << "\"y\":" << fmtf(pos.y) << ","
          << "\"z\":" << fmtf(pos.z) << ","
          << "\"heading\":" << fmtf(player->GetHeading() * 57.2957795f) << ","
          << "\"health\":" << fmtf(player->m_fHealth) << ","
          << "\"armour\":" << fmtf(player->m_fArmour) << ","
          << "\"maxHealth\":" << fmtf(player->m_fMaxHealth) << ","
          << "\"wanted\":" << (player->m_pPlayerData && player->m_pPlayerData->m_pWanted ? (int)player->m_pPlayerData->m_pWanted->m_nWantedLevel : 0) << ","
          << "\"money\":" << CWorld::Players[0].m_nMoney << ","
          << "\"interior\":" << (int)player->m_nAreaCode << ","
          << "\"inVehicle\":" << (player->bInVehicle ? "true" : "false") << ","
          << "\"vehicleHandle\":" << (veh ? VehicleToHandle(veh) : -1)
          << "}";
        return o.str();
    }

    if (cmd == "player_set") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        if (jsonHasKey(json, "health")) player->m_fHealth = (float)jsonGetNum(json, "health");
        if (jsonHasKey(json, "maxHealth")) player->m_fMaxHealth = (float)jsonGetNum(json, "maxHealth");
        if (jsonHasKey(json, "armour")) player->m_fArmour = (float)jsonGetNum(json, "armour");
        if (jsonHasKey(json, "money"))  CWorld::Players[0].m_nMoney = (int)jsonGetNum(json, "money");
        if (jsonHasKey(json, "wanted") && player->m_pPlayerData && player->m_pPlayerData->m_pWanted) {
            int w = (int)jsonGetNum(json, "wanted");
            player->m_pPlayerData->m_pWanted->SetWantedLevel(w);
        }
        if (jsonHasKey(json, "invincible")) {
            bool inv = jsonGetBool(json, "invincible");
            player->bInvulnerable = inv;
        }
        return "{}";
    }

    if (cmd == "player_teleport") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        CVector pos = { x, y, z };
        if (player->bInVehicle && player->m_pVehicle) {
            player->m_pVehicle->RemoveDriver(false);
            player->bInVehicle = false;
        }
        player->Teleport(pos, false);
        if (jsonHasKey(json, "heading")) {
            float h = (float)jsonGetNum(json, "heading") * 0.0174532925f;
            player->SetHeading(h);
        }
        return "{}";
    }

    if (cmd == "player_give_weapon") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        int wt = (int)jsonGetNum(json, "weaponType");
        int ammo = (int)jsonGetNum(json, "ammo", 100);
        bool setActive = jsonGetBool(json, "setActive", true);
        CWeaponInfo* wi = CWeaponInfo::GetWeaponInfo((eWeaponType)wt);
        if (wi && wi->m_nModelId > 0) {
            CStreaming::RequestModel(wi->m_nModelId, GAME_REQUIRED);
            CStreaming::LoadAllRequestedModels(false);
            CStreaming::SetModelIsDeletable(wi->m_nModelId);
        }
        player->GiveWeapon((eWeaponType)wt, ammo, true);
        if (setActive) player->SetCurrentWeapon((eWeaponType)wt);
        return "{}";
    }

    if (cmd == "player_remove_weapon") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        int wt = (int)jsonGetNum(json, "weaponType");
        player->ClearWeapon((eWeaponType)wt);
        return "{}";
    }

    if (cmd == "player_clear_weapons") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        player->ClearWeapons();
        return "{}";
    }

    if (cmd == "player_set_skin") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        int modelId = (int)jsonGetNum(json, "modelId");
        CStreaming::RequestModel(modelId, GAME_REQUIRED);
        CStreaming::LoadAllRequestedModels(false);
        if (!IsModelLoadedByBridge(modelId)) return "{\"error\":\"model failed to load\"}";
        player->SetModelIndex(modelId);
        CStreaming::SetModelIsDeletable(modelId);
        return "{}";
    }

    if (cmd == "player_set_stat") {
        int statId = (int)jsonGetNum(json, "statId");
        float val = (float)jsonGetNum(json, "value");
        CStats::SetStatValue((unsigned short)statId, val);
        return "{}";
    }

    if (cmd == "player_get_stat") {
        int statId = (int)jsonGetNum(json, "statId");
        float val = CStats::GetStatValue((unsigned short)statId);
        return "{\"statId\":" + std::to_string(statId) + ",\"value\":" + fmtf(val) + "}";
    }

    if (cmd == "player_clear_wanted") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player || !player->m_pPlayerData || !player->m_pPlayerData->m_pWanted) return "null";
        player->m_pPlayerData->m_pWanted->SetWantedLevel(0);
        return "{}";
    }

    if (cmd == "player_enter_vehicle") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        CVehicle* veh = HandleToVehicle((int)jsonGetNum(json, "vehicleHandle"));
        if (!veh) return "null";
        plugin::scripting::CallCommandById((unsigned int)COMMAND_TASK_ENTER_CAR_AS_DRIVER, player, veh);
        return "{}";
    }

    // ==========================================
    // VEHICLE
    // ==========================================
    if (cmd == "vehicle_spawn") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        int modelId = (int)jsonGetNum(json, "modelId");
        float ox = (float)jsonGetNum(json, "offsetX", 5.0);
        float oy = (float)jsonGetNum(json, "offsetY", 0.0);

        unsigned char oldFlags = StreamingInfo(modelId).m_nFlags;
        CStreaming::RequestModel(modelId, GAME_REQUIRED);
        CStreaming::LoadAllRequestedModels(false);
        if (StreamingInfo(modelId).m_nLoadState != LOADSTATE_LOADED) {
            BridgeLog("vehicle_spawn: model %d not loaded (state=%d flags=0x%x)", modelId,
                      (int)StreamingInfo(modelId).m_nLoadState, (unsigned)StreamingInfo(modelId).m_nFlags);
            return "null";
        }
        if (!(oldFlags & GAME_REQUIRED)) {
            CStreaming::SetModelIsDeletable(modelId);
            CStreaming::SetModelTxdIsDeletable(modelId);
        }

        auto* mi = CModelInfo::GetModelInfo(modelId);
        if (!mi) { BridgeLog("vehicle_spawn: no model info for %d", modelId); return "null"; }
        if (mi->GetModelType() != MODEL_INFO_VEHICLE) {
            BridgeLog("vehicle_spawn: model %d info type=%d", modelId, (int)mi->GetModelType());
            return "null";
        }
        auto* vmi = reinterpret_cast<CVehicleModelInfo*>(mi);
        BridgeLog("vehicle_spawn: model %d vtype=%d", modelId, (int)vmi->m_nVehicleType);

        CVector pos = player->TransformFromObjectSpace({ ox, oy, -1.0f });
        float heading = player->GetHeading();

        CVehicle* veh = nullptr;
        switch (vmi->m_nVehicleType) {
            case VEHICLE_BMX:        veh = new CBmx(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_BIKE:       veh = new CBike(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_QUAD:       veh = new CQuadBike(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_AUTOMOBILE: veh = new CAutomobile(modelId, eVehicleCreatedBy::RANDOM_VEHICLE, true); break;
            case VEHICLE_MTRUCK:     veh = new CMonsterTruck(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_TRAILER:    veh = new CTrailer(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_BOAT:       veh = new CBoat(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_HELI:       veh = new CHeli(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_PLANE:      veh = new CPlane(modelId, eVehicleCreatedBy::RANDOM_VEHICLE); break;
            case VEHICLE_TRAIN:
                veh = new CTrain(modelId, eVehicleCreatedBy::RANDOM_VEHICLE);
                reinterpret_cast<CTrain*>(veh)->m_nTrainFlags.bNotOnARailRoad = true;
                break;
            default: break;
        }
        if (!veh) { BridgeLog("vehicle_spawn: allocation returned null for model %d", modelId); return "null"; }

        pos.z += veh->GetHeightAboveRoad();
        veh->SetOrientation(0.f, 0.f, heading);
        veh->Teleport(pos);
        // Teleport adds cars/bikes/boats to the world, but trains can remain
        // outside the world until explicitly added.
        if (vmi->m_nVehicleType == VEHICLE_TRAIN) CWorld::Add(veh);
        veh->m_nStatus = eEntityStatus::STATUS_ABANDONED;
        veh->bEngineOn = false;
        veh->m_eDoorLock = DOORLOCK_UNLOCKED;

        switch (veh->m_nVehicleClass) {
            case VEHICLE_BIKE:
                reinterpret_cast<CBike*>(veh)->bOnSideStand = true;
                reinterpret_cast<CBike*>(veh)->PlaceOnRoadProperly();
                break;
            case VEHICLE_AUTOMOBILE:
                reinterpret_cast<CAutomobile*>(veh)->PlaceOnRoadProperly();
                break;
        }

        veh->UpdateRwMatrix();
        CTheScripts::ClearSpaceForMissionEntity(veh->GetPosition(), veh);
        veh->ProcessControl();

        int handle = VehicleToHandle(veh);
        std::ostringstream o;
        o << "{\"handle\":" << handle << ",\"modelId\":" << modelId << "}";
        return o.str();
    }

    if (cmd == "vehicle_get") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        std::ostringstream o;
        o << "{"
          << "\"handle\":" << VehicleToHandle(veh) << ","
          << "\"modelId\":" << veh->m_nModelIndex << ","
          << "\"health\":" << fmtf(veh->m_fHealth) << ","
          << "\"speed\":" << fmtf(veh->m_vecMoveSpeed.Magnitude() * 50.0f) << ","
          << "\"gear\":" << (int)veh->m_nCurrentGear << ","
          << "\"doorLock\":" << (int)veh->m_eDoorLock << ","
          << "\"primaryColor\":" << (int)veh->m_nPrimaryColor << ","
          << "\"secondaryColor\":" << (int)veh->m_nSecondaryColor << ","
          << "\"engineOn\":" << (veh->bEngineOn ? "true" : "false") << ","
          << "\"driverHandle\":" << (veh->m_pDriver ? PedToHandle(veh->m_pDriver) : -1) << ","
          << "\"nitroBoosts\":" << (int)veh->m_nNitroBoosts << ","
          << "\"hasNitro\":" << (veh->m_nHandlingFlags.bNosInst ? "true" : "false") << ","
          << "\"hasHydraulics\":" << (veh->m_nHandlingFlags.bHydraulicInst ? "true" : "false") << ","
          << "\"hasStereo\":" << (veh->bUpgradedStereo ? "true" : "false") << ","
          << "\"upgrades\":[";
        bool firstUpgrade = true;
        for (int i = 0; i < 15; ++i) {
            const int upgrade = (int)veh->m_anUpgrades[i];
            if (upgrade <= 0) continue;
            if (!firstUpgrade) o << ",";
            o << upgrade;
            firstUpgrade = false;
        }
        o << "]}";
        return o.str();
    }

    if (cmd == "vehicle_set") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        if (jsonHasKey(json, "health"))   veh->m_fHealth = (float)jsonGetNum(json, "health");
        if (jsonHasKey(json, "doorLock")) veh->m_eDoorLock = (eDoorLock)(int)jsonGetNum(json, "doorLock");
        if (jsonHasKey(json, "engine"))   veh->bEngineOn = jsonGetBool(json, "engine");
        if (jsonHasKey(json, "dirtLevel")) veh->m_fDirtLevel = (float)jsonGetNum(json, "dirtLevel");
        if (jsonHasKey(json, "alarm")) veh->m_nAlarmState = (unsigned short)jsonGetNum(json, "alarm");
        return "{}";
    }

    if (cmd == "vehicle_set_color") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        int col1 = (int)jsonGetNum(json, "primaryColor");
        int col2 = (int)jsonGetNum(json, "secondaryColor", col1);
        veh->m_nPrimaryColor = (unsigned char)col1;
        veh->m_nSecondaryColor = (unsigned char)col2;
        return "{}";
    }

    if (cmd == "vehicle_tune") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        int modId = (int)jsonGetNum(json, "upgradeModelId");
        CStreaming::RequestModel(modId, GAME_REQUIRED);
        CStreaming::LoadAllRequestedModels(false);
        plugin::scripting::CallCommandById((unsigned int)COMMAND_ADD_VEHICLE_MOD, veh, modId);
        CStreaming::SetModelIsDeletable(modId);
        return "{}";
    }

    if (cmd == "vehicle_pop_tire") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        int tire = (int)jsonGetNum(json, "tireIndex", 0);
        veh->BurstTyre((unsigned char)tire, true);
        return "{}";
    }

    if (cmd == "vehicle_set_door_state") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        int doorId = (int)jsonGetNum(json, "doorId");
        float ratio = (float)jsonGetNum(json, "ratio", 1.0f);
        veh->OpenDoor(nullptr, doorId, (eDoors)doorId, ratio, true);
        return "{}";
    }

    if (cmd == "vehicle_remove") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) throw BridgeError("BAD_HANDLE", "vehicle not found");
        if (veh == FindPlayerVehicle(0, false) || veh->m_pDriver == FindPlayerPed(0)) return "{\"error\":\"cannot remove the vehicle CJ is in\"}";
        if (veh->m_pDriver) veh->RemoveDriver(false);
        for (int i = 0; i < 8; i++) {
            if (veh->m_apPassengers[i]) veh->RemovePassenger(veh->m_apPassengers[i]);
        }
        CWorld::Remove(veh);
        CWorld::RemoveReferencesToDeletedObject(veh);
        delete veh;
        return "{}";
    }

    if (cmd == "vehicle_teleport") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        CVector pos = { (float)jsonGetNum(json, "x"), (float)jsonGetNum(json, "y"), (float)jsonGetNum(json, "z") };
        pos.z += veh->GetHeightAboveRoad();
        veh->Teleport(pos, false);
        return "{}";
    }

    if (cmd == "vehicle_fix") {
        CVehicle* veh = jsonHasKey(json, "handle")
            ? HandleToVehicle((int)jsonGetNum(json, "handle"))
            : FindPlayerVehicle(0, false);
        if (!veh) return "null";
        veh->m_fHealth = 1000.0f;
        veh->SetOrientation(0.0f, 0.0f, veh->GetHeading());
        veh->UpdateRwMatrix();
        veh->Fix();
        return "{}";
    }

    // ==========================================
    // PED
    // ==========================================
    if (cmd == "ped_spawn") {
        CPlayerPed* player = FindPlayerPed(0);
        if (!player) return "null";
        int modelId = (int)jsonGetNum(json, "modelId");
        float ox = (float)jsonGetNum(json, "offsetX", 3.0);
        float oy = (float)jsonGetNum(json, "offsetY", 0.0);
        int pedType = (int)jsonGetNum(json, "pedType", 4);

        CStreaming::RequestModel(modelId, 0);
        CStreaming::LoadAllRequestedModels(false);
        if (!IsModelLoadedByBridge(modelId)) return "null";

        CVector pos = player->TransformFromObjectSpace({ ox, oy, -1.0f });
        pos.z += 1.0f;

        CWorld::ClearExcitingStuffFromArea(pos, 2.0f, false);

        int safePedType = (pedType >= 0 && pedType <= 23) ? pedType : 4;
        auto* ped = new CCivilianPed((ePedType)safePedType, modelId);
        if (!ped) return "null";
        float heading = player->GetHeading() + plugin::DegToRad(180.0f);
        ped->SetPosition(pos.x, pos.y, pos.z);
        ped->SetHeading(heading);
        ped->m_fHeadingCurrent = ped->m_fHeadingGoal = heading;
        ped->GetMatrix().UpdateRW();

        if (ped->m_pRwClump)
            RpAnimBlendClumpUpdateAnimations(ped->m_pRwClump, CTimer::ms_fTimeStep);

        ped->m_fContactSurfaceBrightness = 0.5f;
        CTheScripts::ClearSpaceForMissionEntity(ped->GetPosition(), ped);
        CWorld::Add(ped);
        CStreaming::SetModelIsDeletable(modelId);

        int handle = PedToHandle(ped);
        std::ostringstream o;
        o << "{\"handle\":" << handle << ",\"modelId\":" << modelId << "}";
        return o.str();
    }

    if (cmd == "ped_get") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) return "null";
        CVector pos = ped->GetPosition();
        std::ostringstream o;
        o << "{"
          << "\"x\":" << fmtf(pos.x) << ","
          << "\"y\":" << fmtf(pos.y) << ","
          << "\"z\":" << fmtf(pos.z) << ","
          << "\"health\":" << fmtf(ped->m_fHealth) << ","
          << "\"armour\":" << fmtf(ped->m_fArmour) << ","
          << "\"modelId\":" << ped->m_nModelIndex << ","
          << "\"alive\":" << (ped->IsAlive() ? "true" : "false")
          << "}";
        return o.str();
    }

    if (cmd == "ped_set") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) return "null";
        if (jsonHasKey(json, "health")) ped->m_fHealth = (float)jsonGetNum(json, "health");
        if (jsonHasKey(json, "armour")) ped->m_fArmour = (float)jsonGetNum(json, "armour");
        return "{}";
    }

    if (cmd == "ped_remove") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) throw BridgeError("BAD_HANDLE", "ped not found");
        if (ped == FindPlayerPed(0)) return "{\"error\":\"cannot remove the player\"}";
        if (ped->m_pIntelligence) ped->m_pIntelligence->m_TaskMgr.FlushImmediately();
        if (ped->m_pVehicle) {
            if (ped->m_pVehicle->m_pDriver == ped) ped->m_pVehicle->RemoveDriver(false);
            else ped->m_pVehicle->RemovePassenger(ped);
        }
        CWorld::Remove(ped);
        CWorld::RemoveReferencesToDeletedObject(ped);
        delete ped;
        return "{}";
    }

    if (cmd == "ped_teleport") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) return "null";
        CVector pos = { (float)jsonGetNum(json, "x"), (float)jsonGetNum(json, "y"), (float)jsonGetNum(json, "z") };
        ped->Teleport(pos, false);
        return "{}";
    }

    if (cmd == "ped_give_weapon") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) return "null";
        int wt = (int)jsonGetNum(json, "weaponType");
        int ammo = (int)jsonGetNum(json, "ammo", 100);
        bool setActive = jsonGetBool(json, "setActive", true);

        CWeaponInfo* wi = CWeaponInfo::GetWeaponInfo((eWeaponType)wt);
        if (!wi || wi->m_nModelId <= 0) return "{\"error\":\"invalid weaponType\"}";
        int modelId = wi->m_nModelId;
        unsigned char oldFlags = StreamingInfo(modelId).m_nFlags;
        CStreaming::RequestModel(modelId, GAME_REQUIRED);
        CStreaming::LoadAllRequestedModels(false);
        if (StreamingInfo(modelId).m_nLoadState != LOADSTATE_LOADED)
            return "{\"error\":\"weapon model failed to load\"}";
        if (!(oldFlags & GAME_REQUIRED)) {
            CStreaming::SetModelIsDeletable(modelId);
            CStreaming::SetModelTxdIsDeletable(modelId);
        }

        ped->GiveWeapon((eWeaponType)wt, ammo, true);
        if (setActive) ped->SetCurrentWeapon((eWeaponType)wt);
        return "{}";
    }

    if (cmd == "ped_set_task") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped || !ped->m_pIntelligence) throw BridgeError("BAD_HANDLE", "ped not found");
        std::string task = jsonGetStr(json, "task");
        CPlayerPed* player = FindPlayerPed(0);

        CTask* t = nullptr;
        if (task == "wander") {
            t = new CTaskComplexWanderStandard(PEDMOVE_WALK, 0, true);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_DEFAULT, true);
        } else if (task == "follow_player") {
            if (!player) throw BridgeError("NOT_IN_GAME", "player ped not ready");
            t = new CTaskComplexSeekEntityMove(player, 60000, 1000, 3.0f, 5.0f, 1.0f, false, true);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_DEFAULT, true);
        } else if (task == "attack_player") {
            if (!player) throw BridgeError("NOT_IN_GAME", "player ped not ready");
            t = new CTaskComplexKillPedOnFoot(player, -1, 0, 0, 100, 0);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else if (task == "flee_player") {
            if (!player) throw BridgeError("NOT_IN_GAME", "player ped not ready");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_TASK_FLEE_CHAR, ped, player);
        } else if (task == "hands_up") {
            t = new CTaskSimpleStandStill(60000, false, false, 4.0f);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else if (task == "enter_vehicle") {
            if (!jsonHasKey(json, "vehicleHandle")) throw BridgeError("BAD_ARGUMENT", "vehicleHandle is required for enter_vehicle");
            CVehicle* veh = HandleToVehicle((int)jsonGetNum(json, "vehicleHandle"));
            if (!veh) throw BridgeError("BAD_HANDLE", "vehicleHandle not found");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_TASK_ENTER_CAR_AS_DRIVER, ped, veh);
        } else if (task == "leave_vehicle") {
            if (!ped->bInVehicle || !ped->m_pVehicle)
                throw BridgeError("BAD_STATE", "ped is not in a vehicle");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_TASK_LEAVE_ANY_CAR, ped);
        } else if (task == "drive_to") {
            if (!jsonHasKey(json, "vehicleHandle")) throw BridgeError("BAD_ARGUMENT", "vehicleHandle is required for drive_to");
            CVehicle* veh = HandleToVehicle((int)jsonGetNum(json, "vehicleHandle"));
            if (!veh) throw BridgeError("BAD_HANDLE", "vehicleHandle not found");
            if (!ped->bInVehicle || ped->m_pVehicle != veh)
                throw BridgeError("BAD_STATE", "ped is not in the specified vehicle");
            float tx = (float)jsonGetNum(json, "x");
            float ty = (float)jsonGetNum(json, "y");
            float tz = (float)jsonGetNum(json, "z");
            float spd = (float)jsonGetNum(json, "speed", 20.0);
            plugin::scripting::CallCommandById((unsigned int)COMMAND_TASK_CAR_DRIVE_TO_COORD, ped, veh, tx, ty, tz, spd, 0, 0, 0);
        } else if (task == "duck") {
            t = new CTaskSimpleDuck(DUCK_STANDALONE, 10000);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else if (task == "jetpack") {
            t = new CTaskSimpleJetPack();
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else if (task == "play_anim") {
            std::string animName = jsonGetStr(json, "animName");
            std::string animLib  = jsonGetStr(json, "animLib", "ped");
            int animTime = (int)jsonGetNum(json, "animTime", 5000);
            if (animName.empty()) throw BridgeError("BAD_ARGUMENT", "animName required");
            int blockIndex = CAnimManager::GetAnimationBlockIndex(animLib.c_str());
            if (blockIndex < 0 || blockIndex >= CAnimManager::ms_numAnimBlocks)
                throw BridgeError("ANIM_BLOCK_NOT_FOUND", "animation block not found: " + animLib);
            CAnimBlock* block = &CAnimManager::ms_aAnimBlocks[blockIndex];
            if (!block->bLoaded) {
                // IFP streaming model IDs are RESOURCE_ID_IFP (25575) + block index
                // (gta-reversed Streaming.h IFPToModelId).
                CStreaming::RequestModel(25575 + blockIndex, GAME_REQUIRED | KEEP_IN_MEMORY | PRIORITY_REQUEST);
                CStreaming::LoadAllRequestedModels(false);
                if (!block->bLoaded) {
                    CStreaming::LoadAllRequestedModels(true);
                }
            }
            if (!block->bLoaded)
                throw BridgeError("ANIM_BLOCK_NOT_LOADED", "animation block failed to load: " + animLib);
            if (CAnimManager::GetNumRefsToAnimBlock(blockIndex) == 0) CAnimManager::AddAnimBlockRef(blockIndex);
            t = new CTaskSimpleRunNamedAnim(animName.c_str(), animLib.c_str(), 0, 4.0f, animTime, false, false, false, false);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else if (task == "die") {
            t = new CTaskComplexDie(WEAPONTYPE_UNARMED, 0, ANIM_DEFAULT_KO_SKID_FRONT, 4.0f, 1.0f, false, false, 0, false);
            ped->m_pIntelligence->m_TaskMgr.SetTask(t, TASK_PRIMARY_PRIMARY, true);
        } else {
            throw BridgeError("BAD_ARGUMENT", "unknown task or missing parameters");
        }
        return "{}";
    }

    if (cmd == "ped_clear_tasks") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped || !ped->m_pIntelligence) return "null";
        ped->m_pIntelligence->m_TaskMgr.ClearTaskEventResponse();
        plugin::scripting::CallCommandById((unsigned int)COMMAND_CLEAR_CHAR_TASKS, ped);
        return "{}";
    }

    if (cmd == "ped_resurrect") {
        CPed* ped = HandleToPed((int)jsonGetNum(json, "handle"));
        if (!ped) return "null";
        ped->m_fHealth = 100.0f;
        ped->SetPedState(PEDSTATE_IDLE);
        return "{}";
    }

    // ==========================================
    // CAMERA
    // ==========================================
    if (cmd == "camera_get") {
        CVector pos = TheCamera.GetPosition();
        CVector front = TheCamera.m_mCameraMatrix.GetForward();
        std::ostringstream o;
        o << "{"
          << "\"x\":" << fmtf(pos.x) << ","
          << "\"y\":" << fmtf(pos.y) << ","
          << "\"z\":" << fmtf(pos.z) << ","
          << "\"frontX\":" << fmtf(front.x) << ","
          << "\"frontY\":" << fmtf(front.y) << ","
          << "\"frontZ\":" << fmtf(front.z) << ","
          << "\"fov\":" << fmtf(TheCamera.FindCamFOV()) << ","
          << "\"activeCam\":" << (int)TheCamera.m_nActiveCam
          << "}";
        return o.str();
    }

    if (cmd == "camera_set_pos") {
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        plugin::scripting::CallCommandById((unsigned int)COMMAND_SET_FIXED_CAMERA_POSITION, x, y, z, 0.0f, 0.0f, 0.0f);
        if (jsonHasKey(json, "targetX") && jsonHasKey(json, "targetY") && jsonHasKey(json, "targetZ")) {
            float tx = (float)jsonGetNum(json, "targetX");
            float ty = (float)jsonGetNum(json, "targetY");
            float tz = (float)jsonGetNum(json, "targetZ");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_POINT_CAMERA_AT_POINT, tx, ty, tz, 2);
        }
        return "{}";
    }

    if (cmd == "camera_point_at") {
        if (jsonHasKey(json, "pedHandle")) {
            CPed* ped = HandleToPed((int)jsonGetNum(json, "pedHandle"));
            if (!ped) throw BridgeError("BAD_HANDLE", "pedHandle not found");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_POINT_CAMERA_AT_CHAR, ped, 2, 2);
        } else if (jsonHasKey(json, "vehicleHandle")) {
            CVehicle* veh = HandleToVehicle((int)jsonGetNum(json, "vehicleHandle"));
            if (!veh) throw BridgeError("BAD_HANDLE", "vehicleHandle not found");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_POINT_CAMERA_AT_CAR, veh, 2, 2);
        } else {
            float x = (float)jsonGetNum(json, "x");
            float y = (float)jsonGetNum(json, "y");
            float z = (float)jsonGetNum(json, "z");
            plugin::scripting::CallCommandById((unsigned int)COMMAND_POINT_CAMERA_AT_POINT, x, y, z, 2);
        }
        return "{}";
    }

    if (cmd == "camera_restore") {
        plugin::scripting::CallCommandById((unsigned int)COMMAND_RESTORE_CAMERA_JUMPCUT);
        return "{}";
    }

    if (cmd == "camera_fade") {
        float dur = (float)jsonGetNum(json, "duration", 1.0f);
        std::string dir = jsonGetStr(json, "direction", "in");
        short flag = (dir == "out") ? 0 : 1;
        TheCamera.Fade(dur, flag);
        return "{}";
    }

    if (cmd == "camera_shake") {
        float force = (float)jsonGetNum(json, "intensity", 1.0f);
        TheCamera.AddShakeSimple(2.0f, 0, force);
        return "{}";
    }

    if (cmd == "camera_set_mode") {
        short mode = (short)jsonGetNum(json, "mode", 4);
        TheCamera.m_nModeToGoTo = mode;
        return "{}";
    }

    // ==========================================
    // AUDIO & RADIO
    // ==========================================
    if (cmd == "audio_play_sound") {
        int soundId = (int)jsonGetNum(json, "soundId");
        float vol = (float)jsonGetNum(json, "volume", 1.0f);
        AudioEngine.ReportFrontendAudioEvent(soundId, vol, 1.0f);
        return "{}";
    }

    if (cmd == "audio_set_radio") {
        int station = (int)jsonGetNum(json, "stationId");
        require(IsKnownRadioId(station), "BAD_ARGUMENT", "stationId must be a known eRadioID 0..13 (see sdk_lookup radio)");
        AudioEngine.RetuneRadio((char)station);
        return "{\"stationId\":" + std::to_string(station) + "}";
    }

    // ==========================================
    // WORLD, OBJECTS, PICKUPS, FIRES
    // ==========================================
    if (cmd == "world_set_time") {
        int hour = (int)jsonGetNum(json, "hour");
        int minute = (int)jsonGetNum(json, "minute", 0);
        CClock::ms_nGameClockHours = (unsigned char)hour;
        CClock::ms_nGameClockMinutes = (unsigned char)minute;
        return "{}";
    }

    if (cmd == "world_get_time") {
        std::ostringstream o;
        o << "{\"hour\":" << (int)CClock::ms_nGameClockHours
          << ",\"minute\":" << (int)CClock::ms_nGameClockMinutes << "}";
        return o.str();
    }

    if (cmd == "world_set_weather") {
        int wid = (int)jsonGetNum(json, "weatherId");
        require(IsKnownWeatherId(wid), "BAD_ARGUMENT", "weatherId must be a known eWeatherType 0..20 (see sdk_lookup weather)");
        CWeather::ForceWeatherNow((short)wid);
        return "{}";
    }

    if (cmd == "world_set_timescale") {
        float scale = (float)jsonGetNum(json, "scale", 1.0);
        if (scale < 0.0f) scale = 0.0f;
        if (scale > 10.0f) scale = 10.0f;
        CTimer::ms_fTimeScale = scale;
        return "{\"applied\":" + fmtf(scale) + "}";
    }

    if (cmd == "world_set_gravity") {
        float g = (float)jsonGetNum(json, "gravity", 0.008f);
        *reinterpret_cast<float*>(0x863984) = g;
        return "{\"gravity\":" + fmtf(g) + "}";
    }

    if (cmd == "world_set_traffic_density") {
        float m = (float)jsonGetNum(json, "multiplier", 1.0f);
        *reinterpret_cast<float*>(0x8A5B20) = m;
        return "{\"multiplier\":" + fmtf(m) + "}";
    }

    if (cmd == "world_set_ped_density") {
        float m = (float)jsonGetNum(json, "multiplier", 1.0f);
        *reinterpret_cast<float*>(0x8D2530) = m;
        return "{\"multiplier\":" + fmtf(m) + "}";
    }

    if (cmd == "world_explosion") {
        CVector pos = { (float)jsonGetNum(json, "x"), (float)jsonGetNum(json, "y"), (float)jsonGetNum(json, "z") };
        int type = (int)jsonGetNum(json, "type", 0);
        CExplosion::AddExplosion(nullptr, nullptr, (eExplosionType)type, pos, 0, 1, 1.0f, 1);
        return "{}";
    }

    if (cmd == "world_create_object") {
        int modelId = (int)jsonGetNum(json, "modelId");
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");

        CStreaming::RequestModel(modelId, GAME_REQUIRED);
        CStreaming::LoadAllRequestedModels(false);
        if (!IsModelLoadedByBridge(modelId)) return "null";

        CObject* obj = CObject::Create(modelId);
        if (!obj) return "null";
        obj->SetPosition(x, y, z);
        obj->UpdateRwMatrix();
        CWorld::Add(obj);
        CStreaming::SetModelIsDeletable(modelId);

        int handle = ObjectToHandle(obj);
        return "{\"handle\":" + std::to_string(handle) + ",\"modelId\":" + std::to_string(modelId) + "}";
    }

    if (cmd == "world_remove_object") {
        int handle = (int)jsonGetNum(json, "handle");
        CObject* obj = HandleToObject(handle);
        if (!obj) return "null";
        CWorld::Remove(obj);
        delete obj;
        return "{}";
    }

    if (cmd == "world_create_pickup") {
        int modelId = (int)jsonGetNum(json, "modelId", 0);
        int weaponType = (int)jsonGetNum(json, "weaponType", 0);
        int ammo = (int)jsonGetNum(json, "ammo", 100);
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        int pType = (int)jsonGetNum(json, "pickupType", 3);

        int pHandle = -1;
        if (weaponType > 0) {
            pHandle = CPickups::GenerateNewOne_WeaponType({ x, y, z }, (eWeaponType)weaponType, (unsigned char)pType, ammo, false, nullptr);
        } else {
            CStreaming::RequestModel(modelId, GAME_REQUIRED);
            CStreaming::LoadAllRequestedModels(false);
            pHandle = CPickups::GenerateNewOne({ x, y, z }, modelId, (unsigned char)pType, ammo, 0, false, nullptr);
            CStreaming::SetModelIsDeletable(modelId);
        }
        return "{\"handle\":" + std::to_string(pHandle) + "}";
    }

    if (cmd == "world_remove_pickup") {
        int handle = (int)jsonGetNum(json, "handle");
        CPickups::RemovePickUp(handle);
        return "{}";
    }

    if (cmd == "world_create_fire") {
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        float size = (float)jsonGetNum(json, "size", 1.0f);
        gFireManager.StartFire({ x, y, z }, size, 0, nullptr, 10000, 1, 0);
        return "{}";
    }

    if (cmd == "world_extinguish_fires") {
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        float radius = (float)jsonGetNum(json, "radius", 25.0f);
        gFireManager.ExtinguishPoint({ x, y, z }, radius);
        return "{}";
    }

    if (cmd == "radar_blips") {
        if (!CRadar::ms_RadarTrace) return "null";
        std::ostringstream o;
        o << "{\"blips\":[";
        bool first = true;
        for (unsigned int i = 0; i < MAX_RADAR_TRACES; i++) {
            const tRadarTrace& b = CRadar::ms_RadarTrace[i];
            if (!b.m_bInUse) continue;
            if (!first) o << ",";
            o << "{\"index\":" << i
              << ",\"type\":" << (int)b.m_nBlipType
              << ",\"x\":" << fmtf(b.m_vecPos.x)
              << ",\"y\":" << fmtf(b.m_vecPos.y)
              << ",\"z\":" << fmtf(b.m_vecPos.z)
              << ",\"colour\":" << b.m_nColour
              << ",\"sprite\":" << (int)b.m_nRadarSprite
              << ",\"size\":" << (int)b.m_nBlipSize
              << ",\"shortRange\":" << (b.m_bShortRange ? "true" : "false")
              << ",\"entityHandle\":" << b.m_nEntityHandle
              << "}";
            first = false;
        }
        o << "]}";
        return o.str();
    }

    if (cmd == "radar_add_blip") {
        float x = (float)jsonGetNum(json, "x");
        float y = (float)jsonGetNum(json, "y");
        float z = (float)jsonGetNum(json, "z");
        int color = (int)jsonGetNum(json, "color", 2);
        int sprite = (int)jsonGetNum(json, "sprite", 0);
        int blip = CRadar::SetCoordBlip(BLIP_COORD, { x, y, z }, color, BLIP_DISPLAY_BOTH, nullptr);
        if (sprite > 0) CRadar::SetBlipSprite(blip, sprite);
        return "{\"blipIndex\":" + std::to_string(blip) + "}";
    }

    if (cmd == "radar_remove_blip") {
        int blip = (int)jsonGetNum(json, "blipIndex");
        CRadar::ClearBlip(blip);
        return "{}";
    }

    if (cmd == "world_pool_dump") {
        if (!CPools::ms_pPedPool || !CPools::ms_pVehiclePool) return "null";
        float radius = (float)jsonGetNum(json, "radius", 50.0);
        CPlayerPed* player = FindPlayerPed(0);
        CVector origin = player ? player->GetPosition() : CVector(0, 0, 0);
        float r2 = radius * radius;

        std::ostringstream o;
        o << "{\"peds\":[";
        bool first = true;
        for (auto* ped : CPools::ms_pPedPool) {
            if (ped == (CPed*)player) continue;
            CVector d = ped->GetPosition() - origin;
            if (d.x*d.x + d.y*d.y + d.z*d.z > r2) continue;
            CVector p = ped->GetPosition();
            if (!first) o << ",";
            o << "{\"handle\":" << PedToHandle(ped)
              << ",\"modelId\":" << ped->m_nModelIndex
              << ",\"x\":" << fmtf(p.x)
              << ",\"y\":" << fmtf(p.y)
              << ",\"z\":" << fmtf(p.z)
              << ",\"health\":" << fmtf(ped->m_fHealth)
              << "}";
            first = false;
        }
        o << "],\"vehicles\":[";
        first = true;
        for (auto* veh : CPools::ms_pVehiclePool) {
            CVector d = veh->GetPosition() - origin;
            if (d.x*d.x + d.y*d.y + d.z*d.z > r2) continue;
            CVector p = veh->GetPosition();
            if (!first) o << ",";
            o << "{\"handle\":" << VehicleToHandle(veh)
              << ",\"modelId\":" << veh->m_nModelIndex
              << ",\"x\":" << fmtf(p.x)
              << ",\"y\":" << fmtf(p.y)
              << ",\"z\":" << fmtf(p.z)
              << ",\"health\":" << fmtf(veh->m_fHealth)
              << "}";
            first = false;
        }
        o << "]}";
        return o.str();
    }

    // ==========================================
    // CHEATS
    // ==========================================
    if (cmd == "game_cheat") {
        std::string name = jsonGetStr(json, "cheat");
        if (name == "health_armour_money") {
            CCheat::MoneyArmourHealthCheat();
        } else if (name == "weapon1") {
            CCheat::m_aCheatFunctions[CHEAT_WEAPON_SET1]();
        } else if (name == "weapon2") {
            CCheat::m_aCheatFunctions[CHEAT_WEAPON_SET2]();
        } else if (name == "weapon3") {
            CCheat::m_aCheatFunctions[CHEAT_WEAPON_SET3]();
        } else if (name == "jetpack") {
            CCheat::JetpackCheat();
        } else if (name == "parachute") {
            CCheat::ParachuteCheat();
        } else if (name == "never_wanted") {
            CCheat::NotWantedCheat();
        } else if (name == "six_stars") {
            CCheat::m_aCheatFunctions[CHEAT_SIX_WANTED_STARS]();
        } else if (name == "clear_wanted") {
            CCheat::m_aCheatFunctions[CHEAT_CLEAR_WANTED_LEVEL]();
        } else if (name == "infinite_ammo") {
            CCheat::m_aCheatFunctions[CHEAT_INFINITE_AMMO]();
        } else if (name == "infinite_health") {
            CCheat::m_aCheatFunctions[CHEAT_INFINITE_HEALTH]();
        } else if (name == "blow_up_cars") {
            CCheat::BlowUpCarsCheat();
        } else if (name == "cars_fly") {
            CCheat::m_aCheatFunctions[CHEAT_CARS_FLY]();
        } else if (name == "cars_on_water") {
            CCheat::m_aCheatFunctions[CHEAT_CARS_ON_WATER]();
        } else if (name == "max_stamina") {
            CCheat::m_aCheatFunctions[CHEAT_MAX_STAMINA]();
        } else if (name == "max_muscle") {
            CCheat::MuscleCheat();
        } else if (name == "max_driving") {
            CCheat::m_aCheatFunctions[CHEAT_MAX_DRIVING_SKILLS]();
        } else if (name == "hitman_weapons") {
            CCheat::m_aCheatFunctions[CHEAT_HITMAN_LEVEL_FOR_ALL_WEAPONS]();
        } else {
            return "{\"error\":\"unknown cheat name\"}";
        }
        return "{\"cheat\":" + jsonStr(name) + ",\"applied\":true}";
    }

    // ==========================================
    // SCRIPT & SCM COMMAND EXECUTION
    // ==========================================
    if (cmd == "script_call_opcode") {
        int opcode = (int)jsonGetNum(json, "opcode");
        require(opcode >= 0 && opcode <= 0xFFFF, "BAD_ARGUMENT", "opcode must be 0..65535");
        std::string argTypes = jsonGetStringArrayJoined(json, "types");
        std::string argValues = jsonGetStringArrayJoined(json, "values");
        std::string outputTypes = jsonGetStringArrayJoined(json, "outputs");

        DynScriptCode code((short)opcode);
        std::vector<std::string> typeList, valueList, outputList;
        auto splitCsv = [](const std::string& s, std::vector<std::string>& out) {
            if (s.empty()) return;
            size_t start = 0;
            while (start <= s.size()) {
                size_t comma = s.find(',', start);
                std::string item = s.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                out.push_back(item);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        };
        splitCsv(argTypes, typeList);
        splitCsv(argValues, valueList);
        splitCsv(outputTypes, outputList);
        if (typeList.size() != valueList.size())
            throw BridgeError("BAD_ARGUMENT", "types and values must have the same number of comma-separated items");

        for (size_t i = 0; i < typeList.size(); i++) {
            const std::string& t = typeList[i];
            const std::string& v = valueList[i];
            if (t == "int") {
                char* end = nullptr;
                long parsed = strtol(v.c_str(), &end, 10);
                if (!end || *end != '\0') throw BridgeError("BAD_ARGUMENT", "invalid int argument: " + v);
                code.AddInt((int)parsed);
            } else if (t == "float") {
                char* end = nullptr;
                double parsed = strtod(v.c_str(), &end);
                if (!end || *end != '\0' || !std::isfinite(parsed)) throw BridgeError("BAD_ARGUMENT", "invalid float argument: " + v);
                code.AddFloat((float)parsed);
            } else if (t == "str") {
                code.AddString(v.c_str());
            } else if (t == "ped" || t == "veh" || t == "obj") {
                char* end = nullptr;
                int handle = (int)strtol(v.c_str(), &end, 10);
                if (!end || *end != '\0') throw BridgeError("BAD_ARGUMENT", "invalid handle argument: " + v);
                if (t == "ped") code.AddPed(HandleToPed(handle));
                else if (t == "veh") code.AddVehicle(HandleToVehicle(handle));
                else code.AddObject(HandleToObject(handle));
            } else {
                throw BridgeError("BAD_ARGUMENT", "unknown script argument type: " + t);
            }
        }

        struct OutputSlot { std::string type; int offset; };
        std::vector<OutputSlot> slots;
        int varOffset = 0;
        for (const auto& t : outputList) {
            bool isString = (t == "str" || t == "string");
            if (t != "int" && t != "float" && t != "ped" && t != "veh" && t != "obj" && !isString)
                throw BridgeError("BAD_ARGUMENT", "unknown script output type: " + t);
            int width = isString ? 4 : 1;
            if (varOffset + width > 28) throw BridgeError("BAD_ARGUMENT", "too many output variables (max 28 local slots)");
            code.AddLocalVar((unsigned short)varOffset, isString);
            slots.push_back({ t, varOffset });
            varOffset += width;
        }

        static CRunningScript script;
        memset(&script, 0, sizeof(CRunningScript));
        script.Init();
        strcpy_s(script.m_szName, "mcp-dyn");
        script.m_bIsMission = false;
        script.m_bUseMissionCleanup = false;
        script.m_bNotFlag = (opcode >> 15) & 1;
        script.m_pBaseIP = script.m_pCurrentIP = code.data;
        script.ProcessOneCommand();

        Json outputs = Json::array();
        for (const auto& slot : slots) {
            Json value = nullptr;
            if (slot.type == "int") value = script.m_aLocalVars[slot.offset].iParam;
            else if (slot.type == "float") {
                unsigned int bits = script.m_aLocalVars[slot.offset].uParam;
                float f = 0.0f;
                memcpy(&f, &bits, sizeof(f));
                value = f;
            } else if (slot.type == "str" || slot.type == "string") {
                char buf[17] = {};
                memcpy(buf, &script.m_aLocalVars[slot.offset], 16);
                value = std::string(buf);
            } else value = script.m_aLocalVars[slot.offset].iParam;
            outputs.push_back({{"type", slot.type}, {"value", value}});
        }
        bool cond = script.m_bCondResult ? true : false;
        return Json({{"opcode", opcode}, {"result", cond}, {"outputs", outputs}}).dump();
    }

    // ==========================================
    // VIDEO FRAME RECORDING (Present hook -> JPEG frames)
    // ==========================================
    if (cmd == "record_start") {
        std::string dir = jsonGetStr(json, "dir");
        require(!dir.empty(), "BAD_ARGUMENT", "dir required");
        int maxFrames = (int)jsonGetNum(json, "maxFrames", 0);
        {
            std::lock_guard<std::mutex> lk(g_recMutex);
            g_recDir = dir;
            g_recMaxFrames = maxFrames > 0 ? maxFrames : 0;
            g_recFrames = 0;
            g_recWidth = 0;
            g_recHeight = 0;
            g_recStartTick = GetTickCount64();
            g_recStopTick = 0;
            g_recError.clear();
            g_recActive = true;
        }
        if (!g_presentHooked) EnsurePresentHook();
        return Json({{"recording", true}, {"dir", dir}, {"maxFrames", maxFrames}}).dump();
    }
    if (cmd == "record_stop") {
        std::lock_guard<std::mutex> lk(g_recMutex);
        if (g_recActive && g_recStopTick == 0) g_recStopTick = GetTickCount64();
        g_recActive = false;
        const ULONGLONG endTick = g_recStopTick != 0 ? g_recStopTick : GetTickCount64();
        const double elapsedMs = g_recStartTick != 0 ? (double)(endTick - g_recStartTick) : 0.0;
        Json out = {
            {"frames", g_recFrames},
            {"width", g_recWidth},
            {"height", g_recHeight},
            {"dir", g_recDir},
            {"maxFrames", g_recMaxFrames},
            {"elapsedMs", elapsedMs},
        };
        if (!g_recError.empty()) out["error"] = g_recError;
        return out.dump();
    }
    if (cmd == "record_status") {
        std::lock_guard<std::mutex> lk(g_recMutex);
        Json out = {
            {"recording", g_recActive},
            {"frames", g_recFrames},
            {"width", g_recWidth},
            {"height", g_recHeight},
            {"dir", g_recDir},
            {"maxFrames", g_recMaxFrames},
        };
        if (g_recStartTick != 0) {
            const ULONGLONG endTick = g_recStopTick != 0 ? g_recStopTick : GetTickCount64();
            out["elapsedMs"] = (double)(endTick - g_recStartTick);
        }
        if (!g_recError.empty()) out["error"] = g_recError;
        return out.dump();
    }

    // ==========================================
    // HEADLESS SCREENSHOT (in-process D3D9 capture)
    // ==========================================
    if (cmd == "screenshot" || cmd == "frame_capture") {
        std::string path = jsonGetStr(json, "path");
        require(!path.empty(), "BAD_ARGUMENT", "path required");
        if (!g_presentHooked) EnsurePresentHook();
        if (g_deviceLost) throw BridgeError("DEVICE_LOST", "D3D9 device is lost; retry after reset");
        if (!g_presentHooked) throw BridgeError("CAPTURE_NOT_READY", "D3D9 device not ready");
        {
            std::lock_guard<std::mutex> lk(g_shotMutex);
            g_shotPath = path;
            g_shotCommandId = g_activeCommandId;
        }
        g_shotRequested = true;
        deferCurrentCommand();
        return "";
    }

    // ==========================================
    // MEMORY & KEYS
    // ==========================================
    if (cmd == "key_tap") {
        int vk = (int)jsonGetNum(json, "keyCode");
        int frames = (int)jsonGetNum(json, "frames", 2);
        require(frames >= 1 && frames <= 600, "BAD_ARGUMENT", "frames must be 1..600");
        require(vk >= 1 && vk <= 255, "BAD_ARGUMENT", "keyCode must be 1-255 (Windows VK_*)");
        if (g_keyFrames[vk].load() > 0) {
            // retrigger existing key state
        }
        g_keyFrames[vk].store(frames);
        DispatchKeyDown(vk);
        return Json({{"injected", true}, {"keyCode", vk}, {"frames", frames}}).dump();
    }

    if (cmd == "memory_read") {
        uintptr_t addr = (uintptr_t)jsonGetNum(json, "address");
        int size = (int)jsonGetNum(json, "size", 4);
        std::string type = jsonGetStr(json, "type", "hex");
        require(addr >= 0x10000, "BAD_ADDRESS", "address is invalid");
        require(size >= 1 && size <= 1024, "BAD_ARGUMENT", "size must be 1..1024");
        require(type == "hex" || type == "int32" || type == "float" || type == "string", "BAD_ARGUMENT", "unknown memory type");

        if (IsBadReadPtr(reinterpret_cast<void*>(addr), (size_t)size))
            throw BridgeError("BAD_ADDRESS", "address is not readable");

        if (type == "int32" && size >= 4) {
            int v = *reinterpret_cast<int*>(addr);
            return "{\"value\":" + std::to_string(v) + "}";
        }
        if (type == "float" && size >= 4) {
            float v = *reinterpret_cast<float*>(addr);
            return "{\"value\":" + fmtf(v) + "}";
        }
        if (type == "string") {
            char buf[1025] = {};
            memcpy(buf, reinterpret_cast<void*>(addr), size);
            return "{\"value\":" + jsonStr(std::string(buf, strnlen(buf, size))) + "}";
        }
        std::ostringstream o;
        o << "{\"value\":\"";
        unsigned char* p = reinterpret_cast<unsigned char*>(addr);
        for (int i = 0; i < size; i++) {
            if (i) o << " ";
            o << std::hex << std::setw(2) << std::setfill('0') << (int)p[i];
        }
        o << "\"}";
        return o.str();
    }

    if (cmd == "memory_write") {
        uintptr_t addr = (uintptr_t)jsonGetNum(json, "address");
        std::string type = jsonGetStr(json, "type");
        require(addr >= 0x10000, "BAD_ADDRESS", "address is invalid");
        require(type == "int32" || type == "float" || type == "bytes", "BAD_ARGUMENT", "unknown memory write type");

        size_t writeSize = 4;
        std::vector<uint8_t> bytes;
        if (type == "bytes") {
            std::string hex = jsonGetStr(json, "value");
            std::istringstream ss(hex);
            std::string tok;
            while (ss >> tok) {
                char* end = nullptr;
                long value = strtol(tok.c_str(), &end, 16);
                if (!end || *end != '\0' || value < 0 || value > 255)
                    throw BridgeError("BAD_ARGUMENT", "invalid byte token: " + tok);
                bytes.push_back((uint8_t)value);
            }
            require(!bytes.empty() && bytes.size() <= 256, "BAD_ARGUMENT", "bytes write must contain 1..256 bytes");
            writeSize = bytes.size();
        } else if (type == "int32") {
            int32_t v = (int32_t)jsonGetNum(json, "value");
            bytes.resize(4);
            memcpy(bytes.data(), &v, 4);
        } else {
            float v = (float)jsonGetNum(json, "value");
            bytes.resize(4);
            memcpy(bytes.data(), &v, 4);
        }

        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(addr), writeSize, PAGE_EXECUTE_READWRITE, &old))
            throw BridgeError("BAD_ADDRESS", "VirtualProtect failed for target range");
        memcpy(reinterpret_cast<void*>(addr), bytes.data(), writeSize);
        DWORD ignored = 0;
        VirtualProtect(reinterpret_cast<void*>(addr), writeSize, old, &ignored);
        return Json({{"bytesWritten", writeSize}}).dump();
    }

    if (cmd == "memory_nop") {
        uintptr_t addr = (uintptr_t)jsonGetNum(json, "address");
        size_t size = (size_t)jsonGetNum(json, "size", 1);
        require(addr >= 0x10000 && size >= 1 && size <= 128, "BAD_ARGUMENT", "address/size out of range");
        plugin::patch::Nop(addr, size, true);
        return Json({{"nopBytes", size}}).dump();
    }

    if (cmd == "plugin_load" || cmd == "plugin_unload" || cmd == "plugin_reload") {
        // Mutating plugin event lists inside the gameProcessEvent dispatch would
        // invalidate the list std::for_each is currently iterating. Defer to drawingEvent.
        DeferredPluginAction action{ g_activeCommandId, "", "", "" };
        if (cmd == "plugin_load") {
            action.kind = "load";
            action.path = jsonGetStr(json, "path");
            require(!action.path.empty(), "BAD_ARGUMENT", "path required");
        } else if (cmd == "plugin_unload") {
            action.kind = "unload";
            action.name = jsonGetStr(json, "pluginName");
            require(!action.name.empty(), "BAD_ARGUMENT", "pluginName required");
        } else {
            action.kind = "reload";
            action.name = jsonGetStr(json, "pluginName");
            action.path = jsonGetStr(json, "path", action.name);
            require(!(action.name.empty() && action.path.empty()), "BAD_ARGUMENT", "pluginName or path required");
            if (action.name.empty()) action.name = ModuleBaseName(action.path);
        }
        QueuePluginAction(action);
        deferCurrentCommand();
        return "";
    }

    if (cmd == "plugin_log_read") {
        std::string name = jsonGetStr(json, "pluginName");
        bool clear = jsonGetBool(json, "clear", false);
        require(!name.empty(), "BAD_ARGUMENT", "pluginName required");

        HMODULE hMod = ResolveLoadedModule(name);
        if (!hMod) throw BridgeError("MODULE_NOT_LOADED", "module not loaded: " + name);

        char*  pLog = reinterpret_cast<char*>(GetProcAddress(hMod, "GtaMcpDebugLog"));
        int*   pLen = reinterpret_cast<int*>(GetProcAddress(hMod, "GtaMcpDebugLen"));
        if (!pLog || !pLen) throw BridgeError("NO_DEBUG_LOG", "GtaMcpDebugLog/GtaMcpDebugLen not exported");
        if (IsBadReadPtr(pLen, sizeof(int)) || IsBadReadPtr(pLog, 1))
            throw BridgeError("BAD_PLUGIN_LOG", "debug log export is unreadable");
        int len = *pLen;
        if (len < 0) throw BridgeError("BAD_PLUGIN_LOG", "negative GtaMcpDebugLen rejected");
        const int capacity = 4096;
        int capped = std::min(len, capacity);
        bool truncated = len > capacity;
        std::string log(pLog, capped);
        if (clear) { memset(pLog, 0, capacity); *pLen = 0; }
        return Json({{"log", log}, {"length", len}, {"truncated", truncated}}).dump();
    }

    throw BridgeError("UNKNOWN_COMMAND", "unknown command: " + cmd);
}

// ---- pipe server (runs on dedicated thread) ------------------------------

static HANDLE g_pipe = INVALID_HANDLE_VALUE;
static bool   g_running = false;

static std::string CurrentPipeName() {
    return std::string("\\\\.\\pipe\\gtasa_mcp_") + std::to_string(GetCurrentProcessId());
}

// game_state is sampled on the game thread and served from this snapshot;
// reading game globals directly from the pipe thread races with the game loop.
static std::mutex g_stateMutex;
static bool         g_stateValid = false;
static std::string  g_stateScene = "loading";
static bool         g_stateMenuVisible = false;
static bool         g_statePlayerReady = false;
static bool         g_stateCutsceneActive = false;
static bool         g_stateVirtualPadActive = false;

static void UpdateGameStateSnapshot() {
    bool menuActive = FrontEndMenuManager.m_bMenuActive;
    bool playerReady = CWorld::Players[0].m_pPed != nullptr;
    bool cutsceneActive = playerReady && (CCutsceneMgr::ms_running || CCutsceneMgr::ms_cutsceneProcessing);
    std::string scene = menuActive ? (playerReady ? "paused" : "menu")
                      : !playerReady ? "loading"
                      : cutsceneActive ? "cutscene"
                      : "in_game";
    std::lock_guard<std::mutex> lk(g_stateMutex);
    g_stateScene = std::move(scene);
    g_stateMenuVisible = menuActive;
    g_statePlayerReady = playerReady;
    g_stateCutsceneActive = cutsceneActive;
    g_stateVirtualPadActive = g_virtualPad.active;
    g_stateValid = true;
}

static Json BuildGameStateData() {
    bool menuActive = false;
    bool playerReady = false;
    bool cutsceneActive = false;
    bool virtualPadActive = false;
    std::string scene = "loading";
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        if (g_stateValid) {
            menuActive = g_stateMenuVisible;
            playerReady = g_statePlayerReady;
            cutsceneActive = g_stateCutsceneActive;
            virtualPadActive = g_stateVirtualPadActive;
            scene = g_stateScene;
        }
        // If no game-thread snapshot exists yet, keep the static "loading" defaults
        // rather than reading game globals from the pipe thread.
    }
    return Json({
        {"scene", scene},
        {"menuVisible", menuActive},
        {"playerReady", playerReady},
        {"cutsceneActive", cutsceneActive},
        {"headless", g_headless},
        {"virtualPadActive", virtualPadActive},
        {"blockedRealKeyCalls", g_blockedRealKeyCalls.load()}
    });
}

static void ClearStaleQueues() {
    g_shotRequested.store(false);
    {
        std::lock_guard<std::mutex> lk(g_shotMutex);
        g_shotCommandId = -1;
    }
    std::lock_guard<std::mutex> lk(g_mutex);
    g_respQueue.clear();
    g_cmdQueue.clear();
    g_watches.clear();
    g_frameWaits.clear();
    g_pluginActions.clear();
}

static void ExpireQueuesPipeThread() {
    ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lk(g_mutex);
    while (!g_cmdQueue.empty() && now - g_cmdQueue.front().receivedAtMs > kQueueTtlMs) {
        BridgeCommand c = g_cmdQueue.front();
        g_cmdQueue.pop_front();
        enqueueLineLocked(makeErrLine(c.id, "TIMEOUT", "queued command expired waiting for gameplay (15s)"));
    }
    for (auto it = g_watches.begin(); it != g_watches.end();) {
        if (now >= it->deadlineMs) {
            enqueueLineLocked(makeErrLine(it->id, "TIMEOUT", "condition not met before timeout"));
            it = g_watches.erase(it);
        } else ++it;
    }
}

static void pipeThread() {
    const std::string pipeName = CurrentPipeName();
    while (g_running) {
        g_pipe = CreateNamedPipeA(
            pipeName.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            1, 65536, 65536, 0, nullptr
        );
        if (g_pipe == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }

        if (!ConnectNamedPipe(g_pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(g_pipe);
            g_pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        BridgeLog("pipe: client connected on %s", pipeName.c_str());
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_respQueue.clear();
        }

        std::string buf;
        char chunk[4096];
        bool disconnected = false;
        while (g_running && !disconnected) {
            DWORD avail = 0;
            if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) break;

            ExpireQueuesPipeThread();

            // Move responses out under the lock, then write without holding it.
            std::vector<std::string> outgoing;
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                while (!g_respQueue.empty()) {
                    outgoing.push_back(g_respQueue.front().line);
                    g_respQueue.pop_front();
                }
            }
            for (auto& line : outgoing) {
                line.push_back('\n');
                DWORD written = 0;
                if (!WriteFile(g_pipe, line.c_str(), (DWORD)line.size(), &written, nullptr)) {
                    disconnected = true;
                    break;
                }
            }
            if (disconnected) break;

            if (avail == 0) { Sleep(8); continue; }

            DWORD read = 0;
            DWORD toRead = std::min(avail, (DWORD)sizeof(chunk));
            if (!ReadFile(g_pipe, chunk, toRead, &read, nullptr) || read == 0) break;

            buf.append(chunk, read);

            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, pos);
                buf.erase(0, pos + 1);
                if (line.empty()) continue;

                Json request = Json::parse(line, nullptr, false);
                if (request.is_discarded() || !request.is_object()) {
                    enqueueLine(makeErrLine(0, "BAD_JSON", "request is not valid JSON object"));
                    continue;
                }
                int id = 0;
                if (request.contains("id") && request["id"].is_number_integer()) id = request["id"].get<int>();
                else {
                    enqueueLine(makeErrLine(0, "BAD_ARGUMENT", "id must be an integer"));
                    continue;
                }
                if (!request.contains("cmd") || !request["cmd"].is_string()) {
                    enqueueLine(makeErrLine(id, "BAD_ARGUMENT", "cmd must be a string"));
                    continue;
                }
                std::string cmd = request["cmd"].get<std::string>();

                Json params = Json::object();
                if (request.contains("params")) {
                    if (!request["params"].is_object()) {
                        enqueueLine(makeErrLine(id, "BAD_ARGUMENT", "params must be an object"));
                        continue;
                    }
                    params = request["params"];
                } else {
                    // Backwards-compatible flat request shape.
                    for (auto it = request.begin(); it != request.end(); ++it) {
                        if (it.key() == "v" || it.key() == "id" || it.key() == "cmd" || it.key() == "params") continue;
                        params[it.key()] = it.value();
                    }
                }

                if (cmd == "game_state") {
                    enqueueOk(id, BuildGameStateData());
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lk(g_mutex);
                    g_cmdQueue.push_back({ id, cmd, params.dump(), GetTickCount64() });
                }
            }
        }

        DisconnectNamedPipe(g_pipe);
        CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
        ClearStaleQueues();
        BridgeLog("pipe: client disconnected");
    }
}

// ---- guarded command execution -------------------------------------------

static std::string* InvokeHandleCommand(const char* cmd, const char* args) {
    return new std::string(handleCommand(cmd, args));
}

static bool CallCommandGuarded(const std::string& cmd, const std::string& args, std::string& result, DWORD& exceptionCode) {
    std::string* heapResult = nullptr;
    __try {
        heapResult = InvokeHandleCommand(cmd.c_str(), args.c_str());
    } __except (GetExceptionCode() == 0xE06D7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        exceptionCode = GetExceptionCode();
        return false;
    }
    if (!heapResult) return false;
    result = std::move(*heapResult);
    delete heapResult;
    return true;
}

static std::string InferCommandErrorCode(const std::string& cmd, const std::string& message) {
    if (message.find("cannot remove the vehicle") != std::string::npos) return "BAD_STATE";
    if (message.find("cannot remove the player") != std::string::npos) return "BAD_ARGUMENT";
    if (message.find("failed to load") != std::string::npos) return "LOAD_FAILED";
    if (message.find("required") != std::string::npos || message.find("invalid") != std::string::npos ||
        message.find("unknown") != std::string::npos || message.find("must be") != std::string::npos) return "BAD_ARGUMENT";
    if (startsWith(cmd, "ped_") || startsWith(cmd, "vehicle_") || startsWith(cmd, "camera_")) return "BAD_HANDLE";
    if (startsWith(cmd, "player_")) return "NOT_IN_GAME";
    return "NOT_FOUND";
}

static void SendCommandResult(const BridgeCommand& c, const std::string& result) {
    if (result == "null") {
        std::string code = (startsWith(c.cmd, "player_")) ? "NOT_IN_GAME" : "BAD_HANDLE";
        enqueueError(c.id, code, "not found or game not ready");
        return;
    }
    Json data = Json::parse(result, nullptr, false);
    if (data.is_discarded()) {
        enqueueError(c.id, "INTERNAL", "handler produced invalid JSON");
        return;
    }
    if (data.is_object() && data.contains("error")) {
        std::string message = data["error"].is_string() ? data["error"].get<std::string>() : data["error"].dump();
        enqueueError(c.id, InferCommandErrorCode(c.cmd, message), message);
        return;
    }
    enqueueOk(c.id, data);
}

// ---- plugin entry --------------------------------------------------------

using namespace plugin;
using namespace injector;

class DebugBridge {
public:
    DebugBridge() {
        {
            injector::game_version_manager gvm;
            gvm.PluginName = "debug_bridge";
            if (!gvm.Detect() || !gvm.IsSA() || !gvm.IsUS() ||
                gvm.GetMajorVersion() != 1 || gvm.GetMinorVersion() != 0) {
                gvm.RaiseIncompatibleVersion();
                return;
            }
        }

        char gameDir[MAX_PATH];
        GetModuleFileNameA(nullptr, gameDir, MAX_PATH);
        std::string dir(gameDir);
        dir = dir.substr(0, dir.rfind('\\'));
        g_gameDir = dir;
        std::string sentinel = dir + "\\mcp_debug.lock";

        if (GetFileAttributesA(sentinel.c_str()) == INVALID_FILE_ATTRIBUTES)
            return;

        std::string headlessSentinel = dir + "\\mcp_headless.lock";
        g_headless = GetFileAttributesA(headlessSentinel.c_str()) != INVALID_FILE_ATTRIBUTES;
        g_headlessAtomic.store(g_headless);

        // Suppress crash dialogs before anything can fault. Headless runs must
        // never pop a modal error box over the user's desktop.
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        SetUnhandledExceptionFilter(UnhandledExceptionFilterBridge);

        bool hooksOk = InstallInputHooks();
        if (!hooksOk) {
            BridgeLog("boot: required input hooks failed (headless=%s)", g_headless ? "true" : "false");
            if (g_headless) {
                BridgeLog("boot: aborting headless run because input isolation could not be applied");
                TerminateProcess(GetCurrentProcess(), 86);
                return;
            }
        }
        if (g_headless) {
            if (!InstallHeadlessGamePatches()) {
                BridgeLog("boot: aborting headless run because exe verification/patching failed");
                TerminateProcess(GetCurrentProcess(), 86);
                return;
            }
        }

        g_running = true;
        g_fastboot = true;
        // imfast.asi auto-loads the last save at startup (VKEY_AVOID_LOAD defaults
        // to Ctrl). Hold Ctrl so the frontend appears and the MCP fastboot can
        // start a fresh new game instead of loading a save.
        g_keyFrames[VK_CONTROL].store(1200);

        // Lifecycle instrumentation
        Events::initGameEvent += [] { RecordLifecycle("initGame"); };
        Events::reInitGameEvent += [] { RecordLifecycle("reInitGame"); };
        Events::shutdownRwEvent += [] { RecordLifecycle("shutdownRw"); };
        Events::initRwEvent += [] {
            RecordLifecycle("initRw");
            if (g_headless) ApplyHeadlessMute();
        };
        Events::drawingEvent += [] { ProcessDeferredPluginActions(); };
        Events::d3dLostEvent += [] {
            RecordLifecycle("d3dLost");
            g_deviceLost = true;
            g_presentHooked = false;
            std::lock_guard<std::mutex> lk(g_shotMutex);
            if (g_shotRequested.exchange(false)) {
                enqueueError(g_shotCommandId, "DEVICE_LOST", "D3D9 device lost during capture");
            }
        };
        Events::d3dResetEvent += [] {
            RecordLifecycle("d3dReset");
            g_deviceLost = false;
            g_presentHooked = false;
            EnsurePresentHook();
        };

        std::thread(pipeThread).detach();
        BridgeLog("boot: debug_bridge ctor, debug mode on, headless=%s, pid=%lu", g_headless ? "true" : "false", GetCurrentProcessId());

        Events::menuDrawingEvent += [] {
            if (g_headless) ApplyHeadlessMute();
            if (!g_fastboot) return;
            static bool s_frontendLogged = false;
            if (!s_frontendLogged) {
                s_frontendLogged = true;
                BridgeLog("boot: frontend draw started");
            }
            bool playerReady = CWorld::Players[0].m_pPed != nullptr;
            if (!playerReady && ++g_fastbootTimer >= 20) {
                g_fastbootTimer = 0;
                BridgeLog("boot: triggering new game (20 frontend frames)");
                CGame::bMissionPackGame = 0;
                auto* menu = reinterpret_cast<uint8_t*>(&FrontEndMenuManager);
                menu[0x15F] = 0; // m_SelectedSlot
                menu[0x32] = 1;  // m_bDontDrawFrontEnd
                FrontEndMenuManager.DoSettingsBeforeStartingAGame();
                g_keyFrames[VK_CONTROL].store(0);
            }
        };

        Events::gameProcessEvent += [] {
            UpdateGameStateSnapshot();
            if (g_moneySettleFrames > 0) {
                --g_moneySettleFrames;
                if (CWorld::Players[0].m_nMoney != kNewGameMoney) {
                    if (!g_moneyResetLogged) {
                        g_moneyResetLogged = true;
                        BridgeLog("new game setup: reset scripted money %d -> %d",
                            CWorld::Players[0].m_nMoney, kNewGameMoney);
                    }
                    CWorld::Players[0].m_nMoney = kNewGameMoney;
                    CWorld::Players[0].m_nDisplayMoney = kNewGameMoney;
                }
                if (g_moneySettleFrames == 0) {
                    BridgeLog("new game setup: money settled at %d", CWorld::Players[0].m_nMoney);
                }
            }
            EnsurePresentHook();
            if (g_restoreGameDirAfterLoad.exchange(false)) {
                // CFileMgr::SetDirMyDocuments changes the process working directory;
                // restore the game root once the load sequence has returned to gameplay.
                CFileMgr::SetDir("");
                BridgeLog("save_load: restored CFileMgr working directory to game root");
            }
            if (g_headless) {
                HWND h = g_gameHwnd ? g_gameHwnd : FindGameWindow();
                if (h) {
                    g_gameHwnd = h;
                    ConfigureHeadlessWindow(h);
                    if (IsWindowVisible(h)) BackgroundGameWindow(h);
                }
                static int s_muteTick = 0;
                if (s_muteTick++ % 15 == 0) ApplyHeadlessMute();
            }

            if (g_fastboot) {
                bool menuActive = FrontEndMenuManager.m_bMenuActive;
                bool playerReady = CWorld::Players[0].m_pPed != nullptr;
                bool cutsceneActive = CCutsceneMgr::ms_running || CCutsceneMgr::ms_cutsceneProcessing;

                if (!menuActive && playerReady && cutsceneActive) {
                    static bool s_cutsceneLogged = false;
                    if (!s_cutsceneLogged) {
                        s_cutsceneLogged = true;
                        BridgeLog("boot: intro cutscene detected, skipping");
                    }
                    g_fastbootStableFrames = 0;
                    g_fastbootWaitCutscene = false;
                    if (++g_fastbootTimer >= 5) {
                        g_fastbootTimer = 0;
                        CCutsceneMgr::ms_wasCutsceneSkipped = true;
                    }
                } else if (!menuActive && playerReady && !cutsceneActive) {
                    if (g_fastbootWaitCutscene) {
                        ULONGLONG now = GetTickCount64();
                        if (g_fastbootWaitStarted == 0) g_fastbootWaitStarted = now;
                        if (now - g_fastbootWaitStarted > 8000) {
                            g_fastbootWaitCutscene = false;
                            g_fastbootStableFrames = 0;
                        }
                    } else if (++g_fastbootStableFrames >= 120) {
                        g_fastboot = false;
                        BridgeLog("boot: gameplay reached");
                        ApplyNewGameSetup();
                    }
                } else {
                    g_fastbootStableFrames = 0;
                }
            }

            TickInjectedInput();
            TickFrameWaits();
            ProcessWatchesGameThread(GetTickCount64());

            bool playerReady = CWorld::Players[0].m_pPed != nullptr;
            bool cutsceneActive = CCutsceneMgr::ms_running || CCutsceneMgr::ms_cutsceneProcessing;
            if (!playerReady || cutsceneActive || FrontEndMenuManager.m_bMenuActive)
                return;

            std::vector<BridgeCommand> batch;
            {
                std::lock_guard<std::mutex> lk(g_mutex);
                while (!g_cmdQueue.empty()) {
                    batch.push_back(g_cmdQueue.front());
                    g_cmdQueue.pop_front();
                }
            }

            for (const auto& c : batch) {
                g_activeCommandId = c.id;
                g_activeCommandDeferred = false;
                std::string result;
                DWORD exceptionCode = 0;

                try {
                    if (!CallCommandGuarded(c.cmd, c.Json, result, exceptionCode)) {
                        BridgeLog("command %s (id=%d) faulted with exception 0x%08lx", c.cmd.c_str(), c.id, exceptionCode);
                        enqueueError(c.id, "GAME_FAULT", "command raised a game exception", {{"exceptionCode", exceptionCode}});
                        g_activeCommandId = -1;
                        continue;
                    }
                } catch (const BridgeError& e) {
                    Json details = e.details.empty() ? Json(nullptr) : Json(e.details);
                    enqueueError(c.id, e.code, e.message, details);
                    g_activeCommandId = -1;
                    continue;
                } catch (const std::exception& e) {
                    enqueueError(c.id, "INTERNAL", e.what());
                    g_activeCommandId = -1;
                    continue;
                } catch (...) {
                    enqueueError(c.id, "INTERNAL", "unknown C++ exception");
                    g_activeCommandId = -1;
                    continue;
                }

                if (!g_activeCommandDeferred) SendCommandResult(c, result);
                g_activeCommandId = -1;
                g_activeCommandDeferred = false;
            }

            if (g_forceCrashRequested.exchange(false)) {
                // Give the pipe thread time to deliver the scheduled response.
                Sleep(150);
                volatile int* crash = nullptr;
                *crash = 0xDEADBEEF;
            }
        };
    }

    ~DebugBridge() {
        g_running = false;
        if (g_pipe != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(g_pipe);
            CloseHandle(g_pipe);
        }
    }
} debugBridge;
