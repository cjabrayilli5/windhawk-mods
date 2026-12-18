// ==WindhawkMod==
// @id              az-keyboard-helper
// @name            AZ Keyboard Helper (üü -> w & Symbol Mode)
// @description     Azerbaijani (AZ) Latin keyboard helper: double-tap Ü -> W, Ctrl+Alt symbols, plus a toggleable "Symbol Mode" that types US-style symbols while the layout stays Azerbaijani.
// @version         1.3.0
// @author          gabr1el
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lgdi32 -luser32 -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# AZ Keyboard Helper

Runs inside `explorer.exe`. A named mutex guarantees that only ONE explorer process
installs the global keyboard hook.

## Features
* **Double-tap Ü -> W**: press the physical `W` key twice quickly -> `w` / `W`
  (CapsLock aware). Every further tap adds another `w`. AZ (Latin) layout only.
* **Ctrl+Alt symbols** (left Alt, works even when Symbol Mode is off):
  `Ctrl+Alt+key` types the unshifted US symbol and `Ctrl+Shift+Alt+key` the shifted
  one, for ö ğ ı ə ç ş "." backslash and backtick. `Ctrl+Shift+Alt+2 3 4 6 7`
  types `@ # $ ^ &`.
* **Symbol Mode**: US-style symbols while the OS layout stays Azerbaijani.
  * `Shift+2 3 4 6 7` -> `@ # $ ^ &`
  * `[ { ] }` on ö ğ, `; : ' "` on ı ə, `, < . >` on ç ş, `/ ?` on the AZ "." key
  * `\ |` and `` ` ~ ``
* **Toggle**: tap `Ctrl+Shift+Alt` together (left Alt) and release WITHOUT pressing
  any other key. Alternatively use Pause/Break or Scroll Lock (see Settings).
* **Exclusion list**, **Remember mode**, on-screen notification.

## Notes
* In Symbol Mode the letters ö ğ ı ə ç ş are unavailable until you switch it off.
* Windows blocks injected input into windows of a HIGHER integrity level (UIPI), e.g.
  programs running as administrator. The original keys pass through there.
* Troubleshooting a key: enable "Log key codes", reload the mod, press the key and read
  `vk=... scan=...` in the Windhawk log.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- doubleTapMs: 450
  $name: Double-tap window (ms)
  $description: Maximum delay between the two physical W key presses (150-1500)
- enableDoubleTapW: true
  $name: Enable double-tap Ü -> W
- requireAzLayout: true
  $name: Symbols act only when the active keyboard layout is Azerbaijani
- toggleHotkey: chord
  $name: Symbol Mode toggle key
  $options:
  - chord: Ctrl+Shift+Alt (tap together, release without any other key)
  - pause: Pause/Break key
  - scrolllock: Scroll Lock key
- remapNumberRow: true
  $name: Remap number row (Shift+2 3 4 6 7)
- remapPunctuation: true
  $name: Remap punctuation keys (; ' , . /)
- remapBrackets: true
  $name: Remap [ ] keys (ö ğ on the AZ layout)
- ctrlAltSymbols: true
  $name: Ctrl+Alt symbols (works even when Symbol Mode is off)
- remapOther: true
  $name: Remap backslash and backtick keys (\ | ` ~)
- excludedApps: ""
  $name: Excluded programs
  $description: Comma separated exe names where the mod is inactive, e.g. game.exe, mstsc.exe
- rememberMode: false
  $name: Remember Symbol Mode after restart
- osdEnabled: true
  $name: Show on-screen notification
- osdPosition: center
  $name: Notification position
  $options:
  - center: Center of the screen
  - bottom: Bottom of the screen
- osdLanguage: az
  $name: Notification language
  $options:
  - az: Azerbaijani
  - en: English
- osdTimeoutMs: 1500
  $name: Notification duration (ms)
- logKeys: false
  $name: Debug - log key codes (vk / scan) in the Windhawk log
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <wchar.h>
#include <wctype.h>
#include <string>
#include <vector>
#include <utility>

// ============================================================================
//  Constants
// ============================================================================

static const DWORD     kChordMaxMs      = 1500;         // max time the 3 modifiers may be held to count as a "tap"
static const DWORD     kStaleSwallowMs  = 1500;         // a "swallowed/down" flag older than this is considered lost
static const DWORD     kTargetCacheMs   = 3000;         // how long the foreground-window checks are cached
static const ULONG_PTR kInjectTag       = 0x415A4B42;   // "AZKB" signature on our synthetic input
static const WORD      kMenuMaskVk      = 0xE8;         // unassigned VK, used to cancel Alt-menu activation
static const DWORD     kScanW           = 0x11;         // physical W key (types ü on the AZ layout)
static const wchar_t   kOsdClassName[]  = L"AZKeyboardHelperOSD";
static const wchar_t   kMutexName[]     = L"Local\\AZKeyboardHelper_SingleHook";

#define WM_APP_SHOW_OSD   (WM_APP + 1)
#define OSD_TIMER_ID      1

#ifndef LANG_AZERI
#define LANG_AZERI 0x2C
#endif
#ifndef SUBLANG_AZERI_LATIN
#define SUBLANG_AZERI_LATIN 0x01
#endif

// ============================================================================
//  Settings
// ============================================================================

struct Settings {
    DWORD doubleTapMs      = 450;
    bool  enableDoubleTapW = true;
    bool  requireAz        = true;
    int   hotkeyMode       = 0;      // 0 = Ctrl+Shift+Alt chord, 1 = Pause, 2 = Scroll Lock
    bool  remapNumberRow   = true;
    bool  remapPunct       = true;
    bool  remapBrackets    = true;
    bool  ctrlAltSymbols   = true;
    bool  remapOther       = true;
    bool  rememberMode     = false;
    bool  osdEnabled       = true;
    bool  osdBottom        = false;
    bool  osdEnglish       = false;
    UINT  osdTimeoutMs     = 1500;
    bool  logKeys          = false;
};
static Settings g_cfg;

// Excluded programs (lower-case, without ".exe"). Protected by a lock because the
// settings callback and the hook thread run on different threads.
static SRWLOCK                   g_cfgLock    = SRWLOCK_INIT;
static std::vector<std::wstring> g_excluded;
static volatile LONG             g_cfgVersion = 0;

static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static std::wstring NormalizeExeName(const wchar_t* s)
{
    std::wstring r(s);
    for (wchar_t& c : r) c = (wchar_t)towlower(c);
    if (r.size() > 4 && r.compare(r.size() - 4, 4, L".exe") == 0)
        r.resize(r.size() - 4);
    return r;
}

static void ParseExcludedList(PCWSTR s, std::vector<std::wstring>& out)
{
    std::wstring cur;
    for (const wchar_t* p = s;; ++p) {
        const wchar_t c = *p;
        if (c == L',' || c == L';' || c == L'|' || c == L'\n' || c == L'\r' || c == 0) {
            const size_t b = cur.find_first_not_of(L" \t\"");
            const size_t e = cur.find_last_not_of(L" \t\"");
            if (b != std::wstring::npos)
                out.push_back(NormalizeExeName(cur.substr(b, e - b + 1).c_str()));
            cur.clear();
            if (c == 0) break;
        } else {
            cur += c;
        }
    }
}

static void LoadSettings()
{
    g_cfg.doubleTapMs      = (DWORD)ClampInt(Wh_GetIntSetting(L"doubleTapMs"), 150, 1500);
    g_cfg.enableDoubleTapW = Wh_GetIntSetting(L"enableDoubleTapW") != 0;
    g_cfg.requireAz        = Wh_GetIntSetting(L"requireAzLayout") != 0;
    g_cfg.remapNumberRow   = Wh_GetIntSetting(L"remapNumberRow") != 0;
    g_cfg.remapPunct       = Wh_GetIntSetting(L"remapPunctuation") != 0;
    g_cfg.remapBrackets    = Wh_GetIntSetting(L"remapBrackets") != 0;
    g_cfg.ctrlAltSymbols   = Wh_GetIntSetting(L"ctrlAltSymbols") != 0;
    g_cfg.remapOther       = Wh_GetIntSetting(L"remapOther") != 0;
    g_cfg.rememberMode     = Wh_GetIntSetting(L"rememberMode") != 0;
    g_cfg.osdEnabled       = Wh_GetIntSetting(L"osdEnabled") != 0;
    g_cfg.osdTimeoutMs     = (UINT)ClampInt(Wh_GetIntSetting(L"osdTimeoutMs"), 300, 10000);
    g_cfg.logKeys          = Wh_GetIntSetting(L"logKeys") != 0;

    int mode = 0;
    PCWSTR s = Wh_GetStringSetting(L"toggleHotkey");
    if (s) {
        if (wcscmp(s, L"pause") == 0)           mode = 1;
        else if (wcscmp(s, L"scrolllock") == 0) mode = 2;
        Wh_FreeStringSetting(s);
    }
    g_cfg.hotkeyMode = mode;

    g_cfg.osdBottom = false;
    s = Wh_GetStringSetting(L"osdPosition");
    if (s) { g_cfg.osdBottom = (wcscmp(s, L"bottom") == 0); Wh_FreeStringSetting(s); }

    g_cfg.osdEnglish = false;
    s = Wh_GetStringSetting(L"osdLanguage");
    if (s) { g_cfg.osdEnglish = (wcscmp(s, L"en") == 0); Wh_FreeStringSetting(s); }

    std::vector<std::wstring> list;
    s = Wh_GetStringSetting(L"excludedApps");
    if (s) { ParseExcludedList(s, list); Wh_FreeStringSetting(s); }

    AcquireSRWLockExclusive(&g_cfgLock);
    g_excluded = std::move(list);
    ReleaseSRWLockExclusive(&g_cfgLock);

    InterlockedIncrement(&g_cfgVersion);   // invalidates the foreground-window cache
}

// ============================================================================
//  Symbol key table  (matched by PHYSICAL SCAN CODE)
// ============================================================================
//
//  Each row is { group, scanCode, shiftRequired, charWithoutShift, charWithShift }.
//   * group: 0 = number row, 1 = punctuation, 2 = brackets, 3 = backslash/backtick
//   * shiftRequired = true  -> rule fires only while Shift is held.
//   * shiftRequired = false -> rule fires with AND without Shift.
//
//  Physical positions on a standard keyboard (AZ letters in brackets):
//       [ 0x1A ö]  [ 0x1B ğ]  [ 0x27 ı]  [ 0x28 ə]  [ 0x33 ç]  [ 0x34 ş]  [ 0x35 "." on AZ]
// ----------------------------------------------------------------------------

struct SymbolMap {
    int     group;
    DWORD   scan;
    bool    shiftRequired;
    wchar_t plain;     // output when Shift NOT held (ignored if shiftRequired)
    wchar_t shifted;   // output when Shift held
};

static const SymbolMap kSymbolMap[] = {
    // --- group 0: number row (Shift only) ---
    { 0, 0x03, true,  0,     L'@'  },   // 2
    { 0, 0x04, true,  0,     L'#'  },   // 3
    { 0, 0x05, true,  0,     L'$'  },   // 4
    { 0, 0x07, true,  0,     L'^'  },   // 6
    { 0, 0x08, true,  0,     L'&'  },   // 7

    // --- group 1: punctuation (with and without Shift) ---
    { 1, 0x27, false, L';',  L':'  },   // ı key
    { 1, 0x28, false, L'\'', L'"'  },   // ə key
    { 1, 0x33, false, L',',  L'<'  },   // ç key
    { 1, 0x34, false, L'.',  L'>'  },   // ş key
    { 1, 0x35, false, L'/',  L'?'  },   // "." key on the AZ layout

    // --- group 2: brackets (ö and ğ) ---
    { 2, 0x1A, false, L'[',  L'{'  },   // ö key
    { 2, 0x1B, false, L']',  L'}'  },   // ğ key

    // --- group 3: backslash and backtick ---
    { 3, 0x2B, false, L'\\', L'|'  },
    { 3, 0x29, false, L'`',  L'~'  },
};

static bool GroupEnabled(int g)
{
    switch (g) {
    case 0: return g_cfg.remapNumberRow;
    case 1: return g_cfg.remapPunct;
    case 2: return g_cfg.remapBrackets;
    case 3: return g_cfg.remapOther;
    }
    return false;
}

// Symbol Mode layer: returns the replacement character, or 0 if none.
static wchar_t FindMapping(const KBDLLHOOKSTRUCT* kb, bool shift)
{
    // Extended keys (numpad "/" shares scan code 0x35, arrows, etc.) are never remapped.
    if (kb->flags & LLKHF_EXTENDED) return 0;

    for (const SymbolMap& m : kSymbolMap) {
        if (m.scan != kb->scanCode || !GroupEnabled(m.group)) continue;
        if (m.shiftRequired) return shift ? m.shifted : 0;
        return shift ? m.shifted : m.plain;
    }
    return 0;
}

// Ctrl+Alt layer: independent of Symbol Mode and of the group switches.
static wchar_t FindCtrlAltMapping(const KBDLLHOOKSTRUCT* kb, bool shift)
{
    if (kb->flags & LLKHF_EXTENDED) return 0;

    for (const SymbolMap& m : kSymbolMap) {
        if (m.scan != kb->scanCode) continue;
        if (m.shiftRequired) return shift ? m.shifted : 0;
        return shift ? m.shifted : m.plain;
    }
    return 0;
}

// ============================================================================
//  Global state
// ============================================================================

// Thread / hook / window handles
static HANDLE    g_thread       = nullptr;
static DWORD     g_threadId     = 0;
static HANDLE    g_readyEvent   = nullptr;   // set once the thread has a message queue
static HANDLE    g_stopEvent    = nullptr;   // set by Wh_ModUninit
static HHOOK     g_hook         = nullptr;
static HWND      g_osd          = nullptr;
static HINSTANCE g_hInst        = nullptr;
static ATOM      g_classAtom    = 0;

// GDI objects
static HFONT     g_font         = nullptr;
static HBRUSH    g_bgBrush      = nullptr;
static HPEN      g_penOn        = nullptr;
static HPEN      g_penOff       = nullptr;

// OSD metrics
static UINT      g_osdDpi       = 0;
static int       g_osdW         = 0;
static int       g_osdH         = 0;
static int       g_osdRadius    = 0;
static bool      g_osdShowsOn   = false;

// Logic state
static volatile bool g_symbolMode = false;
static bool      g_hotkeyHeld   = false;   // 3 modifiers currently held as a clean chord
static bool      g_chordDirty   = false;   // some other key was used -> not a toggle chord
static DWORD     g_chordStart   = 0;
static bool      g_injecting    = false;

// CapsLock is tracked from key events (GetKeyState is unreliable inside a hook)
static bool      g_capsOn       = false;
static bool      g_capsIsDown   = false;

// Double-tap W state
static bool      g_wValid       = false;
static bool      g_wChain       = false;   // a conversion already happened -> further taps just add 'w'
static bool      g_wLastShift   = false;
static DWORD     g_wLastTime    = 0;
static HWND      g_wHwnd        = nullptr; // window of the first tap
static bool      g_wIsDown      = false;   // physical W held (to ignore auto-repeat)
static DWORD     g_wDownTime    = 0;

// Key-ups that must be swallowed because we swallowed the matching key-down.
// Indexed by scan code (+0x100 for extended keys).
struct KeyGuard { bool swallowed; DWORD time; };
static KeyGuard  g_swallow[512] = {};

// Cache of "can we type into the foreground window / is it excluded"
struct TargetCache {
    HWND  hwnd     = nullptr;
    DWORD tick     = 0;
    LONG  ver      = -1;
    bool  injectOk = false;
    bool  excluded = false;
};
static TargetCache g_target;
static DWORD       g_ownRid = 0x2000;   // own integrity level (medium by default)

// ============================================================================
//  Helpers
// ============================================================================

static inline bool IsDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// State of a specific key; the key currently being processed is taken from the event
// itself because GetAsyncKeyState may not reflect it yet inside the hook.
static inline bool Held(DWORD key, DWORD curVk, bool curDown)
{
    return key == curVk ? curDown : IsDown((int)key);
}

static inline bool IsCtrlVk (DWORD vk) { return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL; }
static inline bool IsShiftVk(DWORD vk) { return vk == VK_SHIFT   || vk == VK_LSHIFT   || vk == VK_RSHIFT;   }
static inline bool IsAltVk  (DWORD vk) { return vk == VK_MENU    || vk == VK_LMENU    || vk == VK_RMENU;    }

static inline DWORD KeyIndex(const KBDLLHOOKSTRUCT* kb)
{
    return (kb->scanCode & 0xFF) | ((kb->flags & LLKHF_EXTENDED) ? 0x100 : 0);
}

static inline void MarkSwallowed(DWORD idx, DWORD now)
{
    g_swallow[idx].swallowed = true;
    g_swallow[idx].time      = now;
}

// True if this key-down is an auto-repeat of a key-down we swallowed. A flag that
// has not been refreshed for a long time means the key-up was lost (Win+L, UAC,
// Ctrl+Alt+Del ...), so it is dropped instead of eating a legitimate key press.
static bool IsRepeatOfSwallowed(DWORD idx, DWORD now)
{
    KeyGuard& g = g_swallow[idx];
    if (!g.swallowed) return false;
    if (now - g.time > kStaleSwallowMs) { g.swallowed = false; return false; }
    g.time = now;
    return true;
}

// ---- Integrity level / UIPI -------------------------------------------------

static DWORD TokenIntegrityRid(HANDLE token)
{
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    if (size == 0) return 0;
    std::vector<BYTE> buf(size);
    if (!GetTokenInformation(token, TokenIntegrityLevel, buf.data(), size, &size)) return 0;
    PTOKEN_MANDATORY_LABEL tml = reinterpret_cast<PTOKEN_MANDATORY_LABEL>(buf.data());
    PSID sid = tml->Label.Sid;
    UCHAR n = *GetSidSubAuthorityCount(sid);
    return n ? *GetSidSubAuthority(sid, n - 1) : 0;
}

static void InitOwnIntegrity()
{
    HANDLE tok = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD rid = TokenIntegrityRid(tok);
        if (rid) g_ownRid = rid;
        CloseHandle(tok);
    }
}

// Re-evaluates the foreground window: may we inject input there (UIPI) and is its
// program in the exclusion list?
// NOTE: SendInput does NOT report UIPI blocking, so this has to be checked up front.
static void RefreshTarget(HWND fg)
{
    g_target.hwnd     = fg;
    g_target.tick     = GetTickCount();
    g_target.ver      = g_cfgVersion;
    g_target.injectOk = false;
    g_target.excluded = false;
    if (!fg) return;

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (!pid) return;

    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return;     // cannot even query it -> protected/elevated: do not touch

    DWORD  rid = 0;
    HANDLE tok = nullptr;
    if (OpenProcessToken(hp, TOKEN_QUERY, &tok)) {
        rid = TokenIntegrityRid(tok);
        CloseHandle(tok);
    }
    g_target.injectOk = (rid != 0 && rid <= g_ownRid);

    wchar_t path[MAX_PATH * 2];
    DWORD   len = sizeof(path) / sizeof(path[0]);
    if (QueryFullProcessImageNameW(hp, 0, path, &len)) {
        const wchar_t* base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        const std::wstring name = NormalizeExeName(base);

        AcquireSRWLockShared(&g_cfgLock);
        for (const std::wstring& ex : g_excluded) {
            if (ex == name) { g_target.excluded = true; break; }
        }
        ReleaseSRWLockShared(&g_cfgLock);
    }
    CloseHandle(hp);
}

// True if the layout of the window that really has keyboard focus is Azerbaijani (Latin).
static bool FocusLayoutIsAz(HWND fg)
{
    DWORD tid = GetWindowThreadProcessId(fg, nullptr);

    GUITHREADINFO gti = { sizeof(gti) };
    if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus)
        tid = GetWindowThreadProcessId(gti.hwndFocus, nullptr);

    HKL hkl = GetKeyboardLayout(tid);
    const LANGID lang = LOWORD((UINT_PTR)hkl);
    return PRIMARYLANGID(lang) == LANG_AZERI && SUBLANGID(lang) == SUBLANG_AZERI_LATIN;
}

// Single gate used before any remapping: foreground window must accept our input,
// must not be excluded and (if needAz) the layout must be Azerbaijani.
static bool CanActOnTarget(bool needAz)
{
    HWND  fg  = GetForegroundWindow();
    DWORD now = GetTickCount();
    if (fg != g_target.hwnd || g_target.ver != g_cfgVersion || now - g_target.tick > kTargetCacheMs)
        RefreshTarget(fg);

    if (!g_target.injectOk || g_target.excluded) return false;
    return !needAz || FocusLayoutIsAz(fg);
}

// ---- SendInput helpers ------------------------------------------------------

static bool SendInputGuarded(INPUT* in, UINT count)
{
    g_injecting = true;
    UINT sent = SendInput(count, in, sizeof(INPUT));
    g_injecting = false;
    return sent == count;      // 0 / partial => failed, caller passes the key through
}

static void FillUnicodeInput(INPUT* in, wchar_t ch)
{
    ZeroMemory(&in[0], sizeof(INPUT));
    in[0].type           = INPUT_KEYBOARD;
    in[0].ki.wScan       = ch;
    in[0].ki.dwFlags     = KEYEVENTF_UNICODE;
    in[0].ki.dwExtraInfo = kInjectTag;
    in[1] = in[0];
    in[1].ki.dwFlags     = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
}

static void FillVkInput(INPUT* in, WORD vk)
{
    ZeroMemory(&in[0], sizeof(INPUT));
    in[0].type           = INPUT_KEYBOARD;
    in[0].ki.wVk         = vk;
    in[0].ki.dwExtraInfo = kInjectTag;
    in[1] = in[0];
    in[1].ki.dwFlags     = KEYEVENTF_KEYUP;
}

static bool SendUnicodeChar(wchar_t ch)
{
    INPUT in[2];
    FillUnicodeInput(in, ch);
    return SendInputGuarded(in, 2);
}

// Backspace followed by a Unicode character in ONE atomic SendInput call.
static bool SendBackspaceThenChar(wchar_t ch)
{
    INPUT in[4];
    FillVkInput(&in[0], VK_BACK);
    FillUnicodeInput(&in[2], ch);
    return SendInputGuarded(in, 4);
}

// A harmless "unassigned" key pressed while Alt is held cancels the menu-bar
// activation that Windows triggers when Alt is pressed and released alone.
static void SendMenuMaskKey()
{
    INPUT in[2];
    FillVkInput(in, kMenuMaskVk);
    SendInputGuarded(in, 2);
}

// Releases the held modifiers, types the character, then presses them again,
// so the app does not treat it as a Ctrl+Alt shortcut.
static bool SendCharWithoutModifiers(wchar_t ch, const WORD* mods, int count)
{
    INPUT in[18] = {};
    UINT n = 0;

    FillVkInput(&in[n], kMenuMaskVk); n += 2;     // no menu / language switch

    for (int i = 0; i < count; ++i, ++n) {
        in[n].type           = INPUT_KEYBOARD;
        in[n].ki.wVk         = mods[i];
        in[n].ki.dwFlags     = KEYEVENTF_KEYUP |
                               (mods[i] == VK_RCONTROL ? KEYEVENTF_EXTENDEDKEY : 0);
        in[n].ki.dwExtraInfo = kInjectTag;
    }

    FillUnicodeInput(&in[n], ch); n += 2;

    for (int i = 0; i < count; ++i, ++n) {
        in[n].type           = INPUT_KEYBOARD;
        in[n].ki.wVk         = mods[i];
        in[n].ki.dwFlags     = (mods[i] == VK_RCONTROL ? KEYEVENTF_EXTENDEDKEY : 0);
        in[n].ki.dwExtraInfo = kInjectTag;
    }

    FillVkInput(&in[n], kMenuMaskVk); n += 2;

    return SendInputGuarded(in, n);
}

static void ToggleSymbolMode(bool maskAltMenu)
{
    g_symbolMode = !g_symbolMode;
    g_wValid     = false;
    if (g_cfg.rememberMode)
        Wh_SetIntValue(L"symbolMode", g_symbolMode ? 1 : 0);
    if (maskAltMenu) SendMenuMaskKey();
    if (g_osd && g_cfg.osdEnabled)
        PostMessageW(g_osd, WM_APP_SHOW_OSD, g_symbolMode ? 1 : 0, 0);
}

// ============================================================================
//  OSD window
// ============================================================================

static UINT GetMonitorDpi(HMONITOR mon)
{
    typedef HRESULT (WINAPI* GetDpiForMonitorFn)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        HMODULE m = LoadLibraryW(L"shcore.dll");
        if (m) fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(m, "GetDpiForMonitor"));
    }
    UINT x = 0, y = 0;
    if (fn && SUCCEEDED(fn(mon, 0 /*MDT_EFFECTIVE_DPI*/, &x, &y)) && x) return x;
    UINT d = GetDpiForSystem();
    return d ? d : 96;
}

static void UpdateOsdMetrics(UINT dpi)
{
    if (dpi == 0) dpi = 96;
    if (dpi == g_osdDpi && g_font) return;

    HFONT nf = CreateFontW(-MulDiv(20, dpi, 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    if (!nf) return;
    if (g_font) DeleteObject(g_font);
    g_font = nf;

    g_osdDpi    = dpi;
    g_osdW      = MulDiv(400, dpi, 96);
    g_osdH      = MulDiv(84,  dpi, 96);
    g_osdRadius = MulDiv(28,  dpi, 96);
}

static LRESULT CALLBACK OsdWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_APP_SHOW_OSD: {
        g_osdShowsOn = (wParam != 0);

        // Show on the monitor of the active window.
        HWND fg = GetForegroundWindow();
        HMONITOR mon = MonitorFromWindow(fg ? fg : hwnd, MONITOR_DEFAULTTOPRIMARY);
        UpdateOsdMetrics(GetMonitorDpi(mon));

        MONITORINFO mi = { sizeof(mi) };
        if (!GetMonitorInfoW(mon, &mi)) {
            mi.rcMonitor = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
            mi.rcWork    = mi.rcMonitor;
        }
        const int x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - g_osdW) / 2;
        const int y = g_cfg.osdBottom
            ? mi.rcWork.bottom - g_osdH - MulDiv(60, g_osdDpi, 96)
            : mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - g_osdH) / 2;

        SetWindowPos(hwnd, HWND_TOPMOST, x, y, g_osdW, g_osdH, SWP_NOACTIVATE | SWP_SHOWWINDOW);

        HRGN rgn = CreateRoundRectRgn(0, 0, g_osdW + 1, g_osdH + 1, g_osdRadius, g_osdRadius);
        if (rgn && !SetWindowRgn(hwnd, rgn, FALSE))
            DeleteObject(rgn);               // on success the system owns the region

        InvalidateRect(hwnd, nullptr, TRUE);
        UpdateWindow(hwnd);

        SetTimer(hwnd, OSD_TIMER_ID, g_cfg.osdTimeoutMs, nullptr);   // (re)start auto-hide
        return 0;
    }

    case WM_TIMER:
        if (wParam == OSD_TIMER_ID) {
            KillTimer(hwnd, OSD_TIMER_ID);
            ShowWindow(hwnd, SW_HIDE);
        }
        return 0;

    case WM_ERASEBKGND:   return 1;
    case WM_NCHITTEST:    return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        FillRect(hdc, &rc, g_bgBrush);

        HGDIOBJ oldPen   = SelectObject(hdc, g_osdShowsOn ? g_penOn : g_penOff);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        RoundRect(hdc, rc.left + 2, rc.top + 2, rc.right - 2, rc.bottom - 2,
                  g_osdRadius, g_osdRadius);
        SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldPen);

        const wchar_t* text;
        if (g_cfg.osdEnglish)
            text = g_osdShowsOn ? L"\u25CF  Symbol Mode: ON"
                                : L"\u25CF  Symbol Mode: OFF";
        else
            text = g_osdShowsOn ? L"\u25CF  Simvol rejimi: A\u00C7IQ"
                                : L"\u25CF  Simvol rejimi: BA\u011ELI";

        HGDIOBJ oldFont = SelectObject(hdc, g_font);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, oldFont);

        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool CreateOsd()
{
    UpdateOsdMetrics(GetMonitorDpi(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY)));

    g_bgBrush = CreateSolidBrush(RGB(24, 24, 28));
    g_penOn   = CreatePen(PS_SOLID, 3, RGB(48, 209, 88));
    g_penOff  = CreatePen(PS_SOLID, 3, RGB(255, 69, 58));
    if (!g_font || !g_bgBrush || !g_penOn || !g_penOff) return false;

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc   = OsdWndProc;
    wc.hInstance     = g_hInst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOsdClassName;
    g_classAtom = RegisterClassExW(&wc);
    if (!g_classAtom) return false;

    g_osd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        kOsdClassName, L"AZ Keyboard Helper OSD", WS_POPUP,
        0, 0, g_osdW, g_osdH, nullptr, nullptr, g_hInst, nullptr);
    if (!g_osd) return false;

    SetLayeredWindowAttributes(g_osd, 0, 235, LWA_ALPHA);
    return true;
}

// ============================================================================
//  Low-level keyboard hook
// ============================================================================

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode != HC_ACTION)
        return CallNextHookEx(g_hook, nCode, wParam, lParam);

    const KBDLLHOOKSTRUCT* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);

    const bool down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool up   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);
    if (!down && !up)
        return CallNextHookEx(g_hook, nCode, wParam, lParam);

    const DWORD vk = kb->vkCode;

    // CapsLock state is tracked from the events themselves. Auto-repeat does not toggle.
    if (vk == VK_CAPITAL) {
        if (down) { if (!g_capsIsDown) { g_capsOn = !g_capsOn; g_capsIsDown = true; } }
        else      { g_capsIsDown = false; }
    }

    // Never react to synthetic input (ours or anyone else's).
    if (g_injecting || (kb->flags & LLKHF_INJECTED) || kb->dwExtraInfo == kInjectTag)
        return CallNextHookEx(g_hook, nCode, wParam, lParam);

    const DWORD idx = KeyIndex(kb);
    if (g_cfg.logKeys && down)
        Wh_Log(L"vk=0x%02X scan=0x%02X flags=0x%02X", vk, kb->scanCode, kb->flags);

    // ---- Modifier state (left/right handled separately) ----
    const bool lctrl  = Held(VK_LCONTROL, vk, down);
    const bool rctrl  = Held(VK_RCONTROL, vk, down);
    const bool lshift = Held(VK_LSHIFT,   vk, down);
    const bool rshift = Held(VK_RSHIFT,   vk, down);
    const bool altL   = Held(VK_LMENU,    vk, down);
    const bool altR   = Held(VK_RMENU,    vk, down);       // AltGr on layouts that have it
    const bool ctrl   = lctrl || rctrl;
    const bool shift  = lshift || rshift;
    const bool alt    = altL || altR;
    const bool win    = Held(VK_LWIN, vk, down) || Held(VK_RWIN, vk, down);

    // ---- Swallow key-ups belonging to key-downs we swallowed ----
    if (up && g_swallow[idx].swallowed) {
        g_swallow[idx].swallowed = false;
        if (idx == kScanW) g_wIsDown = false;
        return 1;
    }

    // ------------------------------------------------------------------
    //  Modifier keys: Ctrl+Shift+Alt "clean chord" detection (never blocked)
    // ------------------------------------------------------------------
    if (IsCtrlVk(vk) || IsShiftVk(vk) || IsAltVk(vk)) {
        const bool anyMod = ctrl || shift || alt;
        const bool allMod = ctrl && shift && altL && !altR && !win;

        if (g_cfg.hotkeyMode == 0) {
            if (down) {
                if (allMod && !g_chordDirty && !g_hotkeyHeld) {
                    g_hotkeyHeld = true;                 // chord started
                    g_chordStart = kb->time;
                } else if (g_hotkeyHeld && !allMod) {    // e.g. AltGr/Win added -> not our chord
                    g_hotkeyHeld = false;
                    g_chordDirty = true;
                }
            } else if (g_hotkeyHeld) {
                // First release of a clean chord = toggle.
                g_hotkeyHeld = false;
                g_chordDirty = true;
                if (kb->time - g_chordStart <= kChordMaxMs)
                    ToggleSymbolMode(true);
            }
        }
        if (!anyMod) { g_hotkeyHeld = false; g_chordDirty = false; }

        // Shift alone must not reset the double-tap timer; Ctrl/Alt do.
        if (down && !IsShiftVk(vk)) g_wValid = false;
        return CallNextHookEx(g_hook, nCode, wParam, lParam);
    }

    // ------------------------------------------------------------------
    //  Key-ups of non-modifier keys: bookkeeping only
    // ------------------------------------------------------------------
    if (up) {
        if (idx == kScanW) g_wIsDown = false;
        return CallNextHookEx(g_hook, nCode, wParam, lParam);
    }

    // ==================================================================
    //  From here on: key-DOWN of a non-modifier key
    // ==================================================================

    // Any normal key used together with a modifier makes the chord "dirty".
    if (ctrl || shift || alt || win) {
        g_chordDirty = true;
        g_hotkeyHeld = false;
    }

    // ------------------------------------------------------------------
    //  Alternative toggle keys (Pause / Scroll Lock)
    // ------------------------------------------------------------------
    if (g_cfg.hotkeyMode != 0) {
        const DWORD hk = (g_cfg.hotkeyMode == 1) ? VK_PAUSE : VK_SCROLL;
        if (vk == hk && !ctrl && !alt) {
            if (!IsRepeatOfSwallowed(idx, kb->time)) {   // ignore auto-repeat
                ToggleSymbolMode(false);
                MarkSwallowed(idx, kb->time);
            }
            return 1;
        }
    }

    // ------------------------------------------------------------------
    //  Feature 1: double-tap physical W (Ü) -> W   (AZ layout only)
    // ------------------------------------------------------------------
    if (idx == kScanW) {
        if (IsRepeatOfSwallowed(idx, kb->time))      // auto-repeat of a swallowed W
            return 1;
        if (g_wIsDown && kb->time - g_wDownTime <= kStaleSwallowMs) {   // auto-repeat of a passed W
            g_wDownTime = kb->time;
            return CallNextHookEx(g_hook, nCode, wParam, lParam);
        }
        g_wIsDown   = true;
        g_wDownTime = kb->time;

        if (g_cfg.enableDoubleTapW && !ctrl && !alt && !win && CanActOnTarget(true)) {
            HWND fg = GetForegroundWindow();
            if (g_wValid && fg == g_wHwnd && shift == g_wLastShift &&
                (kb->time - g_wLastTime) <= g_cfg.doubleTapMs) {
                const bool    upper = (shift != g_capsOn);    // Shift XOR CapsLock
                const wchar_t c     = upper ? L'W' : L'w';
                // First conversion replaces the typed ü/Ü; further taps simply add letters.
                const bool ok = g_wChain ? SendUnicodeChar(c) : SendBackspaceThenChar(c);
                if (ok) {
                    g_wChain    = true;
                    g_wLastTime = kb->time;
                    MarkSwallowed(idx, kb->time);
                    return 1;                                  // block the original ü/Ü
                }
                // injection refused: fall through as a normal press
            }
            g_wValid     = true;
            g_wChain     = false;
            g_wLastShift = shift;
            g_wLastTime  = kb->time;
            g_wHwnd      = fg;
        } else {
            g_wValid = false;
        }
        return CallNextHookEx(g_hook, nCode, wParam, lParam);
    }

    // Any other key: resets the double-tap timer, and proves W is no longer auto-repeating.
    g_wValid  = false;
    g_wIsDown = false;

    // ------------------------------------------------------------------
    //  Ctrl+(Shift+)left Alt layer, works with Symbol Mode on or off.
    //  Right Alt is left alone because of AltGr.
    // ------------------------------------------------------------------
    if (g_cfg.ctrlAltSymbols && ctrl && altL && !altR && !win) {
        const wchar_t ch = FindCtrlAltMapping(kb, shift);
        if (ch && CanActOnTarget(g_cfg.requireAz)) {
            WORD mods[5];
            int  count = 0;
            if (lctrl)  mods[count++] = VK_LCONTROL;
            if (rctrl)  mods[count++] = VK_RCONTROL;
            if (lshift) mods[count++] = VK_LSHIFT;
            if (rshift) mods[count++] = VK_RSHIFT;
            mods[count++] = VK_LMENU;

            if (SendCharWithoutModifiers(ch, mods, count)) {
                MarkSwallowed(idx, kb->time);
                return 1;
            }
        }
    }

    // ------------------------------------------------------------------
    //  Feature 2: Symbol Mode remapping (never when Ctrl/Alt/Win are held)
    // ------------------------------------------------------------------
    if (g_symbolMode && !ctrl && !alt && !win) {
        const wchar_t ch = FindMapping(kb, shift);
        if (ch && CanActOnTarget(g_cfg.requireAz)) {
            if (SendUnicodeChar(ch)) {
                MarkSwallowed(idx, kb->time);
                return 1;                            // block the original AZ character
            }
            // injection refused: let the original key through instead of losing input
        }
    }

    return CallNextHookEx(g_hook, nCode, wParam, lParam);
}

// ============================================================================
//  Hook / OSD thread
// ============================================================================

static void CleanupThreadResources()
{
    if (g_hook)      { UnhookWindowsHookEx(g_hook); g_hook = nullptr; }
    if (g_osd)       { KillTimer(g_osd, OSD_TIMER_ID); DestroyWindow(g_osd); g_osd = nullptr; }
    if (g_classAtom) { UnregisterClassW(kOsdClassName, g_hInst); g_classAtom = 0; }
    if (g_font)      { DeleteObject(g_font);    g_font    = nullptr; }
    if (g_bgBrush)   { DeleteObject(g_bgBrush); g_bgBrush = nullptr; }
    if (g_penOn)     { DeleteObject(g_penOn);   g_penOn   = nullptr; }
    if (g_penOff)    { DeleteObject(g_penOff);  g_penOff  = nullptr; }
    g_osdDpi = 0;
}

static void RunHookAndOsd()
{
    if (!CreateOsd()) {
        Wh_Log(L"Failed to create OSD window");
        CleanupThreadResources();
        return;
    }

    InitOwnIntegrity();
    g_capsOn     = (GetKeyState(VK_CAPITAL) & 1) != 0;
    g_capsIsDown = false;
    g_target     = TargetCache();

    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_hInst, 0);
    if (!g_hook) {
        Wh_Log(L"SetWindowsHookEx(WH_KEYBOARD_LL) failed: %lu", GetLastError());
        CleanupThreadResources();
        return;
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CleanupThreadResources();
}

static DWORD WINAPI HookThreadProc(LPVOID)
{
    // Force creation of this thread's message queue, then tell Wh_ModUninit it is
    // safe to PostThreadMessage(WM_QUIT).
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    if (g_readyEvent) SetEvent(g_readyEvent);

    // Only ONE explorer.exe process may own the hook. The others wait here and take
    // over automatically if the owner exits.
    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (!mutex) {
        Wh_Log(L"CreateMutex failed: %lu", GetLastError());
        return 0;
    }

    HANDLE waitFor[2] = { g_stopEvent, mutex };
    DWORD r = WaitForMultipleObjects(2, waitFor, FALSE, INFINITE);
    if (r == WAIT_OBJECT_0 + 1 || r == WAIT_ABANDONED_0 + 1) {
        if (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0)
            RunHookAndOsd();
        ReleaseMutex(mutex);
    }
    CloseHandle(mutex);
    return 0;
}

// ============================================================================
//  Windhawk entry points
// ============================================================================

BOOL Wh_ModInit()
{
    Wh_Log(L"AZ Keyboard Helper: init");
    LoadSettings();

    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&OsdWndProc), &g_hInst);
    if (!g_hInst) g_hInst = GetModuleHandleW(nullptr);

    g_symbolMode = g_cfg.rememberMode && Wh_GetIntValue(L"symbolMode", 0) != 0;
    g_hotkeyHeld = false;
    g_chordDirty = false;
    g_injecting  = false;
    g_wValid     = false;
    g_wChain     = false;
    g_wIsDown    = false;
    for (KeyGuard& k : g_swallow) k = KeyGuard{};

    g_readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_stopEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, HookThreadProc, nullptr, 0, &g_threadId);
    if (!g_thread) {
        Wh_Log(L"CreateThread failed: %lu", GetLastError());
        if (g_readyEvent) { CloseHandle(g_readyEvent); g_readyEvent = nullptr; }
        if (g_stopEvent)  { CloseHandle(g_stopEvent);  g_stopEvent  = nullptr; }
        return FALSE;
    }
    return TRUE;
}

void Wh_ModSettingsChanged()
{
    LoadSettings();
    g_hotkeyHeld = false;
    g_chordDirty = true;   // avoid a spurious toggle while the user is still holding keys
    g_wValid     = false;
    g_wChain     = false;
}

void Wh_ModUninit()
{
    Wh_Log(L"AZ Keyboard Helper: uninit");

    bool joined = true;
    if (g_thread) {
        if (g_stopEvent)  SetEvent(g_stopEvent);
        if (g_readyEvent) WaitForSingleObject(g_readyEvent, 5000);

        // The thread unhooks, destroys the OSD window and deletes all GDI objects
        // after leaving its message loop.
        PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
        joined = (WaitForSingleObject(g_thread, 5000) == WAIT_OBJECT_0);

        CloseHandle(g_thread);
        g_thread   = nullptr;
        g_threadId = 0;
    }

    // If the thread did not finish in time it may still use the events: leak them
    // rather than risk a crash.
    if (joined) {
        if (g_readyEvent) { CloseHandle(g_readyEvent); g_readyEvent = nullptr; }
        if (g_stopEvent)  { CloseHandle(g_stopEvent);  g_stopEvent  = nullptr; }
    }
}
