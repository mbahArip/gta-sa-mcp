// ---- harness: input isolation, manifest inspection, conditions, hooks -----
// Included from Main.cpp after the entity handle maps and Present hook.

// ---- virtual input hooks --------------------------------------------------

using UpdatePadsFn = void(__cdecl*)();
using ShowWindowFn = BOOL(WINAPI*)(HWND, int);
using SetForegroundWindowFn = BOOL(WINAPI*)(HWND);
using SetActiveWindowFn = HWND(WINAPI*)(HWND);
using SetWindowPosFn = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
using ShowWindowAsyncFn = BOOL(WINAPI*)(HWND, int);
using SetFocusFn = HWND(WINAPI*)(HWND);
using BringWindowToTopFn = BOOL(WINAPI*)(HWND);
using SetWindowLongFn = LONG(WINAPI*)(HWND, int, LONG);
using CreateWindowExAFn = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using CreateWindowExWFn = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);

static safetyhook::InlineHook g_showWindowHook;
static safetyhook::InlineHook g_setForegroundHook;
static safetyhook::InlineHook g_setActiveHook;
static safetyhook::InlineHook g_setWindowPosHook;
static safetyhook::InlineHook g_showWindowAsyncHook;
static safetyhook::InlineHook g_setFocusHook;
static safetyhook::InlineHook g_bringWindowToTopHook;
static safetyhook::InlineHook g_setWindowLongAHook;
static safetyhook::InlineHook g_setWindowLongWHook;
static safetyhook::InlineHook g_createWindowExAHook;
static safetyhook::InlineHook g_createWindowExWHook;
static safetyhook::InlineHook g_getAsyncKeyStateHook;
static safetyhook::InlineHook g_getKeyStateHook;
static safetyhook::InlineHook g_getKeyboardStateHook;
static safetyhook::InlineHook g_setCursorPosHook;
static safetyhook::InlineHook g_clipCursorHook;

static UpdatePadsFn g_origUpdatePads = nullptr;
static void __cdecl HookUpdatePads();
static void __cdecl HookCGameProcess();
static void ProcessDeferredPluginActions();
static void (__cdecl* g_origCGameProcess)() = nullptr;
static bool InstallCGameProcessHook() {
    // 0x53BEE0: sub esp, 0xc; push ebx; push esi; push edi; call CPad::UpdatePads
    if (!VerifyBytes(0x53BEE0, { 0x83, 0xEC, 0x0C, 0x53, 0x56, 0x57 })) {
        BridgeLog("hook: CGame::Process bytes mismatch at 0x53BEE0");
        return false;
    }
    auto* trampoline = reinterpret_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline) {
        BridgeLog("hook: VirtualAlloc failed for CGame::Process trampoline");
        return false;
    }
    memcpy(trampoline, reinterpret_cast<void*>(0x53BEE0), 6);
    trampoline[6] = 0xE9;
    int32_t backRel = (int32_t)((uintptr_t)0x53BEE6 - ((uintptr_t)trampoline + 11));
    memcpy(trampoline + 7, &backRel, 4);
    g_origCGameProcess = reinterpret_cast<void(__cdecl*)()>(trampoline);

    uint8_t patch[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
    int32_t hookRel = (int32_t)((uintptr_t)&HookCGameProcess - ((uintptr_t)0x53BEE0 + 5));
    memcpy(patch + 1, &hookRel, 4);
    try {
        AddBridgePatch(0x53BEE0, std::vector<uint8_t>(patch, patch + 6), "CGame::Process post-frame hook for deferred plugin load/unload");
    } catch (...) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        g_origCGameProcess = nullptr;
        return false;
    }
    return true;
}

static void __cdecl HookCGameProcess() {
    if (g_origCGameProcess) g_origCGameProcess();
    ProcessDeferredPluginActions();
}

static bool InstallUpdatePadsHook() {
    // 0x541DD0: push esi; push edi; jmp 0x40380d
    // 0x40380d: mov ecx, 0xb73458; jmp 0x541dd7
    if (!VerifyBytes(0x541DD0, { 0x56, 0x57, 0xE9, 0x36, 0x1A, 0xEC, 0xFF })) {
        BridgeLog("hook: CPad::UpdatePads bytes mismatch at 0x541DD0");
        return false;
    }
    auto* trampoline = reinterpret_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline) {
        BridgeLog("hook: VirtualAlloc failed for CPad::UpdatePads trampoline");
        return false;
    }
    // Recreate the original prologue and jump to the rest of UpdatePads.
    trampoline[0] = 0x56; // push esi
    trampoline[1] = 0x57; // push edi
    trampoline[2] = 0xB9; // mov ecx, 0xB73458
    uint32_t padsAddr = 0xB73458;
    memcpy(trampoline + 3, &padsAddr, 4);
    trampoline[7] = 0xE9;
    int32_t backRel = (int32_t)((uintptr_t)0x541DD7 - ((uintptr_t)trampoline + 12));
    memcpy(trampoline + 8, &backRel, 4);
    g_origUpdatePads = reinterpret_cast<UpdatePadsFn>(trampoline);

    uint8_t patch[7] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90 };
    int32_t hookRel = (int32_t)((uintptr_t)&HookUpdatePads - ((uintptr_t)0x541DD0 + 5));
    memcpy(patch + 1, &hookRel, 4);
    try {
        AddBridgePatch(0x541DD0, std::vector<uint8_t>(patch, patch + 7), "CPad::UpdatePads detour for virtual pad/key input");
    } catch (...) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        g_origUpdatePads = nullptr;
        return false;
    }
    return true;
}

static ShowWindowFn g_origShowWindow = nullptr;
static SetForegroundWindowFn g_origSetForegroundWindow = nullptr;
static SetActiveWindowFn g_origSetActiveWindow = nullptr;
static SetWindowPosFn g_origSetWindowPos = nullptr;
static ShowWindowAsyncFn g_origShowWindowAsync = nullptr;
static SetFocusFn g_origSetFocus = nullptr;
static BringWindowToTopFn g_origBringWindowToTop = nullptr;
static SetWindowLongFn g_origSetWindowLongA = nullptr;
static SetWindowLongFn g_origSetWindowLongW = nullptr;
static CreateWindowExAFn g_origCreateWindowExA = nullptr;
static CreateWindowExWFn g_origCreateWindowExW = nullptr;
static GetAsyncKeyStateFn g_origGetAsyncKeyState = nullptr;
static GetKeyStateFn g_origGetKeyState = nullptr;
static GetKeyboardStateFn g_origGetKeyboardState = nullptr;
static SetCursorPosFn g_origSetCursorPos = nullptr;
static ClipCursorFn g_origClipCursor = nullptr;
static std::atomic<int> g_blockedRealKeyCalls{ 0 };

static void SetKeyboardKey(CKeyboardState& state, int vk, short value) {
    if (vk >= VK_F1 && vk <= VK_F12) {
        state.FKeys[vk - VK_F1] = value;
    } else if (vk >= 0 && vk < 256) {
        state.standardKeys[vk] = value;
    }
}

static void ApplyVirtualInputToGame() {
    CPad* pad = CPad::GetPad(0);
    if (!pad) return;

    if (g_headless) {
        // Hidden window + API hooks mean real input cannot reach the game.
        // Still clear state defensively so a focus change can never inject it.
        pad->NewState = CControllerState{};
        memset(&CPad::NewKeyState, 0, sizeof(CKeyboardState));
    }

    if (g_virtualPad.active) {
        pad->NewState.LeftStickX = (short)g_virtualPad.leftX;
        pad->NewState.LeftStickY = (short)g_virtualPad.leftY;
        pad->NewState.RightStickX = (short)g_virtualPad.rightX;
        pad->NewState.RightStickY = (short)g_virtualPad.rightY;
        pad->NewState.LeftShoulder1 = (short)(g_virtualPad.l1 ? 255 : 0);
        pad->NewState.LeftShoulder2 = (short)(g_virtualPad.l2 ? 255 : 0);
        pad->NewState.RightShoulder1 = (short)(g_virtualPad.r1 ? 255 : 0);
        pad->NewState.RightShoulder2 = (short)(g_virtualPad.r2 ? 255 : 0);
        pad->NewState.DPadUp = (short)(g_virtualPad.dpadUp ? 255 : 0);
        pad->NewState.DPadDown = (short)(g_virtualPad.dpadDown ? 255 : 0);
        pad->NewState.DPadLeft = (short)(g_virtualPad.dpadLeft ? 255 : 0);
        pad->NewState.DPadRight = (short)(g_virtualPad.dpadRight ? 255 : 0);
        pad->NewState.Start = (short)(g_virtualPad.start ? 255 : 0);
        pad->NewState.Select = (short)(g_virtualPad.select ? 255 : 0);
        pad->NewState.ButtonSquare = (short)(g_virtualPad.square ? 255 : 0);
        pad->NewState.ButtonTriangle = (short)(g_virtualPad.triangle ? 255 : 0);
        pad->NewState.ButtonCross = (short)(g_virtualPad.cross ? 255 : 0);
        pad->NewState.ButtonCircle = (short)(g_virtualPad.circle ? 255 : 0);
        pad->NewState.ShockButtonL = (short)(g_virtualPad.l3 ? 255 : 0);
        pad->NewState.ShockButtonR = (short)(g_virtualPad.r3 ? 255 : 0);
    }

    for (int vk = 1; vk < 256; vk++) {
        if (g_keyFrames[vk].load() > 0) SetKeyboardKey(CPad::NewKeyState, vk, 1);
    }
}

static void __cdecl HookUpdatePads() {    if (g_origUpdatePads) g_origUpdatePads();
    ApplyVirtualInputToGame();
}

static bool IsOwnGameWindow(HWND hWnd);
static void __cdecl HookUpdatePads();
static BOOL WINAPI HookShowWindow(HWND hWnd, int nCmdShow) {
    if (g_headless && IsOwnGameWindow(hWnd)) {
        LONG_PTR ex = GetWindowLongPtrA(hWnd, GWL_EXSTYLE);
        SetWindowLongPtrA(hWnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
        g_headlessWindowDone = true;
        g_gameHwnd = hWnd;
        if (nCmdShow == SW_HIDE && g_origShowWindow) return g_origShowWindow(hWnd, SW_HIDE);
        return TRUE; // keep hidden; gameProcessEvent hides if another path shows it
    }
    return g_origShowWindow ? g_origShowWindow(hWnd, nCmdShow) : FALSE;
}

static void ConfigureHeadlessWindow(HWND h);
static HWND WINAPI HookCreateWindowExA(DWORD exStyle, LPCSTR cls, LPCSTR title, DWORD style,
    int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    if (g_headless && !parent) {
        static std::atomic<int> logCount{ 0 };
        if (logCount.fetch_add(1) < 3) BridgeLog("hook CreateWindowExA called ex=0x%x style=0x%x class=%s", exStyle, style, cls ? cls : "");
        exStyle |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        x = -32000; y = -32000;
        style &= ~WS_VISIBLE;
    }
    HWND hwnd = g_origCreateWindowExA ? g_origCreateWindowExA(exStyle, cls, title, style, x, y, w, h, parent, menu, inst, param)
                                      : nullptr;
    if (g_headless && hwnd && !parent) ConfigureHeadlessWindow(hwnd);
    return hwnd;
}

static HWND WINAPI HookCreateWindowExW(DWORD exStyle, LPCWSTR cls, LPCWSTR title, DWORD style,
    int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    if (g_headless && !parent) {
        exStyle |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        x = -32000; y = -32000;
        style &= ~WS_VISIBLE;
    }
    HWND hwnd = g_origCreateWindowExW ? g_origCreateWindowExW(exStyle, cls, title, style, x, y, w, h, parent, menu, inst, param)
                                      : nullptr;
    if (g_headless && hwnd && !parent) ConfigureHeadlessWindow(hwnd);
    return hwnd;
}

static BOOL WINAPI HookSetForegroundWindow(HWND hWnd) {
    if (g_headless) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hWnd, &pid);
        if (pid == GetCurrentProcessId()) return FALSE;
    }
    return g_origSetForegroundWindow ? g_origSetForegroundWindow(hWnd) : FALSE;
}

static bool IsOwnGameWindow(HWND hWnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hWnd, &pid);
    return pid == GetCurrentProcessId();
}

static HWND WINAPI HookSetActiveWindow(HWND hWnd) {
    if (g_headless && IsOwnGameWindow(hWnd)) return nullptr;
    return g_origSetActiveWindow ? g_origSetActiveWindow(hWnd) : nullptr;
}

static BOOL WINAPI HookSetWindowPos(HWND hWnd, HWND insertAfter, int x, int y, int cx, int cy, UINT flags) {
    if (g_headless && IsOwnGameWindow(hWnd)) {
        static std::atomic<int> logCount{ 0 };
        if (logCount.fetch_add(1) < 3) BridgeLog("hook SetWindowPos called flags=0x%x x=%d y=%d", flags, x, y);
        flags |= SWP_NOACTIVATE;
        LONG_PTR ex = GetWindowLongPtrA(hWnd, GWL_EXSTYLE);
        if (!(ex & WS_EX_NOACTIVATE)) {
            SetWindowLongPtrA(hWnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
        }
    }
    return g_origSetWindowPos ? g_origSetWindowPos(hWnd, insertAfter, x, y, cx, cy, flags) : FALSE;
}

static BOOL WINAPI HookShowWindowAsync(HWND hWnd, int nCmdShow) {
    if (g_headless && IsOwnGameWindow(hWnd)) {
        LONG_PTR ex = GetWindowLongPtrA(hWnd, GWL_EXSTYLE);
        SetWindowLongPtrA(hWnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
        if (nCmdShow == SW_HIDE) return g_origShowWindowAsync ? g_origShowWindowAsync(hWnd, SW_HIDE) : FALSE;
        g_headlessWindowDone = true;
        g_gameHwnd = hWnd;
        return TRUE;
    }
    return g_origShowWindowAsync ? g_origShowWindowAsync(hWnd, nCmdShow) : FALSE;
}

static HWND WINAPI HookSetFocus(HWND hWnd) {
    if (g_headless && hWnd && IsOwnGameWindow(hWnd)) return nullptr;
    return g_origSetFocus ? g_origSetFocus(hWnd) : nullptr;
}

static BOOL WINAPI HookBringWindowToTop(HWND hWnd) {
    if (g_headless && IsOwnGameWindow(hWnd)) return FALSE;
    return g_origBringWindowToTop ? g_origBringWindowToTop(hWnd) : FALSE;
}

static LONG WINAPI HookSetWindowLongA(HWND hWnd, int index, LONG value) {
    if (g_headless && IsOwnGameWindow(hWnd)) {
        static std::atomic<int> logCount{ 0 };
        if (logCount.fetch_add(1) < 3) BridgeLog("hook SetWindowLongA called index=%d value=0x%lx", index, (unsigned long)value);
        if (index == GWL_EXSTYLE) value |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    }
    return g_origSetWindowLongA ? g_origSetWindowLongA(hWnd, index, value) : 0;
}

static LONG WINAPI HookSetWindowLongW(HWND hWnd, int index, LONG value) {
    if (g_headless && IsOwnGameWindow(hWnd) && index == GWL_EXSTYLE)
        value |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    return g_origSetWindowLongW ? g_origSetWindowLongW(hWnd, index, value) : 0;
}

static void ConfigureHeadlessWindow(HWND h) {
    if (!h) return;
    g_gameHwnd = h;
    g_headlessWindowDone = true;
}

// Window setup is performed on the game thread (CreateWindowEx hook and
// gameProcessEvent), never by a background thread touching the window.

static BOOL WINAPI HookClipCursor(const RECT* rect) {
    if (g_headless) {
        static std::atomic<int> logCount{ 0 };
        if (logCount.fetch_add(1) < 3) {
            if (rect) BridgeLog("headless: blocked ClipCursor(%ld,%ld,%ld,%ld)", rect->left, rect->top, rect->right, rect->bottom);
            else BridgeLog("headless: blocked ClipCursor(NULL)");
        }
        return TRUE;
    }
    return g_origClipCursor ? g_origClipCursor(rect) : FALSE;
}

static BOOL WINAPI HookSetCursorPos(int x, int y) {
    if (g_headless) {
        static std::atomic<int> logCount{ 0 };
        if (logCount.fetch_add(1) < 3) BridgeLog("headless: blocked SetCursorPos(%d, %d)", x, y);
        return TRUE;
    }
    return g_origSetCursorPos ? g_origSetCursorPos(x, y) : FALSE;
}

static SHORT WINAPI HookGetAsyncKeyState(int vk) {
    if (vk > 0 && vk < 256 && g_keyFrames[vk].load() > 0) return (SHORT)0x8000;
    if (g_headless) {
        g_blockedRealKeyCalls.fetch_add(1);
        return 0;
    }
    return g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vk) : 0;
}

static SHORT WINAPI HookGetKeyState(int vk) {
    if (vk > 0 && vk < 256 && g_keyFrames[vk].load() > 0) return (SHORT)0x8000;
    if (g_headless) return 0;
    return g_origGetKeyState ? g_origGetKeyState(vk) : 0;
}

static BOOL WINAPI HookGetKeyboardState(PBYTE state) {
    if (!state) return FALSE;
    bool hasVirtual = false;
    for (int vk = 1; vk < 256; vk++) {
        if (g_keyFrames[vk].load() > 0) { hasVirtual = true; break; }
    }
    if (g_headless) {
        memset(state, 0, 256);
        for (int vk = 1; vk < 256; vk++) {
            if (g_keyFrames[vk].load() > 0) state[vk] = 0x80;
        }
        return TRUE;
    }
    BOOL result = g_origGetKeyboardState ? g_origGetKeyboardState(state) : FALSE;
    if (hasVirtual && state) {
        for (int vk = 1; vk < 256; vk++) {
            if (g_keyFrames[vk].load() > 0) state[vk] = 0x80;
        }
    }
    return result;
}

static bool InstallInlineHook(safetyhook::InlineHook& hook, void* target, void* detour, const char* name) {
    if (!target) {
        BridgeLog("hook: target missing for %s", name);
        return false;
    }
    auto created = safetyhook::InlineHook::create(target, detour);
    if (!created.has_value()) {
        BridgeLog("hook: failed to create %s (error %u)", name, (unsigned)created.error().type);
        return false;
    }
    hook = std::move(*created);
    return true;
}

static bool InstallInputHooks() {
    bool ok = true;
    HMODULE user32 = GetModuleHandleA("user32.dll");
    ok &= InstallUpdatePadsHook();

    auto installUser32 = [&](const char* exportName, safetyhook::InlineHook& hook, void* detour, const char* label) -> bool {
        void* target = user32 ? reinterpret_cast<void*>(GetProcAddress(user32, exportName)) : nullptr;
        bool installed = InstallInlineHook(hook, target, detour, label);
        return installed;
    };
    ok &= installUser32("GetAsyncKeyState", g_getAsyncKeyStateHook, reinterpret_cast<void*>(&HookGetAsyncKeyState), "GetAsyncKeyState");
    if (ok) g_origGetAsyncKeyState = g_getAsyncKeyStateHook.original<GetAsyncKeyStateFn>();
    ok &= installUser32("GetKeyState", g_getKeyStateHook, reinterpret_cast<void*>(&HookGetKeyState), "GetKeyState");
    if (ok) g_origGetKeyState = g_getKeyStateHook.original<GetKeyStateFn>();
    ok &= installUser32("GetKeyboardState", g_getKeyboardStateHook, reinterpret_cast<void*>(&HookGetKeyboardState), "GetKeyboardState");
    if (ok) g_origGetKeyboardState = g_getKeyboardStateHook.original<GetKeyboardStateFn>();

    if (g_headless) {
        ok &= installUser32("ShowWindow", g_showWindowHook, reinterpret_cast<void*>(&HookShowWindow), "ShowWindow");
        if (ok) g_origShowWindow = g_showWindowHook.original<ShowWindowFn>();
        ok &= installUser32("SetForegroundWindow", g_setForegroundHook, reinterpret_cast<void*>(&HookSetForegroundWindow), "SetForegroundWindow");
        if (ok) g_origSetForegroundWindow = g_setForegroundHook.original<SetForegroundWindowFn>();
        ok &= installUser32("SetActiveWindow", g_setActiveHook, reinterpret_cast<void*>(&HookSetActiveWindow), "SetActiveWindow");
        if (ok) g_origSetActiveWindow = g_setActiveHook.original<SetActiveWindowFn>();
        ok &= installUser32("SetWindowPos", g_setWindowPosHook, reinterpret_cast<void*>(&HookSetWindowPos), "SetWindowPos");
        if (ok) g_origSetWindowPos = g_setWindowPosHook.original<SetWindowPosFn>();
        ok &= installUser32("ShowWindowAsync", g_showWindowAsyncHook, reinterpret_cast<void*>(&HookShowWindowAsync), "ShowWindowAsync");
        if (ok) g_origShowWindowAsync = g_showWindowAsyncHook.original<ShowWindowAsyncFn>();
        ok &= installUser32("SetFocus", g_setFocusHook, reinterpret_cast<void*>(&HookSetFocus), "SetFocus");
        if (ok) g_origSetFocus = g_setFocusHook.original<SetFocusFn>();
        ok &= installUser32("BringWindowToTop", g_bringWindowToTopHook, reinterpret_cast<void*>(&HookBringWindowToTop), "BringWindowToTop");
        if (ok) g_origBringWindowToTop = g_bringWindowToTopHook.original<BringWindowToTopFn>();
        ok &= installUser32("SetWindowLongA", g_setWindowLongAHook, reinterpret_cast<void*>(&HookSetWindowLongA), "SetWindowLongA");
        if (ok) g_origSetWindowLongA = g_setWindowLongAHook.original<SetWindowLongFn>();
        ok &= installUser32("SetWindowLongW", g_setWindowLongWHook, reinterpret_cast<void*>(&HookSetWindowLongW), "SetWindowLongW");
        if (ok) g_origSetWindowLongW = g_setWindowLongWHook.original<SetWindowLongFn>();
        ok &= installUser32("CreateWindowExA", g_createWindowExAHook, reinterpret_cast<void*>(&HookCreateWindowExA), "CreateWindowExA");
        if (ok) g_origCreateWindowExA = g_createWindowExAHook.original<CreateWindowExAFn>();
        ok &= installUser32("CreateWindowExW", g_createWindowExWHook, reinterpret_cast<void*>(&HookCreateWindowExW), "CreateWindowExW");
        if (ok) g_origCreateWindowExW = g_createWindowExWHook.original<CreateWindowExWFn>();
        // The game recenters the mouse via SetCursorPos every gameplay frame;
        // WindowedMode.asi also clips it. With the headless window parked at
        // (-32000, -32000), both yank the real cursor to a screen corner.
        ok &= installUser32("SetCursorPos", g_setCursorPosHook, reinterpret_cast<void*>(&HookSetCursorPos), "SetCursorPos");
        if (ok) g_origSetCursorPos = g_setCursorPosHook.original<SetCursorPosFn>();
        ok &= installUser32("ClipCursor", g_clipCursorHook, reinterpret_cast<void*>(&HookClipCursor), "ClipCursor");
        if (ok) g_origClipCursor = g_clipCursorHook.original<ClipCursorFn>();
    }
    return ok;
}

static bool InstallHeadlessGamePatches() {
    // Verified against GTA SA 1.0 US (timestamp 0x427101ca):
    //   0x746060: IsForegroundApp() reads 0x8D621C (gta-reversed WinMain.cpp)
    //   0x748A87: cmp dword ptr [0x8D621C], ebx / je background sleep
    bool ok = true;
    if (VerifyBytes(0x746060, { 0xA1, 0x1C, 0x62, 0x8D, 0x00, 0x85, 0xC0, 0x0F, 0x95, 0xC0, 0xC3 })) {
        try {
            AddBridgePatch(0x746060,
                { 0xB0, 0x01, 0xC3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 },
                "IsForegroundApp() always true in headless mode");
        } catch (...) { ok = false; }
    } else {
        BridgeLog("headless: IsForegroundApp bytes mismatch at 0x746060");
        ok = false;
    }
    if (VerifyBytes(0x748A8D, { 0x0F, 0x84, 0x20, 0x03, 0x00, 0x00 })) {
        try {
            AddBridgePatch(0x748A8D,
                { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 },
                "disable unfocused game-loop sleep (je after ForegroundApp check)");
        } catch (...) { ok = false; }
    } else {
        BridgeLog("headless: foreground sleep branch bytes mismatch at 0x748A8D");
        ok = false;
    }
    if (ok && !IsBadWritePtr(reinterpret_cast<void*>(0x8D621C), sizeof(DWORD))) {
        *reinterpret_cast<DWORD*>(0x8D621C) = 1;
    }
    return ok;
}

static void TickInjectedInput() {
    for (int vk = 1; vk < 256; vk++) {
        int frames = g_keyFrames[vk].load();
        if (frames <= 0) continue;
        frames--;
        g_keyFrames[vk].store(frames);
        if (frames == 0) {
            HWND h = g_gameHwnd ? g_gameHwnd : FindGameWindow();
            if (h) PostMessageA(h, WM_KEYUP, vk, 0xC0000001);
        }
    }
    if (g_virtualPad.active) {
        if (--g_virtualPad.framesLeft <= 0) {
            g_virtualPad.active = false;
            g_virtualPad.framesLeft = 0;
        }
    }
}

static void DispatchKeyDown(int vk) {
    HWND h = g_gameHwnd ? g_gameHwnd : FindGameWindow();
    g_gameHwnd = h;
    if (h) PostMessageA(h, WM_KEYDOWN, vk, 0x00010001);
}

// ---- lifecycle events -----------------------------------------------------

struct LifecycleEvent { std::string event; ULONGLONG timeMs; };
static std::vector<LifecycleEvent> g_lifecycleEvents;
static std::mutex g_lifecycleMutex;
static ULONGLONG g_lifecycleStarted = GetTickCount64();

static void RecordLifecycle(const char* name) {
    std::lock_guard<std::mutex> lk(g_lifecycleMutex);
    g_lifecycleEvents.push_back({ name, GetTickCount64() - g_lifecycleStarted });
    if (g_lifecycleEvents.size() > 2048) g_lifecycleEvents.erase(g_lifecycleEvents.begin());
}

static std::string handleLifecycleGet(const std::string& args) {
    bool clear = jsonGetBool(args, "clear", false);
    Json events = Json::array();
    {
        std::lock_guard<std::mutex> lk(g_lifecycleMutex);
        for (const auto& ev : g_lifecycleEvents) events.push_back({{"event", ev.event}, {"timeMs", ev.timeMs}});
        if (clear) {
            g_lifecycleEvents.clear();
            g_lifecycleStarted = GetTickCount64();
        }
    }
    return Json({{"events", events}, {"count", events.size()}, {"cleared", clear}}).dump();
}

// ---- plugin test harness manifest/status ----------------------------------

struct GtaMcpPatchEntry {
    uint32_t address;
    uint32_t size;
    const char* purpose;
};
struct GtaMcpManifest {
    uint32_t version;
    const char* name;
    const GtaMcpPatchEntry* patches;
    uint32_t patchCount;
};

struct ManifestPatchView {
    uintptr_t address;
    uint32_t size;
    std::string purpose;
};
struct PluginManifestView {
    std::string moduleName;
    std::string modulePath;
    std::string name;
    std::vector<ManifestPatchView> patches;
};

static bool CallUnloadRaw(void(*fn)()) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static const GtaMcpManifest* CallManifestRaw(const GtaMcpManifest* (*fn)()) {
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static const char* CallStatusRaw(const char* (*fn)()) {
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool CallResetRaw(void(*fn)()) {
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static HMODULE ResolveLoadedModule(const std::string& name);
static Json GetPluginStatusObject(const std::string& pluginName, PluginManifestView* manifestOut = nullptr);

struct PendingFrameWait { int id; int remaining; };
static std::vector<PendingFrameWait> g_frameWaits;

static std::string HandleWaitFrames(const std::string& args) {
    int frames = (int)jsonGetNum(args, "frames", 1);
    require(frames >= 1 && frames <= 3600, "BAD_ARGUMENT", "frames must be 1..3600");
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_frameWaits.push_back({ g_activeCommandId, frames });
    }
    deferCurrentCommand();
    return "";
}

static void TickFrameWaits() {
    std::lock_guard<std::mutex> lk(g_mutex);
    for (auto it = g_frameWaits.begin(); it != g_frameWaits.end();) {
        if (--it->remaining <= 0) {
            enqueueLineLocked(makeOkLine(it->id, Json({{"completed", true}, {"framesRemaining", it->remaining}})));
            it = g_frameWaits.erase(it);
        } else {
            ++it;
        }
    }
}

static std::string HandlePluginTestStatus(const std::string& args) {
    std::string name = jsonGetStr(args, "pluginName");
    require(!name.empty(), "BAD_ARGUMENT", "pluginName is required");
    if (jsonGetBool(args, "reset", false)) {
        HMODULE module = ResolveLoadedModule(name);
        if (!module) throw BridgeError("MODULE_NOT_LOADED", "module not loaded: " + name);
        auto resetFn = reinterpret_cast<void(*)()>(GetProcAddress(module, "GtaMcpTestReset"));
        if (!resetFn) throw BridgeError("NO_TEST_EXPORT", "module does not export GtaMcpTestReset");
        if (!CallResetRaw(resetFn)) throw BridgeError("RESET_FAILED", "GtaMcpTestReset raised an exception");
    }
    return GetPluginStatusObject(name).dump();
}

static HMODULE ResolveLoadedModule(const std::string& name) {
    if (name.empty()) return nullptr;
    HMODULE h = GetModuleHandleA(name.c_str());
    if (h) return h;
    std::string base = name;
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    return GetModuleHandleA(base.c_str());
}

static std::string ModuleBaseName(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

static bool ReadPluginManifest(HMODULE module, PluginManifestView& out, std::string& error) {
    char modulePath[MAX_PATH] = {};
    GetModuleFileNameA(module, modulePath, MAX_PATH);
    out.modulePath = modulePath;
    out.moduleName = ModuleBaseName(modulePath);
    out.name = out.moduleName;
    out.patches.clear();

    auto getManifest = reinterpret_cast<const GtaMcpManifest* (*)()>(GetProcAddress(module, "GtaMcpGetManifest"));
    if (!getManifest) return false;
    const GtaMcpManifest* manifest = CallManifestRaw(getManifest);
    if (!manifest) {
        error = "GtaMcpGetManifest returned null or raised an exception";
        return false;
    }
    if (IsBadReadPtr(manifest, sizeof(GtaMcpManifest))) { error = "manifest pointer unreadable"; return false; }
    if (manifest->version != 1) { error = "unsupported manifest version"; return false; }
    if (manifest->name && !IsBadReadPtr(manifest->name, 1)) out.name = manifest->name;
    uint32_t count = manifest->patchCount;
    if (count > 1024) { error = "manifest patch count exceeds 1024"; return false; }
    if (count > 0 && IsBadReadPtr(manifest->patches, count * sizeof(GtaMcpPatchEntry))) {
        error = "manifest patches pointer unreadable";
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const auto& p = manifest->patches[i];
        if (p.size == 0 || p.address < 0x10000) continue;
        std::string purpose;
        if (p.purpose && !IsBadReadPtr(p.purpose, 1)) purpose = p.purpose;
        out.patches.push_back({ (uintptr_t)p.address, p.size, purpose });
    }
    return true;
}

static std::vector<PluginManifestView> EnumeratePluginManifests() {
    std::vector<PluginManifestView> result;
    HMODULE modules[1024] = {};
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return result;
    DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
    for (DWORD i = 0; i < count; i++) {
        PluginManifestView view;
        std::string error;
        if (ReadPluginManifest(modules[i], view, error) || !view.modulePath.empty()) {
            if (!view.modulePath.empty() && (GetProcAddress(modules[i], "GtaMcpGetManifest") || !view.patches.empty())) result.push_back(std::move(view));
        }
    }
    return result;
}

static Json GetPluginStatusObject(const std::string& pluginName, PluginManifestView* manifestOut) {
    HMODULE module = ResolveLoadedModule(pluginName);
    if (!module) throw BridgeError("MODULE_NOT_LOADED", "module not loaded: " + pluginName);
    Json result = {{"module", pluginName}};

    PluginManifestView manifest;
    std::string manifestError;
    bool hasManifest = ReadPluginManifest(module, manifest, manifestError);
    if (hasManifest) {
        Json patches = Json::array();
        for (const auto& p : manifest.patches) {
            patches.push_back({{"address", p.address}, {"size", p.size}, {"purpose", p.purpose}});
        }
        result["manifest"] = {{"name", manifest.name}, {"patches", patches}};
        if (manifestOut) *manifestOut = manifest;
    } else if (!manifestError.empty()) {
        result["manifestError"] = manifestError;
    }

    auto statusFn = reinterpret_cast<const char* (*)()>(GetProcAddress(module, "GtaMcpTestStatus"));
    if (statusFn) {
        const char* raw = CallStatusRaw(statusFn);
        if (raw && !IsBadReadPtr(raw, 1)) {
            Json parsed = Json::parse(raw, nullptr, false);
            if (!parsed.is_discarded()) result["status"] = std::move(parsed);
            else result["statusRaw"] = raw;
        }
    }

    auto logPtr = reinterpret_cast<char*>(GetProcAddress(module, "GtaMcpDebugLog"));
    auto lenPtr = reinterpret_cast<int*>(GetProcAddress(module, "GtaMcpDebugLen"));
    if (logPtr && lenPtr && !IsBadReadPtr(lenPtr, sizeof(int))) {
        int len = *lenPtr;
        if (len >= 0) {
            int capped = std::min(len, 65536);
            result["legacyLog"] = std::string(logPtr, capped);
            result["legacyLogTruncated"] = len > capped;
        } else {
            result["legacyLogError"] = "negative GtaMcpDebugLen rejected";
        }
    }
    return result;
}

static Json ReadPluginCounter(const std::string& pluginName, const std::string& counter) {
    Json status = GetPluginStatusObject(pluginName);
    if (status.contains("status") && status["status"].is_object()) {
        const auto& s = status["status"];
        if (s.contains("hits") && s["hits"].is_object() && s["hits"].contains(counter)) return s["hits"][counter];
        if (s.contains(counter)) return s[counter];
    }
    return nullptr;
}

// ---- module / original byte inspection ------------------------------------

static bool GetModuleRange(uintptr_t address, HMODULE* outModule, uintptr_t* outBase, uintptr_t* outEnd) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(address), &module) || !module) return false;
    MODULEINFO info{};
    if (!GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) return false;
    if (outModule) *outModule = module;
    if (outBase) *outBase = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
    if (outEnd) *outEnd = reinterpret_cast<uintptr_t>(info.lpBaseOfDll) + info.SizeOfImage;
    return true;
}

static std::string ModuleNameForAddress(uintptr_t address) {
    HMODULE module = nullptr;
    if (!GetModuleRange(address, &module, nullptr, nullptr)) return "";
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    return ModuleBaseName(path);
}

static bool ReadOriginalBytesFromDisk(uintptr_t address, size_t size, std::vector<uint8_t>& out) {
    HMODULE module = nullptr;
    uintptr_t base = 0;
    if (!GetModuleRange(address, &module, &base, nullptr)) return false;
    char path[MAX_PATH] = {};
    if (!GetModuleFileNameA(module, path, MAX_PATH)) return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (image.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    if (dos->e_lfanew < 0 || (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS) > image.size()) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    uintptr_t rva = address - base;
    if (rva + size <= nt->OptionalHeader.SizeOfHeaders) {
        out.assign(image.begin() + rva, image.begin() + rva + size);
        return true;
    }
    const auto* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, section++) {
        uintptr_t start = section->VirtualAddress;
        uintptr_t span = std::max<uintptr_t>(section->Misc.VirtualSize, section->SizeOfRawData);
        if (rva < start || rva + size > start + span) continue;
        uintptr_t offset = section->PointerToRawData + (rva - start);
        if (offset + size > image.size()) return false;
        out.assign(image.begin() + offset, image.begin() + offset + size);
        return true;
    }
    return false;
}

static Json BytesToJson(const std::vector<uint8_t>& bytes) {
    std::ostringstream o;
    for (size_t i = 0; i < bytes.size(); i++) {
        if (i) o << ' ';
        o << std::hex << std::setw(2) << std::setfill('0') << (int)bytes[i];
    }
    return o.str();
}

static Json InspectHook(uintptr_t address, size_t size) {
    if (address < 0x10000 || IsBadReadPtr(reinterpret_cast<void*>(address), size))
        throw BridgeError("BAD_ADDRESS", "address is not readable");
    std::vector<uint8_t> current(size);
    memcpy(current.data(), reinterpret_cast<void*>(address), size);
    std::vector<uint8_t> original;
    bool hasOriginal = ReadOriginalBytesFromDisk(address, size, original);

    Json result = {
        {"address", address},
        {"size", size},
        {"module", ModuleNameForAddress(address)},
        {"currentBytes", BytesToJson(current)},
        {"changed", hasOriginal ? (current != original) : true},
        {"originalFromDisk", hasOriginal}
    };
    if (hasOriginal) {
        result["originalBytes"] = BytesToJson(original);
        result["restoredToOriginal"] = current == original;
        Json diff = Json::array();
        for (size_t i = 0; i < size; i++) {
            if (current[i] != original[i]) diff.push_back({{"offset", i}, {"original", original[i]}, {"current", current[i]}});
        }
        result["diff"] = diff;
    }

    // Decode the common x86 hook forms placed at the target address.
    if (size >= 5 && (current[0] == 0xE8 || current[0] == 0xE9)) {
        int32_t rel = 0;
        memcpy(&rel, &current[1], 4);
        uintptr_t target = address + 5 + rel;
        result["hook"] = {
            {"kind", current[0] == 0xE9 ? "jmp" : "call"},
            {"targetAddress", target},
            {"targetModule", ModuleNameForAddress(target)}
        };
    } else if (size >= 2 && current[0] == 0xEB) {
        int8_t rel = (int8_t)current[1];
        uintptr_t target = address + 2 + rel;
        result["hook"] = {{"kind", "short-jmp"}, {"targetAddress", target}, {"targetModule", ModuleNameForAddress(target)}};
    }

    Json claims = Json::array();
    for (const auto& manifest : EnumeratePluginManifests()) {
        for (const auto& patch : manifest.patches) {
            if (address < patch.address + patch.size && patch.address < address + size) {
                claims.push_back({{"module", manifest.moduleName}, {"manifestName", manifest.name},
                                  {"address", patch.address}, {"size", patch.size}, {"purpose", patch.purpose}});
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_patchMutex);
        for (const auto& patch : g_bridgePatches) {
            if (address < patch.address + patch.size && patch.address < address + size) {
                claims.push_back({{"module", "debug_bridge.asi"}, {"manifestName", "debug_bridge"},
                                  {"address", patch.address}, {"size", patch.size}, {"purpose", patch.purpose}});
            }
        }
    }
    if (!claims.empty()) result["claims"] = claims;
    return result;
}

struct PatchClaim {
    std::string module;
    std::string label;
    uintptr_t address;
    uint32_t size;
    std::string purpose;
};

static Json HandleHookInspect(const std::string& args) {
    require(jsonHasKey(args, "address"), "BAD_ARGUMENT", "address is required");
    uintptr_t address = (uintptr_t)jsonGetNum(args, "address");
    int size = (int)jsonGetNum(args, "size", 16);
    require(size >= 1 && size <= 64, "BAD_ARGUMENT", "size must be 1..64");
    return InspectHook(address, (size_t)size).dump();
}

static Json HandleConflictCheck(const std::string& args) {
    std::vector<PatchClaim> claims;
    for (const auto& manifest : EnumeratePluginManifests()) {
        for (const auto& p : manifest.patches) {
            claims.push_back({ manifest.moduleName, manifest.name, p.address, p.size, p.purpose });
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_patchMutex);
        for (const auto& p : g_bridgePatches) {
            claims.push_back({ "debug_bridge.asi", "debug_bridge", p.address, (uint32_t)p.size, p.purpose });
        }
    }
    Json conflicts = Json::array();
    for (size_t i = 0; i < claims.size(); i++) {
        for (size_t j = i + 1; j < claims.size(); j++) {
            const auto& a = claims[i];
            const auto& b = claims[j];
            if (a.address < b.address + b.size && b.address < a.address + a.size) {
                conflicts.push_back({
                    {"a", {{"module", a.module}, {"label", a.label}, {"address", a.address}, {"size", a.size}, {"purpose", a.purpose}}},
                    {"b", {{"module", b.module}, {"label", b.label}, {"address", b.address}, {"size", b.size}, {"purpose", b.purpose}}}
                });
            }
        }
    }
    Json inspected = Json::array();
    if (const Json& raw = parsedArgs(args); raw.contains("addresses") && raw["addresses"].is_array()) {
        for (const auto& item : raw["addresses"]) {
            if (!item.is_number()) throw BridgeError("BAD_ARGUMENT", "addresses must be numeric");
            uintptr_t addr = (uintptr_t)item.get<double>();
            inspected.push_back(InspectHook(addr, 16));
        }
    }
    Json patches = Json::array();
    for (const auto& c : claims) patches.push_back({{"module", c.module}, {"label", c.label}, {"address", c.address}, {"size", c.size}, {"purpose", c.purpose}});
    return Json({{"conflicts", conflicts}, {"patches", patches}, {"inspected", inspected}}).dump();
}

// ---- state conditions -----------------------------------------------------

static Json ReadStateValue(const std::string& args, const std::string& path) {
    CPlayerPed* player = FindPlayerPed(0);
    if (startsWith(path, "player.")) {
        if (!player) return nullptr;
        std::string field = path.substr(7);
        if (field == "health") return player->m_fHealth;
        if (field == "armour") return player->m_fArmour;
        if (field == "maxHealth") return player->m_fMaxHealth;
        if (field == "inVehicle") return (bool)player->bInVehicle;
        if (field == "vehicleHandle") { CVehicle* v = FindPlayerVehicle(0, false); return v ? Json(VehicleToHandle(v)) : Json(-1); }
        if (field == "wanted") return player->m_pPlayerData && player->m_pPlayerData->m_pWanted ? (int)player->m_pPlayerData->m_pWanted->m_nWantedLevel : 0;
        if (field == "money") return CWorld::Players[0].m_nMoney;
        if (field == "interior") return (int)player->m_nAreaCode;
        if (field == "x" || field == "y" || field == "z") { CVector p = player->GetPosition(); return field == "x" ? p.x : field == "y" ? p.y : p.z; }
        if (field == "heading") return player->GetHeading() * 57.2957795f;
        throw BridgeError("BAD_ARGUMENT", "unknown player state field: " + field);
    }
    if (startsWith(path, "vehicle.")) {
        CVehicle* veh = jsonHasKey(args, "handle") ? HandleToVehicle((int)jsonGetNum(args, "handle")) : FindPlayerVehicle(0, false);
        std::string field = path.substr(8);
        if (!veh) return nullptr;
        if (field == "health") return veh->m_fHealth;
        if (field == "speed") return veh->m_vecMoveSpeed.Magnitude() * 50.0f;
        if (field == "gear") return (int)veh->m_nCurrentGear;
        if (field == "engineOn") return (bool)veh->bEngineOn;
        if (field == "doorLock") return (int)veh->m_eDoorLock;
        if (field == "modelId") return (int)veh->m_nModelIndex;
        if (field == "driverHandle") return veh->m_pDriver ? PedToHandle(veh->m_pDriver) : -1;
        throw BridgeError("BAD_ARGUMENT", "unknown vehicle state field: " + field);
    }
    if (startsWith(path, "ped.")) {
        require(jsonHasKey(args, "handle"), "BAD_ARGUMENT", "ped state requires handle");
        CPed* ped = HandleToPed((int)jsonGetNum(args, "handle"));
        std::string field = path.substr(4);
        if (!ped) return nullptr;
        if (field == "health") return ped->m_fHealth;
        if (field == "armour") return ped->m_fArmour;
        if (field == "alive") return (bool)ped->IsAlive();
        if (field == "modelId") return (int)ped->m_nModelIndex;
        if (field == "x" || field == "y" || field == "z") { CVector p = ped->GetPosition(); return field == "x" ? p.x : field == "y" ? p.y : p.z; }
        throw BridgeError("BAD_ARGUMENT", "unknown ped state field: " + field);
    }
    if (path == "world.hour") return (int)CClock::ms_nGameClockHours;
    if (path == "world.minute") return (int)CClock::ms_nGameClockMinutes;
    if (startsWith(path, "stat.")) {
        require(jsonHasKey(args, "statId"), "BAD_ARGUMENT", "stat state requires statId");
        int statId = (int)jsonGetNum(args, "statId");
        require(statId >= 0 && statId <= 350, "BAD_ARGUMENT", "statId out of range");
        return CStats::GetStatValue((unsigned short)statId);
    }
    if (startsWith(path, "plugin.")) {
        std::string pluginName = jsonGetStr(args, "pluginName");
        require(!pluginName.empty(), "BAD_ARGUMENT", "plugin state requires pluginName");
        std::string rest = path.substr(7);
        if (startsWith(rest, "hit.")) return ReadPluginCounter(pluginName, rest.substr(4));
        Json status = GetPluginStatusObject(pluginName);
        if (status.contains("status") && status["status"].is_object() && status["status"].contains(rest)) return status["status"][rest];
        return nullptr;
    }
    throw BridgeError("BAD_ARGUMENT", "unknown state path: " + path);
}

static bool JsonValuesEqual(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) return a.get<double>() == b.get<double>();
    return a == b;
}

static Json EvaluateCondition(const std::string& args) {
    std::string path = jsonGetStr(args, "path");
    std::string op = jsonGetStr(args, "op", "eq");
    require(!path.empty(), "BAD_ARGUMENT", "condition path is required");
    Json expected = nullptr;
    if (const Json& raw = parsedArgs(args); raw.contains("value")) expected = raw["value"];
    Json actual = ReadStateValue(args, path);
    bool passed = false;
    if (op == "exists") passed = !actual.is_null();
    else if (op == "truthy") passed = actual.is_null() ? false : actual.is_boolean() ? actual.get<bool>() : actual.is_number() ? actual.get<double>() != 0 : actual.is_string() ? !actual.get<std::string>().empty() : true;
    else if (op == "falsy") passed = actual.is_null() ? true : actual.is_boolean() ? !actual.get<bool>() : actual.is_number() ? actual.get<double>() == 0 : actual.is_string() ? actual.get<std::string>().empty() : false;
    else if (actual.is_null()) passed = false;
    else if (op == "eq") passed = JsonValuesEqual(actual, expected);
    else if (op == "ne") passed = !JsonValuesEqual(actual, expected);
    else if (op == "gt" || op == "gte" || op == "lt" || op == "lte") {
        require(actual.is_number() && expected.is_number(), "BAD_ARGUMENT", "ordered comparison requires numeric values");
        double a = actual.get<double>(), b = expected.get<double>();
        passed = op == "gt" ? a > b : op == "gte" ? a >= b : op == "lt" ? a < b : a <= b;
    } else {
        throw BridgeError("BAD_ARGUMENT", "unknown condition op: " + op);
    }
    return Json({{"passed", passed}, {"path", path}, {"op", op}, {"actual", actual}, {"expected", expected}});
}

struct PendingWatch {
    int id;
    std::string args;
    ULONGLONG deadlineMs;
};
static std::vector<PendingWatch> g_watches;

static void ProcessWatchesGameThread(ULONGLONG nowMs) {
    std::vector<std::string> outgoing;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        for (auto it = g_watches.begin(); it != g_watches.end();) {
            if (nowMs >= it->deadlineMs) {
                outgoing.push_back(makeErrLine(it->id, "TIMEOUT", "condition not met before timeout"));
                it = g_watches.erase(it);
                continue;
            }
            try {
                Json result = EvaluateCondition(it->args);
                if (result["passed"].get<bool>()) {
                    result["matched"] = true;
                    outgoing.push_back(makeOkLine(it->id, result));
                    it = g_watches.erase(it);
                    continue;
                }
            } catch (const BridgeError& e) {
                outgoing.push_back(makeErrLine(it->id, e.code, e.message));
                it = g_watches.erase(it);
                continue;
            } catch (const std::exception& e) {
                outgoing.push_back(makeErrLine(it->id, "INTERNAL", e.what()));
                it = g_watches.erase(it);
                continue;
            }
            ++it;
        }
        for (const auto& line : outgoing) enqueueLineLocked(line);
    }
}

static void ExpireWatchesPipeThread(ULONGLONG nowMs) {
    std::lock_guard<std::mutex> lk(g_mutex);
    for (auto it = g_watches.begin(); it != g_watches.end();) {
        if (nowMs >= it->deadlineMs) {
            enqueueLineLocked(makeErrLine(it->id, "TIMEOUT", "condition not met before timeout"));
            it = g_watches.erase(it);
        } else ++it;
    }
}

// ---- call_function registry ------------------------------------------------

struct FunctionSignature {
    const char* name;
    uintptr_t address;
    const char* convention;
    std::vector<const char*> argTypes;
    const char* returnType;
    const char* source;
};

static const std::vector<FunctionSignature>& FunctionRegistry() {
    static const std::vector<FunctionSignature> registry = {
        { "IsForegroundApp", 0x746060, "cdecl", {}, "bool", "gta-reversed WinMain.cpp 0x746060; verified exe bytes 0x427101ca" },
        { "CStats::GetStatValue", 0x558E40, "cdecl", { "int" }, "float", "gta-reversed Stats.cpp 0x558E40; plugin-sdk CStats.cpp; verified exe" },
        { "CStats::SetStatValue", 0x55A070, "cdecl", { "int", "float" }, "void", "gta-reversed Stats.cpp 0x55A070; plugin-sdk CStats.cpp; verified exe" },
        { "CStats::IsStatFloat", 0x558E30, "cdecl", { "int" }, "bool", "gta-reversed Stats.cpp 0x558E30; verified exe" },
        { "CGenericGameStorage::CheckSlotDataValid", 0x5D1380, "cdecl", { "int" }, "bool", "gta-reversed GenericGameStorage.cpp 0x5D1380; verified exe signature (1 arg)" },
    };
    return registry;
}

static Json HandleCallFunction(const std::string& args) {
    std::string name = jsonGetStr(args, "name");
    require(!name.empty(), "BAD_ARGUMENT", "function name is required");
    const FunctionSignature* sig = nullptr;
    for (const auto& entry : FunctionRegistry()) if (name == entry.name) { sig = &entry; break; }
    if (!sig) throw BridgeError("UNKNOWN_FUNCTION", "function is not in the call registry: " + name);

    std::vector<Json> callArgs;
    if (const Json& raw = parsedArgs(args); raw.contains("args")) {
        if (!raw["args"].is_array()) throw BridgeError("BAD_ARGUMENT", "args must be an array");
        callArgs = raw["args"].get<std::vector<Json>>();
    }
    require(callArgs.size() == sig->argTypes.size(), "BAD_ARGUMENT", "argument count does not match registered signature");
    for (size_t i = 0; i < callArgs.size(); i++) {
        std::string type = sig->argTypes[i];
        if (type == "int") require(callArgs[i].is_number_integer(), "BAD_ARGUMENT", "int argument must be an integer");
        else if (type == "float") require(callArgs[i].is_number(), "BAD_ARGUMENT", "float argument must be a number");
    }

    Json result = nullptr;
    auto addr = sig->address;
    if (sig->argTypes.empty()) {
        if (std::string(sig->returnType) == "bool") result = ((bool(__cdecl*)())addr)();
        else if (std::string(sig->returnType) == "float") result = ((float(__cdecl*)())addr)();
        else { ((void(__cdecl*)())addr)(); result = nullptr; }
    } else if (sig->argTypes.size() == 1 && std::string(sig->argTypes[0]) == "int") {
        int a = callArgs[0].get<int>();
        if (std::string(sig->returnType) == "float") result = ((float(__cdecl*)(int))addr)(a);
        else if (std::string(sig->returnType) == "bool") result = ((bool(__cdecl*)(int))addr)(a);
        else { ((void(__cdecl*)(int))addr)(a); result = nullptr; }
    } else if (sig->argTypes.size() == 2 && std::string(sig->argTypes[0]) == "int" && std::string(sig->argTypes[1]) == "float") {
        int a = callArgs[0].get<int>();
        float b = callArgs[1].get<float>();
        ((void(__cdecl*)(int, float))addr)(a, b);
        result = nullptr;
    } else {
        throw BridgeError("BAD_SIGNATURE", "no runtime invoker for registered signature");
    }
    return Json({{"name", name}, {"address", addr}, {"result", result}}).dump();
}

static std::string HandleSaveLoad(const std::string& args) {
    int slot = (int)jsonGetNum(args, "slot", 0);
    require(slot >= 0 && slot < 8, "BAD_ARGUMENT", "slot must be 0..7");
    CFileMgr::SetDirMyDocuments();
    // A previous failed slot check leaves s_PcSaveHelper.error non-zero, which
    // makes CheckDataNotCorrupt reject subsequent valid files. Reset it first.
    PcSaveHelper.nErrorCode = SAVESTATUS_SUCCESSFUL;
    CGenericGameStorage::ms_bFailed = false;
    bool valid = ((bool(__cdecl*)(int))0x5D1380)(slot);
    if (!valid) throw BridgeError("SAVE_INVALID", "save slot is empty or corrupt: " + std::to_string(slot));
    // Offsets verified against the 1.0 US exe (DoSettingsBeforeStartingAGame
    // writes +0x32 and +0x5D; CGame::InitialiseWhenRestarting reads +0x60).
    auto* menu = reinterpret_cast<uint8_t*>(&FrontEndMenuManager);
    menu[0x15F] = (uint8_t)slot; // m_SelectedSlot
    FrontEndMenuManager.DoSettingsBeforeStartingAGame();
    menu[0x32] = 1;              // m_bDontDrawFrontEnd
    menu[0x60] = 1;              // m_bLoadingData (full restart/load sequence)
    g_restoreGameDirAfterLoad.store(true);
    BridgeLog("save_load: requested slot %d via full menu load sequence", slot);
    return Json({{"requested", true}, {"slot", slot}, {"method", "full_menu_load_sequence"}}).dump();
}

// ---- deferred plugin actions ---------------------------------------------
// Plugin load/unload mutates the plugin-sdk event lists (and may restore code
// bytes). Running it inside a gameProcessEvent callback would modify the list
// currently being iterated by std::for_each; defer to drawingEvent instead.

static std::string ResolvePluginPath(const std::string& rawPath) {
    if (rawPath.empty()) return rawPath;
    bool isAbsolute = (rawPath.size() >= 2 && rawPath[1] == ':') || rawPath.rfind("\\\\", 0) == 0 || rawPath.rfind("//", 0) == 0;
    if (isAbsolute) return rawPath;
    if (rawPath[0] == '\\' || rawPath[0] == '/') return g_gameDir + rawPath;
    return g_gameDir + "\\" + rawPath;
}

static Json DoPluginLoad(const std::string& rawPath) {
    require(!rawPath.empty(), "BAD_ARGUMENT", "path required");
    std::string path = ResolvePluginPath(rawPath);
    BridgeLog("plugin_load: loading %s", path.c_str());
    HMODULE hMod = LoadLibraryA(path.c_str());
    if (!hMod) {
        DWORD err = GetLastError();
        BridgeLog("plugin_load: LoadLibrary failed err=%lu", err);
        throw BridgeError("LOAD_FAILED", "LoadLibrary failed with error " + std::to_string(err));
    }
    BridgeLog("plugin_load: loaded successfully %s at %p", path.c_str(), hMod);
    return Json({{"loaded", true}, {"handle", reinterpret_cast<uintptr_t>(hMod)}, {"module", ModuleBaseName(path)}});
}

static Json DoPluginUnload(const std::string& rawName) {
    require(!rawName.empty(), "BAD_ARGUMENT", "pluginName required");
    require(rawName.find("debug_bridge") == std::string::npos, "BAD_ARGUMENT", "cannot unload debug_bridge.asi itself");
    HMODULE hMod = ResolveLoadedModule(rawName);
    if (!hMod) throw BridgeError("MODULE_NOT_LOADED", "module not loaded: " + rawName);
    std::string baseName = ModuleBaseName(rawName);
    BridgeLog("plugin_unload: unloading %s at %p", baseName.c_str(), hMod);
    using UnloadFn = void(*)();
    UnloadFn fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "GtaMcpUnload"));
    if (!fn) fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "PluginUnload"));
    if (!fn) fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "OnUnload"));
    if (fn) {
        BridgeLog("plugin_unload: calling exported unload function");
        if (!CallUnloadRaw(fn))
            throw BridgeError("UNLOAD_FAILED", "plugin unload export raised an exception");
    }
    BOOL freed = FreeLibrary(hMod);
    Sleep(5);
    HMODULE still = GetModuleHandleA(baseName.c_str());
    if (still) {
        BridgeLog("plugin_unload: %s still loaded at %p after FreeLibrary (refcount/in-use)", baseName.c_str(), still);
        throw BridgeError("MODULE_STILL_LOADED", "module is still loaded after FreeLibrary; a reference count or active callback keeps it alive");
    }
    if (!freed) BridgeLog("plugin_unload: FreeLibrary returned FALSE for %s", baseName.c_str());
    return Json({{"unloaded", true}, {"verifiedGone", true}, {"module", baseName}});
}

static Json DoPluginReload(const std::string& rawName, const std::string& rawPath) {
    std::string name = rawName;
    std::string path = rawPath.empty() ? rawName : rawPath;
    require(!(name.empty() && path.empty()), "BAD_ARGUMENT", "pluginName or path required");
    if (name.empty()) name = ModuleBaseName(path);
    require(name.find("debug_bridge") == std::string::npos, "BAD_ARGUMENT", "cannot reload debug_bridge.asi itself");
    path = ResolvePluginPath(path);
    HMODULE hMod = ResolveLoadedModule(name);
    if (hMod) {
        BridgeLog("plugin_reload: unloading previous instance of %s at %p", name.c_str(), hMod);
        using UnloadFn = void(*)();
        UnloadFn fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "GtaMcpUnload"));
        if (!fn) fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "PluginUnload"));
        if (!fn) fn = reinterpret_cast<UnloadFn>(GetProcAddress(hMod, "OnUnload"));
        if (fn && !CallUnloadRaw(fn))
            throw BridgeError("UNLOAD_FAILED", "previous plugin unload export raised an exception");
        FreeLibrary(hMod);
        Sleep(5);
        HMODULE still = GetModuleHandleA(name.c_str());
        if (still) {
            BridgeLog("plugin_reload: %s still loaded after FreeLibrary at %p", name.c_str(), still);
            throw BridgeError("MODULE_STILL_LOADED", "previous module is still loaded; reload aborted");
        }
    }
    BridgeLog("plugin_reload: loading %s", path.c_str());
    HMODULE hNewMod = LoadLibraryA(path.c_str());
    if (!hNewMod) {
        DWORD err = GetLastError();
        BridgeLog("plugin_reload: LoadLibrary failed err=%lu", err);
        throw BridgeError("LOAD_FAILED", "LoadLibrary failed with error " + std::to_string(err));
    }
    BridgeLog("plugin_reload: reloaded successfully %s at %p", path.c_str(), hNewMod);
    return Json({{"reloaded", true}, {"handle", reinterpret_cast<uintptr_t>(hNewMod)}, {"module", ModuleBaseName(path)}});
}

struct DeferredPluginAction {
    int id;
    std::string kind;
    std::string name;
    std::string path;
};
static std::vector<DeferredPluginAction> g_pluginActions;

static void QueuePluginAction(const DeferredPluginAction& action) {
    std::lock_guard<std::mutex> lk(g_mutex);
    g_pluginActions.push_back(action);
}

static void ProcessDeferredPluginActions() {
    std::vector<DeferredPluginAction> actions;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        actions.swap(g_pluginActions);
    }
    for (const auto& action : actions) {
        try {
            Json result;
            if (action.kind == "load") result = DoPluginLoad(action.path);
            else if (action.kind == "unload") result = DoPluginUnload(action.name);
            else result = DoPluginReload(action.name, action.path);
            enqueueOk(action.id, result);
        } catch (const BridgeError& e) {
            enqueueError(action.id, e.code, e.message);
        } catch (const std::exception& e) {
            enqueueError(action.id, "INTERNAL", e.what());
        }
    }
}

