#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <wtsapi32.h>
#include <wrl.h>
#include <WebView2.h>
#include <string>
#include <vector>

#include "resource.h"
#include "TrayPopupMenu.h"
#include "../backend/alienfx-gui.h"
#include "../backend/FXHelper.h"
#include "../backend/EventHandler.h"
#include "../backend/CockpitBridge.h"
#include "../backend/AppUpdater.h"
#include "../backend/BatteryMonitor.h"
#include "../backend/PerformanceMonitor.h"
#include "../backend/StartupManager.h"
#include "MonHelper.h"
#include "ConfigFan.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "wtsapi32.lib")

using namespace Microsoft::WRL;

// Global backend instances expected by extracted engine
HINSTANCE hInst = nullptr;
HWND mDlg = nullptr;
ConfigHandler* conf = nullptr;
FXHelper* fxhl = nullptr;
EventHandler* eve = nullptr;
MonHelper* mon = nullptr;
ConfigFan* fan_conf = nullptr;
HANDLE haveLightFX = nullptr;
groupset* activeMapping = nullptr;
int idc_version = 0;
int idc_homepage = 0;
bool isNewVersion = false;
bool needUpdateFeedback = false;

void Code2Act(AlienFX_SDK::Afx_colorcode c, AlienFX_SDK::Afx_action* fill) {
    if (fill) {
        fill->r = c.r;
        fill->g = c.g;
        fill->b = c.b;
    }
}

static ComPtr<ICoreWebView2Controller> g_webviewController;
static ComPtr<ICoreWebView2> g_webview;
static NOTIFYICONDATAW g_nid{};
static bool g_trayAdded = false;
static HANDLE g_hMutex = nullptr;
static const UINT_PTR TIMER_TELEMETRY = 1;
static const UINT_PTR TIMER_EFFECTS = 2;
static const UINT_PTR TIMER_TRAY_RETRY = 3;
static const UINT_PTR TIMER_DEVCHANGE_RESCAN = 4;
static const UINT_PTR TIMER_IDLE_CHECK = 5;
static bool g_inPowerTransition = false;
static const UINT WM_APP_WINDOW_DRAG = WM_APP + 10;
static const UINT WM_APP_SYNC_TRAY = WM_APP + 11;
static const UINT WM_APP_POST_UI_JSON = WM_APP + 12;
static const UINT WM_APP_EXIT_FOR_UPDATE = WM_APP + 13;
static const UINT WM_APP_LAUNCH_COPILOT_APP = WM_APP + 14;
static const UINT WM_APP_BROWSE_COPILOT_EXE = WM_APP + 15;
static const UINT WM_APP_IDLE_WAKE = WM_APP + 16;
static const UINT WM_APP_TURN_SCREEN_OFF = WM_APP + 17;
static const ULONG_PTR kCopilotMaskTag = 0x43504D4B;
static const ULONG_PTR kCockpitWakeTag = 0x434B574B;
static const GUID kGuidSessionDisplayStatus = { 0x2b84c20e, 0xad23, 0x4ddf, { 0x93, 0xdb, 0x05, 0xff, 0xbd, 0x7e, 0xfc, 0xa5 } };
static UINT g_wmTaskbarCreated = 0;
static UINT g_wmShowMainWindow = 0;
static std::atomic<bool> g_exiting{ false };
static bool g_webviewInitializing = false;
static bool g_isMovingOrSizing = false;
static HANDLE g_telemetryStopEvent = nullptr;
static HANDLE g_telemetryWakeEvent = nullptr;
static HANDLE g_telemetryBatteryWakeEvent = nullptr;
static HANDLE g_telemetryThread = nullptr;
static HHOOK g_kbdHook = nullptr;
static std::string g_pendingNavigateTab;
static bool g_pendingUpdateCheck = false;

static HANDLE g_powerReqHandle = nullptr;
static bool g_powerReqSystemHeld = false;
static bool g_powerReqExecHeld = false;
static bool g_powerReqDisplayHeld = false;
static HPOWERNOTIFY g_displayPowerNotify = nullptr;
static bool g_wtsRegistered = false;
static bool g_sessionLocked = false;
static DWORD g_osDisplayState = 1;
static std::atomic<bool> g_screenAutoOffActive{ false };
static std::atomic<bool> g_kbdAutoOffActive{ false };
static std::atomic<bool> g_idleWakePosted{ false };
static ULONGLONG g_screenIdleArmMs = 0;
static ULONGLONG g_kbdIdleArmMs = 0;
static ULONGLONG g_screenOffTriggeredMs = 0;
static DWORD g_lastInputTickAtSleep = 0;
static POINT g_cursorAtSleep{};
static bool g_hasCursorAtSleep = false;
static UINT g_idleTimerPeriodMs = 0;

static std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    PathRemoveFileSpecW(path);
    return std::wstring(path);
}

static std::wstring ToLowerAsciiW(std::wstring s) {
    for (wchar_t& ch : s) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return s;
}

static bool LoadEmbeddedResource(UINT resId, const BYTE*& outData, DWORD& outSize) {
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!hRes) return false;
    DWORD sz = SizeofResource(hInst, hRes);
    if (sz == 0) return false;
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem) return false;
    const void* ptr = LockResource(hMem);
    if (!ptr) return false;
    outData = static_cast<const BYTE*>(ptr);
    outSize = sz;
    return true;
}

static bool ResolveEmbeddedUiResource(const std::wstring& rawPath, UINT& outResId, const wchar_t*& outMime) {
    std::wstring p = ToLowerAsciiW(rawPath);
    if (p.empty() || p == L"/" || p == L"/index.html") {
        outResId = IDR_UI_INDEX_HTML;
        outMime = L"text/html; charset=utf-8";
        return true;
    }
    if (p == L"/styles.css") {
        outResId = IDR_UI_STYLES_CSS;
        outMime = L"text/css; charset=utf-8";
        return true;
    }
    if (p == L"/app.js") {
        outResId = IDR_UI_APP_JS;
        outMime = L"application/javascript; charset=utf-8";
        return true;
    }
    if (p == L"/assets/cockpit.png" || p == L"/favicon.ico") {
        outResId = IDR_UI_ASSET_COCKPIT;
        outMime = L"image/png";
        return true;
    }
    if (p == L"/assets/alien-w.png") {
        outResId = IDR_UI_ASSET_ALIEN_W;
        outMime = L"image/png";
        return true;
    }
    if (p == L"/assets/alien-b.png") {
        outResId = IDR_UI_ASSET_ALIEN_B;
        outMime = L"image/png";
        return true;
    }
    if (p == L"/assets/fan-w.png") {
        outResId = IDR_UI_ASSET_FAN_W;
        outMime = L"image/png";
        return true;
    }
    if (p == L"/assets/fan-b.png") {
        outResId = IDR_UI_ASSET_FAN_B;
        outMime = L"image/png";
        return true;
    }
    if (p == L"/assets/aw18-10.png") {
        outResId = IDR_UI_ASSET_AW18;
        outMime = L"image/png";
        return true;
    }
    return false;
}

static DWORD WINAPI TelemetryWorkerProc(LPVOID) {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CockpitBridge::RefreshTelemetryCache(false);
    CockpitBridge::RefreshTelemetryCache(true);
    ULONGLONG lastBattScan = GetTickCount64();
    HANDLE waits[3] = { g_telemetryStopEvent, g_telemetryBatteryWakeEvent, g_telemetryWakeEvent };
    while (!g_exiting.load(std::memory_order_acquire)) {
        DWORD waitRes = WaitForMultipleObjects(3, waits, FALSE, 1500);
        if (waitRes == WAIT_OBJECT_0 || g_exiting.load(std::memory_order_acquire)) {
            break;
        }
        bool scanBatt = (waitRes == WAIT_OBJECT_0 + 1) || ((GetTickCount64() - lastBattScan) >= 4500);
        CockpitBridge::RefreshTelemetryCache(scanBatt);
        if (scanBatt) {
            lastBattScan = GetTickCount64();
        }
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
    return 0;
}

static bool EnsurePowerRequestHandle() {
    if (g_powerReqHandle && g_powerReqHandle != INVALID_HANDLE_VALUE) {
        return true;
    }
    static wchar_t s_reason[] = L"AlienCockpit auto display off without lock";
    REASON_CONTEXT rc{};
    rc.Version = POWER_REQUEST_CONTEXT_VERSION;
    rc.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    rc.Reason.SimpleReasonString = s_reason;
    HANDLE h = PowerCreateRequest(&rc);
    if (h == INVALID_HANDLE_VALUE || h == nullptr) {
        g_powerReqHandle = nullptr;
        return false;
    }
    g_powerReqHandle = h;
    return true;
}

static void SetPowerRequestFlag(POWER_REQUEST_TYPE type, bool& held, bool want) {
    if (!g_powerReqHandle || held == want) return;
    if (want) {
        if (PowerSetRequest(g_powerReqHandle, type)) {
            held = true;
        }
    } else {
        if (PowerClearRequest(g_powerReqHandle, type)) {
            held = false;
        }
    }
}

static void SyncScreenPowerRequests() {
    bool enabled = (conf && conf->autoScreenOff != 0);
    bool wantSystem = enabled;
    bool wantDisplay = enabled && !g_screenAutoOffActive.load(std::memory_order_acquire) && !g_sessionLocked;

    if (wantSystem || wantDisplay) {
        EnsurePowerRequestHandle();
    }
    SetPowerRequestFlag(PowerRequestSystemRequired, g_powerReqSystemHeld, wantSystem);
    SetPowerRequestFlag(PowerRequestExecutionRequired, g_powerReqExecHeld, wantSystem);
    SetPowerRequestFlag(PowerRequestDisplayRequired, g_powerReqDisplayHeld, wantDisplay);

    EXECUTION_STATE es = ES_CONTINUOUS;
    if (wantSystem) es |= ES_SYSTEM_REQUIRED;
    if (wantDisplay) es |= ES_DISPLAY_REQUIRED;
    SetThreadExecutionState(es);
}

static void ReleaseAllPowerRequests() {
    SetPowerRequestFlag(PowerRequestDisplayRequired, g_powerReqDisplayHeld, false);
    SetPowerRequestFlag(PowerRequestExecutionRequired, g_powerReqExecHeld, false);
    SetPowerRequestFlag(PowerRequestSystemRequired, g_powerReqSystemHeld, false);
    SetThreadExecutionState(ES_CONTINUOUS);
    if (g_powerReqHandle && g_powerReqHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_powerReqHandle);
    }
    g_powerReqHandle = nullptr;
}

static void SyncIdleTimer(HWND hwnd) {
    if (!hwnd || g_exiting.load(std::memory_order_acquire)) return;
    bool screenEnabled = (conf && conf->autoScreenOff != 0);
    bool kbdEnabled = (conf && conf->autoKbdOff != 0);
    bool anyActiveOff = g_screenAutoOffActive.load(std::memory_order_acquire) ||
                        g_kbdAutoOffActive.load(std::memory_order_acquire) ||
                        (fxhl && fxhl->IsKeyboardIdleOff());
    UINT desiredMs = anyActiveOff ? 80 : ((screenEnabled || kbdEnabled) ? 250 : 0);
    if (desiredMs == g_idleTimerPeriodMs) return;
    if (desiredMs == 0) {
        KillTimer(hwnd, TIMER_IDLE_CHECK);
    } else {
        SetTimer(hwnd, TIMER_IDLE_CHECK, desiredMs, nullptr);
    }
    g_idleTimerPeriodMs = desiredMs;
}

static void WakeKeyboardFromIdle() {
    g_kbdAutoOffActive.store(false, std::memory_order_release);
    g_kbdIdleArmMs = GetTickCount64();
    if (fxhl && fxhl->IsKeyboardIdleOff()) {
        fxhl->SetKeyboardIdleOff(false);
        CockpitBridge::NotifyKeyboardWake();
    }
}

static void WakeScreenFromIdle(HWND hwnd, bool fromKeyboard) {
    g_screenAutoOffActive.store(false, std::memory_order_release);
    g_screenIdleArmMs = GetTickCount64();
    SyncScreenPowerRequests();
    if (hwnd) {
        DefWindowProcW(hwnd, WM_SYSCOMMAND, SC_MONITORPOWER, -1);
    }
    if (fromKeyboard || g_osDisplayState == 0) {
        INPUT inp{};
        inp.type = INPUT_MOUSE;
        inp.mi.dwFlags = MOUSEEVENTF_MOVE;
        inp.mi.dwExtraInfo = kCockpitWakeTag;
        SendInput(1, &inp, sizeof(INPUT));
    }
}

static void HandleIdleWake(HWND hwnd, bool fromKeyboard) {
    bool wasScreenOff = g_screenAutoOffActive.load(std::memory_order_acquire);
    bool wasKbdOff = g_kbdAutoOffActive.load(std::memory_order_acquire) ||
                     (fxhl && fxhl->IsKeyboardIdleOff());
    if (wasScreenOff) {
        WakeScreenFromIdle(hwnd, fromKeyboard);
    }
    if (wasKbdOff) {
        WakeKeyboardFromIdle();
    }
    SyncIdleTimer(hwnd);
}

static void OnIdleSettingsChanged(HWND hwnd, bool rearmScreen, bool rearmKbd) {
    ULONGLONG now = GetTickCount64();
    if (rearmScreen || !(conf && conf->autoScreenOff)) {
        g_screenIdleArmMs = now;
        if (!(conf && conf->autoScreenOff) && g_screenAutoOffActive.load(std::memory_order_acquire)) {
            WakeScreenFromIdle(hwnd, false);
        }
    }
    if (rearmKbd || !(conf && conf->autoKbdOff)) {
        g_kbdIdleArmMs = now;
        if (!(conf && conf->autoKbdOff) &&
            (g_kbdAutoOffActive.load(std::memory_order_acquire) || (fxhl && fxhl->IsKeyboardIdleOff()))) {
            WakeKeyboardFromIdle();
        }
    }
    SyncScreenPowerRequests();
    SyncIdleTimer(hwnd);
}

static void CheckIdleAutoOff(HWND hwnd) {
    if (!conf || g_exiting.load(std::memory_order_acquire)) return;

    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return;

    DWORD nowTick32 = GetTickCount();
    DWORD osIdleMs = nowTick32 - lii.dwTime;
    ULONGLONG nowMs = GetTickCount64();
    POINT curPt{};
    bool hasPt = (GetCursorPos(&curPt) != FALSE);

    bool screenOff = g_screenAutoOffActive.load(std::memory_order_acquire);
    bool kbdOff = g_kbdAutoOffActive.load(std::memory_order_acquire) ||
                  (fxhl && fxhl->IsKeyboardIdleOff());
    if (screenOff || kbdOff) {
        bool inputChanged = (lii.dwTime != g_lastInputTickAtSleep);
        bool cursorMoved = (hasPt && g_hasCursorAtSleep &&
            (std::abs(curPt.x - g_cursorAtSleep.x) >= 2 || std::abs(curPt.y - g_cursorAtSleep.y) >= 2));
        if (inputChanged || cursorMoved) {
            HandleIdleWake(hwnd, false);
            return;
        }
    }

    if (conf->autoKbdOff && !g_kbdAutoOffActive.load(std::memory_order_acquire) &&
        conf->lightsOn && conf->stateOn && fxhl) {
        ULONGLONG armElapsed = (nowMs >= g_kbdIdleArmMs) ? (nowMs - g_kbdIdleArmMs) : 0;
        ULONGLONG effIdleMs = (std::min)(static_cast<ULONGLONG>(osIdleMs), armElapsed);
        ULONGLONG threshMs = static_cast<ULONGLONG>(conf->autoKbdOffSec) * 1000ULL;
        if (effIdleMs >= threshMs) {
            g_kbdAutoOffActive.store(true, std::memory_order_release);
            g_lastInputTickAtSleep = lii.dwTime;
            if (hasPt) {
                g_cursorAtSleep = curPt;
                g_hasCursorAtSleep = true;
            }
            fxhl->SetKeyboardIdleOff(true);
            SyncIdleTimer(hwnd);
        }
    }

    if (conf->autoScreenOff && !g_screenAutoOffActive.load(std::memory_order_acquire) && !g_sessionLocked) {
        ULONGLONG armElapsed = (nowMs >= g_screenIdleArmMs) ? (nowMs - g_screenIdleArmMs) : 0;
        ULONGLONG effIdleMs = (std::min)(static_cast<ULONGLONG>(osIdleMs), armElapsed);
        ULONGLONG threshMs = static_cast<ULONGLONG>(conf->autoScreenOffSec) * 1000ULL;
        if (effIdleMs >= threshMs) {
            g_screenAutoOffActive.store(true, std::memory_order_release);
            g_screenOffTriggeredMs = nowMs;
            g_lastInputTickAtSleep = lii.dwTime;
            if (hasPt) {
                g_cursorAtSleep = curPt;
                g_hasCursorAtSleep = true;
            }
            SyncScreenPowerRequests();
            PostMessageW(hwnd, WM_APP_TURN_SCREEN_OFF, 0, 0);
            SyncIdleTimer(hwnd);
        }
    }
}

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        const KBDLLHOOKSTRUCT* kbd = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (kbd && kbd->dwExtraInfo != kCopilotMaskTag && kbd->dwExtraInfo != kCockpitWakeTag) {
            const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

            if ((isKeyDown || isKeyUp) &&
                (g_screenAutoOffActive.load(std::memory_order_acquire) ||
                 g_kbdAutoOffActive.load(std::memory_order_acquire) ||
                 (fxhl && fxhl->IsKeyboardIdleOff()))) {
                if (mDlg && !g_exiting.load(std::memory_order_acquire) &&
                    !g_idleWakePosted.exchange(true, std::memory_order_acq_rel)) {
                    if (!PostMessageW(mDlg, WM_APP_IDLE_WAKE, 1, 0)) {
                        g_idleWakePosted.store(false, std::memory_order_release);
                    }
                }
            }

            if (isKeyDown && CockpitBridge::IsWavesModeActive()) {
                CockpitBridge::NotifyKeyPress(kbd->vkCode);
            }

            if (conf && conf->copilotRemap && !conf->copilotAppPath.empty()) {
                static bool s_copilotConsumed = false;
                static ULONGLONG s_lastCopilotLaunch = 0;

                const bool isCopilotVk = (kbd->vkCode == VK_F23 || kbd->vkCode == 0xC7);
                if (isCopilotVk) {
                    const bool winDown = ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                                         ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
                    const bool shiftDown = ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) ||
                                           ((GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
                    const bool matchesChord = (kbd->vkCode == 0xC7) || (winDown && shiftDown) || (kbd->scanCode == 0x6E && (winDown || shiftDown));

                    if (isKeyDown && matchesChord) {
                        s_copilotConsumed = true;
                        // Mask LWin release so Windows never flashes the Start Menu
                        if (winDown) {
                            INPUT mask[2]{};
                            mask[0].type = INPUT_KEYBOARD;
                            mask[0].ki.wVk = 0xE8;
                            mask[0].ki.dwExtraInfo = kCopilotMaskTag;
                            mask[1].type = INPUT_KEYBOARD;
                            mask[1].ki.wVk = 0xE8;
                            mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
                            mask[1].ki.dwExtraInfo = kCopilotMaskTag;
                            SendInput(2, mask, sizeof(INPUT));
                        }
                        ULONGLONG now = GetTickCount64();
                        if (now - s_lastCopilotLaunch >= 400) {
                            s_lastCopilotLaunch = now;
                            if (mDlg && !g_exiting.load(std::memory_order_acquire)) {
                                PostMessageW(mDlg, WM_APP_LAUNCH_COPILOT_APP, 0, 0);
                            }
                        }
                        return 1;
                    }
                    if (isKeyUp && s_copilotConsumed) {
                        s_copilotConsumed = false;
                        return 1;
                    }
                }
            }
        }
    }
    return CallNextHookEx(g_kbdHook, nCode, wParam, lParam);
}

static bool RelaunchAsAdmin(HWND hwnd, bool minimized) {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring exeDir = GetExeDirectory();
    std::wstring params = L"--relaunch";
    if (minimized) params += L" --minimized";

    if (g_hMutex) {
        CloseHandle(g_hMutex);
        g_hMutex = nullptr;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exePath;
    sei.lpParameters = params.c_str();
    sei.lpDirectory = exeDir.empty() ? nullptr : exeDir.c_str();
    sei.nShow = minimized ? SW_SHOWMINNOACTIVE : SW_SHOWNORMAL;

    if (ShellExecuteExW(&sei)) {
        if (hwnd) DestroyWindow(hwnd);
        return true;
    }

    // UAC canceled or failed; re-acquire single-instance mutex
    g_hMutex = CreateMutexW(nullptr, TRUE, L"Local\\AlienCockpitSingleInstance");
    return false;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

static std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), len, nullptr, nullptr);
    return out;
}

static std::wstring GetWebViewUserDataFolder() {
    wchar_t appData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData)) && appData[0] != L'\0') {
        std::wstring folder = std::wstring(appData) + L"\\AlienCockpit\\WebView2Data";
        SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
        return folder;
    }
    return GetExeDirectory() + L"\\WebView2Data";
}

static void PopulateTrayNotifyData(HWND hwnd) {
    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    bool lightsEffectivelyOn = (conf && conf->lightsOn && conf->stateOn);
    UINT iconRes = !lightsEffectivelyOn ? IDI_ALIENFX_OFF : ((conf && conf->stateDimmed) ? IDI_ALIENFX_DIM : IDI_ALIENFX_ON);
    g_nid.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(iconRes));
}

static bool EnsureTrayIconAdded(HWND hwnd) {
    if (!hwnd || g_exiting.load(std::memory_order_acquire)) return false;
    PopulateTrayNotifyData(hwnd);
    g_nid.szTip[0] = L'\0';
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_trayAdded = true;
        KillTimer(hwnd, TIMER_TRAY_RETRY);
        return true;
    }
    g_trayAdded = false;
    return false;
}

static std::vector<BatteryDeviceInfo> GetBatteriesForTray() {
    auto batts = CockpitBridge::GetCachedBatteries();
    if (batts.empty()) {
        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps) && sps.BatteryFlag != 128 && sps.BatteryLifePercent <= 100) {
            BatteryDeviceInfo sys;
            sys.id = "system-battery";
            sys.name = "System Battery";
            sys.type = "system";
            sys.percentage = static_cast<int>(sps.BatteryLifePercent);
            sys.charging = (sps.BatteryFlag & 8) != 0;
            sys.acOnline = (sps.ACLineStatus == 1);
            batts.push_back(sys);
        }
    }
    return batts;
}

static void UpdateTrayIconAndTooltip(bool forceScan = false) {
    if (!conf || g_exiting.load(std::memory_order_acquire) || !mDlg) return;
    if (!g_trayAdded) {
        if (!EnsureTrayIconAdded(mDlg)) {
            return;
        }
    }
    PopulateTrayNotifyData(mDlg);

    if (forceScan && g_telemetryBatteryWakeEvent) {
        SetEvent(g_telemetryBatteryWakeEvent);
    }

    // Leave native Win32 szTip empty so our custom dark glass Hover HUD Card renders cleanly without OS tooltip overlap.
    g_nid.szTip[0] = L'\0';
    if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid)) {
        g_trayAdded = false;
        if (!EnsureTrayIconAdded(mDlg)) {
            SetTimer(mDlg, TIMER_TRAY_RETRY, 500, nullptr);
        }
    }
}

static std::vector<std::string> ParseCsvLine(const std::string& rawLine) {
    std::vector<std::string> cols;
    std::string line = rawLine;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    size_t i = 0, n = line.size();
    while (i <= n) {
        if (i == n) {
            cols.push_back("");
            break;
        }
        if (line[i] == '\'') {
            size_t start = i + 1;
            size_t close = std::string::npos;
            for (size_t j = start; j < n; ++j) {
                if (line[j] == '\'' && (j + 1 == n || line[j + 1] == ',')) {
                    close = j;
                    break;
                }
            }
            if (close != std::string::npos) {
                cols.push_back(line.substr(start, close - start));
                i = close + 1;
                if (i < n && line[i] == ',') ++i;
                else break;
            } else {
                cols.push_back(line.substr(start));
                break;
            }
        } else {
            size_t comma = line.find(',', i);
            if (comma == std::string::npos) {
                cols.push_back(line.substr(i));
                break;
            } else {
                cols.push_back(line.substr(i, comma - i));
                i = comma + 1;
            }
        }
    }
    return cols;
}

static std::vector<AlienFX_SDK::Afx_light> BuildDarfonPerKeyTemplate() {
    struct DarfonKeyDef { byte id; WORD flags; WORD scancode; const char* name; };
    static const DarfonKeyDef kKeys[] = {
        { 0,   0, 27,  "Esc" },
        { 1,   0, 112, "F1" }, { 2,  0, 113, "F2" }, { 3,  0, 114, "F3" }, { 4,  0, 115, "F4" },
        { 5,   0, 116, "F5" }, { 6,  0, 117, "F6" }, { 7,  0, 118, "F7" }, { 8,  0, 119, "F8" },
        { 9,   0, 120, "F9" }, { 10, 0, 121, "F10" }, { 11, 0, 122, "F11" }, { 12, 0, 123, "F12" },
        { 13,  0, 292, "Home" }, { 14, 0, 291, "End" }, { 15, 0, 302, "Delete" },
        { 16,  0, 173, "Mute" }, { 17, 0, 430, "VolumeDn" }, { 18, 0, 431, "VolumeUp" }, { 19, 0, 0, "Microphone" },
        { 20,  0, 192, "`" },
        { 21,  0, 49, "1" }, { 22, 0, 50, "2" }, { 23, 0, 51, "3" }, { 24, 0, 52, "4" }, { 25, 0, 53, "5" },
        { 26,  0, 54, "6" }, { 27, 0, 55, "7" }, { 28, 0, 56, "8" }, { 29, 0, 57, "9" }, { 30, 0, 48, "0" },
        { 31,  0, 189, "-" }, { 32, 0, 187, "=" },
        { 34,  0, 8, "Backspace" }, { 35, 0, 8, "Backspace 2" },
        { 36,  0, 400, "Num Lock" }, { 37, 0, 367, "Num /" }, { 38, 0, 106, "Num *" }, { 39, 0, 109, "Num -" },
        { 40,  0, 9, "Tab" }, { 41, 0, 9, "Tab 2" },
        { 42,  0, 81, "Q" }, { 43, 0, 87, "W" }, { 44, 0, 69, "E" }, { 45, 0, 82, "R" }, { 46, 0, 84, "T" },
        { 47,  0, 89, "Y" }, { 48, 0, 85, "U" }, { 49, 0, 73, "I" }, { 50, 0, 79, "O" }, { 51, 0, 80, "P" },
        { 52,  0, 219, "[" }, { 53, 0, 221, "]" }, { 54, 0, 220, "\\ 2" }, { 55, 0, 220, "\\" },
        { 56,  0, 103, "Num 7" }, { 57, 0, 104, "Num 8" }, { 58, 0, 105, "Num 9" }, { 59, 0, 107, "Num + 2" },
        { 60,  0, 20, "Caps Lock" }, { 61, 0, 20, "Caps Lock 2" },
        { 62,  0, 65, "A" }, { 63, 0, 83, "S" }, { 64, 0, 68, "D" }, { 65, 0, 70, "F" }, { 66, 0, 71, "G" },
        { 67,  0, 72, "H" }, { 68, 0, 74, "J" }, { 69, 0, 75, "K" }, { 70, 0, 76, "L" },
        { 71,  0, 186, ";" }, { 72, 0, 222, "'" }, { 74, 0, 13, "Enter" },
        { 76,  0, 100, "Num 4" }, { 77, 0, 101, "Num 5" }, { 78, 0, 102, "Num 6" }, { 79, 0, 107, "Num +" },
        { 80,  0, 160, "Shift" }, { 81, 0, 160, "Shift 2" },
        { 83,  0, 90, "Z" }, { 84, 0, 88, "X" }, { 85, 0, 67, "C" }, { 86, 0, 86, "V" },
        { 87,  0, 66, "B" }, { 88, 0, 78, "N" }, { 89, 0, 77, "M" },
        { 90,  0, 188, "," }, { 91, 0, 190, "." }, { 92, 0, 191, "/" },
        { 93,  0, 417, "Right Shift 2" }, { 94, 0, 417, "Right Shift" },
        { 96,  0, 97, "Num 1" }, { 97, 0, 98, "Num 2" }, { 98, 0, 99, "Num 3" }, { 99, 0, 269, "Num Enter" },
        { 100, 0, 162, "Ctrl" }, { 101, 0, 255, "FN" },
        { 102, 0, 347, "Left Windows" }, { 103, 0, 347, "Left Windows 2" },
        { 104, 0, 164, "Alt" },
        { 105, 0, 32, "Space 3" }, { 106, 0, 32, "Space" }, { 107, 0, 32, "Space 2" }, { 108, 0, 32, "Space 4" },
        { 109, 0, 348, "Right Windows" }, { 111, 0, 421, "Right Alt" }, { 112, 0, 419, "Right Ctrl" },
        { 114, 0, 294, "Up" },
        { 116, 0, 96, "Num 0" }, { 117, 0, 96, "Num 0 2" }, { 118, 0, 110, "Num Del ." }, { 119, 0, 269, "Num Enter 2" },
        { 133, 0, 293, "Left" }, { 134, 0, 296, "Down" }, { 135, 0, 295, "Right" }
    };
    std::vector<AlienFX_SDK::Afx_light> out;
    out.reserve(sizeof(kKeys) / sizeof(kKeys[0]));
    for (const auto& k : kKeys) {
        AlienFX_SDK::Afx_light l{};
        l.lightid = k.id;
        l.flags = k.flags;
        l.scancode = k.scancode;
        l.name = k.name;
        out.push_back(l);
    }
    return out;
}

static void EnsureDefaultDeviceMappings() {
    if (!conf) return;
    std::wstring csvPath = GetExeDirectory() + L"\\Mappings\\devices.csv";
    std::string csvPathUtf8 = WideToUtf8(csvPath);
    std::string csvContent;
    {
        std::ifstream diskFile(csvPathUtf8, std::ios::binary);
        if (diskFile.is_open()) {
            std::ostringstream ss;
            ss << diskFile.rdbuf();
            csvContent = ss.str();
        } else {
            const BYTE* resData = nullptr;
            DWORD resSize = 0;
            if (LoadEmbeddedResource(IDR_DEVICES_CSV, resData, resSize) && resData && resSize > 0) {
                csvContent.assign(reinterpret_cast<const char*>(resData), resSize);
            }
        }
    }
    std::vector<AlienFX_SDK::Afx_light> darfonTemplate = BuildDarfonPerKeyTemplate();

    bool anyAdded = false;
    for (auto& dev : conf->afx_dev.fxdevs) {
        if (!dev.present) continue;

        bool isDarfonKeyboard = (dev.vid == 0x0D62) || (dev.dev && dev.dev->version == AlienFX_SDK::API_V5);
        bool isMouseDevice = (dev.vid == 0x0461) ||
            (dev.dev && dev.dev->version == AlienFX_SDK::API_V7) ||
            (dev.name.find("610M") != std::string::npos) ||
            (dev.name.find("Mouse") != std::string::npos) ||
            (dev.name.find("mouse") != std::string::npos);

        bool hasPlaceholder = std::any_of(dev.lights.begin(), dev.lights.end(),
            [](const AlienFX_SDK::Afx_light& l) {
                return l.name.rfind("LED Zone ", 0) == 0 || l.name.rfind("Light ", 0) == 0;
            });
        bool allZeroScancode = !dev.lights.empty() && std::all_of(dev.lights.begin(), dev.lights.end(),
            [](const AlienFX_SDK::Afx_light& l) { return l.scancode == 0; });
        bool missingMouseZero = isMouseDevice && !std::any_of(dev.lights.begin(), dev.lights.end(),
            [](const AlienFX_SDK::Afx_light& l) { return l.lightid == 0; });
        bool hasInvalidMouseId = isMouseDevice && std::any_of(dev.lights.begin(), dev.lights.end(),
            [](const AlienFX_SDK::Afx_light& l) { return l.lightid > 1; });
        bool needsUpgrade = dev.lights.empty() ||
            (isDarfonKeyboard && (hasPlaceholder || dev.lights.size() <= 20 || allZeroScancode)) ||
            (isMouseDevice && (hasPlaceholder || dev.lights.size() != 2 || missingMouseZero || hasInvalidMouseId));

        if (needsUpgrade) {
            bool hadLegacy1BasedMouse = isMouseDevice && missingMouseZero &&
                std::any_of(dev.lights.begin(), dev.lights.end(),
                    [](const AlienFX_SDK::Afx_light& l) { return l.lightid == 1 || l.lightid == 2 || l.lightid == 3; });
            dev.lights.clear();

            if (!isMouseDevice && !csvContent.empty()) {
                // 1. Try matching vid/pid in Mappings/devices.csv (external override or embedded RCDATA)
                std::istringstream file(csvContent);
                std::string line;
                bool inMatchingDevice = false;
                bool foundDevice = false;
                while (std::getline(file, line)) {
                    if (line.empty()) continue;
                    std::vector<std::string> cols = ParseCsvLine(line);
                    if (cols.empty()) continue;

                    if (cols[0] == "0" && cols.size() >= 4) {
                        if (foundDevice) break;
                        int fvid = std::atoi(cols[1].c_str());
                        int fpid = std::atoi(cols[2].c_str());
                        inMatchingDevice = (fvid == dev.vid && fpid == dev.pid);
                        if (inMatchingDevice) foundDevice = true;
                    } else if (cols[0] == "3") {
                        if (inMatchingDevice) break;
                        inMatchingDevice = false;
                    } else if (inMatchingDevice && cols[0] == "1" && cols.size() >= 4) {
                        byte lid = static_cast<byte>(std::atoi(cols[1].c_str()));
                        bool dup = std::any_of(dev.lights.begin(), dev.lights.end(),
                            [lid](const AlienFX_SDK::Afx_light& x) { return x.lightid == lid; });
                        if (dup) continue;

                        AlienFX_SDK::Afx_light l{};
                        l.lightid = lid;
                        l.data = static_cast<DWORD>(std::strtoul(cols[2].c_str(), nullptr, 10));
                        l.name = cols[3];
                        if (isDarfonKeyboard) {
                            for (const auto& dk : darfonTemplate) {
                                if (dk.lightid == l.lightid) {
                                    if (l.scancode == 0) l.scancode = dk.scancode;
                                    if (l.name.empty() || l.name.rfind("Light ", 0) == 0) l.name = dk.name;
                                    break;
                                }
                            }
                        }
                        dev.lights.push_back(l);
                        anyAdded = true;
                    }
                }
            }

            // 2. Fallback: full per-key layout for Darfon keyboards, canonical 0-based 2 zones for AW610M/V7 mice, or 0..79 for 0551 chassis
            if (dev.lights.empty()) {
                if (isDarfonKeyboard) {
                    dev.lights = darfonTemplate;
                    anyAdded = true;
                } else if (isMouseDevice) {
                    dev.lights.push_back({ 0, { 0, 0 }, "Side Strips & Wheel" });
                    dev.lights.push_back({ 1, { 0, 0 }, "Mouse Logo" });
                    if (hadLegacy1BasedMouse) {
                        if (auto* groupsVec = conf->afx_dev.GetGroups()) {
                            for (auto& g : *groupsVec) {
                                for (auto git = g.lights.begin(); git != g.lights.end(); ) {
                                    if (git->did == dev.pid && git->lid >= 1 && git->lid <= 2) {
                                        git->lid = static_cast<WORD>(git->lid - 1);
                                        ++git;
                                    } else if (git->did == dev.pid && git->lid > 2) {
                                        git = g.lights.erase(git);
                                    } else {
                                        ++git;
                                    }
                                }
                            }
                        }
                    }
                    anyAdded = true;
                } else {
                    byte fallbackCount = 16;
                    if (dev.dev && dev.dev->version == AlienFX_SDK::API_V4) {
                        fallbackCount = (dev.pid == 0x0551)
                            ? static_cast<byte>(dev.dev->v4MaxZones > 0 ? dev.dev->v4MaxZones : 80)
                            : (dev.dev->v4MaxZones > 0 ? dev.dev->v4MaxZones : 16);
                    } else if (dev.dev && dev.dev->version == AlienFX_SDK::API_ACPI) {
                        fallbackCount = 8;
                    }
                    for (byte i = 0; i < fallbackCount; ++i) {
                        AlienFX_SDK::Afx_light l{};
                        l.lightid = i;
                        l.flags = 0;
                        l.name = (dev.dev && dev.dev->version == AlienFX_SDK::API_ACPI)
                            ? ("ACPI Chassis Zone " + std::to_string(i))
                            : ("LED Zone " + std::to_string(i));
                        dev.lights.push_back(l);
                    }
                    anyAdded = true;
                }
            }
        }

        // Ensure AA18250 AW-ELC (PID 0x0551) has the exact 45-LED hardware mapping (0..44)
        if (dev.dev && dev.dev->version == AlienFX_SDK::API_V4 && dev.pid == 0x0551) {
            auto getCanonical0551Name = [](byte lid, WORD& outFlags) -> std::string {
                outFlags = 0;
                if (lid <= 30) return "Rear Lightbar " + std::to_string(lid + 1);
                if (lid == 31) { outFlags = ALIENFX_FLAG_POWER; return "Power Button"; }
                if (lid == 32) return "Lid Alienhead";
                if (lid == 33) return "Right Fan";
                if (lid == 34) return "Left Fan";
                if (lid >= 35 && lid <= 44) return "Touchpad " + std::to_string(lid - 34);
                return "LED Zone " + std::to_string(lid);
            };
            auto isGenericZoneName = [](const std::string& nm) -> bool {
                return nm.empty() || nm.rfind("LED Zone ", 0) == 0 || nm.rfind("Light ", 0) == 0 ||
                    nm.rfind("Rear Vents ", 0) == 0 ||
                    nm == "Rear" || nm == "Logo" || nm == "Left" || nm == "Right" || nm == "Power";
            };
            int targetCount = 45;
            for (int i = 0; i < targetCount; ++i) {
                byte lid = static_cast<byte>(i);
                WORD cFlags = 0;
                std::string cName = getCanonical0551Name(lid, cFlags);
                auto it = std::find_if(dev.lights.begin(), dev.lights.end(),
                    [lid](const AlienFX_SDK::Afx_light& l) { return l.lightid == lid; });
                if (it == dev.lights.end()) {
                    AlienFX_SDK::Afx_light nl{};
                    nl.lightid = lid;
                    nl.flags = cFlags;
                    nl.name = cName;
                    dev.lights.push_back(nl);
                    anyAdded = true;
                } else {
                    if (isGenericZoneName(it->name)) {
                        it->name = cName;
                        anyAdded = true;
                    }
                    if (lid == 31) {
                        if ((it->flags & ALIENFX_FLAG_POWER) == 0) {
                            it->flags |= ALIENFX_FLAG_POWER;
                            anyAdded = true;
                        }
                    } else if (it->flags & ALIENFX_FLAG_POWER) {
                        it->flags &= ~ALIENFX_FLAG_POWER;
                        anyAdded = true;
                    }
                }
            }
            for (auto lit = dev.lights.begin(); lit != dev.lights.end(); ) {
                if (lit->lightid >= targetCount && lit->name.rfind("LED Zone ", 0) == 0) {
                    lit = dev.lights.erase(lit);
                    anyAdded = true;
                } else {
                    ++lit;
                }
            }
        }

        // Trim out-of-range auto-generated V4 chassis zones only when hardware explicitly reported v4MaxZones (non-0x0551)
        if (dev.dev && dev.dev->version == AlienFX_SDK::API_V4 && dev.pid != 0x0551 && dev.dev->v4MaxZones > 0) {
            byte trimLimit = dev.dev->v4MaxZones;
            for (auto lit = dev.lights.begin(); lit != dev.lights.end(); ) {
                if (lit->lightid >= trimLimit && lit->name.rfind("LED Zone ", 0) == 0) {
                    lit = dev.lights.erase(lit);
                    anyAdded = true;
                } else {
                    ++lit;
                }
            }
        }

        // 3. Ensure full-size Darfon keyboards have Numpad & any missing template keys
        if (isDarfonKeyboard) {
            for (const auto& dk : darfonTemplate) {
                bool exists = std::any_of(dev.lights.begin(), dev.lights.end(),
                    [&](const AlienFX_SDK::Afx_light& x) { return x.lightid == dk.lightid; });
                if (!exists) {
                    dev.lights.push_back(dk);
                    anyAdded = true;
                }
            }
        }
    }
    if (anyAdded) {
        conf->afx_dev.SaveMappings();
    }
}

static void EnsureDefaultAuroraProfile() {
    if (!conf || !conf->activeProfile) return;
    if (conf->activeProfile->id != 0 || !conf->activeProfile->lightsets.empty()) return;

    DWORD nextGid = 0x10001;
    auto* groups = conf->afx_dev.GetGroups();
    if (!groups) return;
    for (const auto& g : *groups) {
        if (g.gid >= nextGid) nextGid = g.gid + 1;
    }

    AlienFX_SDK::Afx_group grp{};
    grp.gid = nextGid;
    grp.name = "All Devices (Aurora)";
    for (const auto& dev : conf->afx_dev.fxdevs) {
        for (const auto& l : dev.lights) {
            if (l.flags & ALIENFX_FLAG_POWER) continue;
            AlienFX_SDK::Afx_groupLight gl{};
            gl.did = dev.pid;
            gl.lid = l.lightid;
            grp.lights.push_back(gl);
        }
    }
    if (grp.lights.empty()) return;

    groups->push_back(grp);
    conf->afx_dev.SaveMappings();

    groupset gs{};
    gs.group = static_cast<int>(grp.gid);
    gs.fromColor = true;
    gs.brightness = 100;
    gs.baseColor = { 255, 240, 0, 255 }; // BGRA: #00F0FF
    gs.color = {
        { AlienFX_SDK::AlienFX_A_Rainbow, 50, 0, 0, 240, 255 },   // #00F0FF
        { AlienFX_SDK::AlienFX_A_Rainbow, 50, 0, 123, 44, 191 },  // #7B2CBF
        { AlienFX_SDK::AlienFX_A_Rainbow, 50, 0, 255, 0, 127 }    // #FF007F
    };

    conf->modifyProfile.lockWrite();
    conf->activeProfile->lightsets.push_back(std::move(gs));
    conf->modifyProfile.unlockWrite();
    conf->Save();
}

static void InitTrayIcon(HWND hwnd) {
    g_nid.szTip[0] = L'\0';
    if (EnsureTrayIconAdded(hwnd)) {
        UpdateTrayIconAndTooltip(false);
    } else if (hwnd) {
        SetTimer(hwnd, TIMER_TRAY_RETRY, 500, nullptr);
    }
}

static void RemoveTrayIcon() {
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayAdded = false;
    }
}

static void InitWebView(HWND hwnd);

static void HideMainWindow(HWND hwnd) {
    if (!hwnd) return;
    if (g_webviewController) {
        g_webviewController->put_IsVisible(FALSE);
    }
    ShowWindow(hwnd, SW_HIDE);
}

static void ShowMainWindow(HWND hwnd) {
    if (!hwnd || g_exiting.load(std::memory_order_acquire)) return;
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    } else {
        ShowWindow(hwnd, SW_SHOW);
    }
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);

    if (g_webviewController) {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        g_webviewController->put_Bounds(bounds);
        g_webviewController->put_IsVisible(TRUE);
        g_webviewController->NotifyParentWindowPositionChanged();
        g_webviewController->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    } else if (!g_webviewInitializing) {
        InitWebView(hwnd);
    }
}

static void PostJsonToUI(const std::string& json) {
    if (g_webview && !g_exiting.load(std::memory_order_acquire)) {
        std::wstring wjson = Utf8ToWide(json);
        g_webview->PostWebMessageAsJson(wjson.c_str());
    }
}

static void PostUiJsonFromAnyThread(const std::string& json) {
    if (!mDlg || g_exiting.load(std::memory_order_acquire)) return;
    auto* payload = new std::string(json);
    if (!PostMessageW(mDlg, WM_APP_POST_UI_JSON, 0, reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
}

static TrayMenu::TraySnapshot BuildTraySnapshot() {
    TrayMenu::TraySnapshot snap;
    PerformanceSnapshot perf = CockpitBridge::GetCachedPerformance();
    snap.cpuUtilPct = perf.cpuUtilPct;
    snap.gpuUtilPct = perf.gpuUtilPct;
    snap.memPct     = perf.memPct;
    snap.cpuTempC   = perf.cpuTempC;
    snap.gpuTempC   = perf.gpuTempC;
    snap.cpuFanRpm  = perf.cpuFanRpm;

    if (conf) {
        snap.lightsOn          = (conf->lightsOn != 0);
        snap.lightsDimmed      = (conf->stateDimmed != 0);
        snap.lightsEffectiveOn = (conf->lightsOn && conf->stateOn);
        snap.autoScreenOff     = (conf->autoScreenOff != 0);
        snap.autoScreenOffSec  = static_cast<int>(conf->autoScreenOffSec);
        snap.autoKbdOff        = (conf->autoKbdOff != 0);
        snap.autoKbdOffSec     = static_cast<int>(conf->autoKbdOffSec);
        for (size_t i = 0; i < conf->profiles.size() && i < 20; ++i) {
            if (!conf->profiles[i] || conf->profiles[i]->id == 9999) continue;
            TrayMenu::ProfileChoice pc;
            pc.index  = i;
            pc.name   = Utf8ToWide(conf->profiles[i]->name);
            pc.active = (conf->activeProfile && conf->activeProfile->id == conf->profiles[i]->id);
            if (pc.active) snap.activeProfileName = pc.name;
            snap.profiles.push_back(std::move(pc));
        }
    }

    snap.activePerfProfile = CockpitBridge::GetActivePerfProfile();
    snap.batteries         = GetBatteriesForTray();
    snap.appVersion        = L"v" + Utf8ToWide(ALIENCOCKPIT_VERSION);
    return snap;
}

static void HandleTrayAction(HWND hwnd, const std::string& action) {
    if (action == "open") {
        ShowMainWindow(hwnd);
    } else if (action.rfind("nav:", 0) == 0) {
        std::string tab = action.substr(4);
        g_pendingNavigateTab = tab;
        ShowMainWindow(hwnd);
        if (g_webview) {
            PostJsonToUI("{\"type\":\"navigate\",\"tab\":\"" + tab + "\"}");
            g_pendingNavigateTab.clear();
        }
    } else if (action == "toggleLights" && conf && fxhl) {
        conf->lightsOn = conf->lightsOn ? 0 : 1;
        if (!conf->lightsOn) {
            g_kbdAutoOffActive.store(false, std::memory_order_release);
            fxhl->kbdIdleOff.store(false, std::memory_order_release);
        } else {
            g_kbdAutoOffActive.store(false, std::memory_order_release);
            g_kbdIdleArmMs = GetTickCount64();
            if (fxhl->IsKeyboardIdleOff()) {
                fxhl->kbdIdleOff.store(false, std::memory_order_release);
                CockpitBridge::NotifyKeyboardWake();
            }
        }
        fxhl->SetState(true);
        if (conf->lightsOn) {
            fxhl->ClearAndRefresh(true);
        }
        conf->Save();
        SyncIdleTimer(hwnd);
        UpdateTrayIconAndTooltip(false);
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    } else if (action == "toggleAutoScreenOff" && conf) {
        conf->autoScreenOff = conf->autoScreenOff ? 0 : 1;
        conf->Save();
        OnIdleSettingsChanged(hwnd, true, false);
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    } else if (action.rfind("screenOffSec:", 0) == 0 && conf) {
        int sec = std::clamp(static_cast<int>(std::strtol(action.substr(13).c_str(), nullptr, 10)), 10, 14400);
        conf->autoScreenOff = 1;
        conf->autoScreenOffSec = static_cast<DWORD>(sec);
        conf->Save();
        OnIdleSettingsChanged(hwnd, true, false);
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    } else if (action == "toggleAutoKbdOff" && conf) {
        conf->autoKbdOff = conf->autoKbdOff ? 0 : 1;
        conf->Save();
        OnIdleSettingsChanged(hwnd, false, true);
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    } else if (action.rfind("kbdOffSec:", 0) == 0 && conf) {
        int sec = std::clamp(static_cast<int>(std::strtol(action.substr(10).c_str(), nullptr, 10)), 5, 14400);
        conf->autoKbdOff = 1;
        conf->autoKbdOffSec = static_cast<DWORD>(sec);
        conf->Save();
        OnIdleSettingsChanged(hwnd, false, true);
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    } else if (action.rfind("perf:", 0) == 0) {
        std::string mode = action.substr(5);
        std::string resp = CockpitBridge::HandleMessage("{\"cmd\":\"applyPerformanceProfile\",\"profile\":\"" + mode + "\"}");
        PostJsonToUI(resp);
    } else if (action.rfind("profile:", 0) == 0 && conf && eve) {
        size_t idx = static_cast<size_t>(std::strtoull(action.substr(8).c_str(), nullptr, 10));
        if (idx < conf->profiles.size()) {
            eve->SwitchActiveProfile(conf->profiles[idx], true);
            UpdateTrayIconAndTooltip(false);
            PostJsonToUI(CockpitBridge::BuildFullStateJson());
        }
    } else if (action == "checkUpdate") {
        g_pendingNavigateTab = "about";
        ShowMainWindow(hwnd);
        if (g_webview) {
            PostJsonToUI("{\"type\":\"navigate\",\"tab\":\"about\"}");
            g_pendingNavigateTab.clear();
            g_pendingUpdateCheck = false;
            AppUpdater::CheckForUpdatesAsync(PostUiJsonFromAnyThread, false);
        } else {
            g_pendingUpdateCheck = true;
        }
    } else if (action == "kofi") {
        ShellExecuteW(nullptr, L"open", L"https://ko-fi.com/irvingngr", nullptr, nullptr, SW_SHOWNORMAL);
    } else if (action == "exit") {
        g_exiting.store(true, std::memory_order_release);
        DestroyWindow(hwnd);
    }
}

static void ShowTrayMenu(HWND hwnd) {
    if (g_telemetryBatteryWakeEvent) {
        SetEvent(g_telemetryBatteryWakeEvent);
    }
    UpdateTrayIconAndTooltip(false);

    POINT pt{};
    GetCursorPos(&pt);
    TrayMenu::ShowContextMenu(hwnd, pt, BuildTraySnapshot, [hwnd](const std::string& action) {
        HandleTrayAction(hwnd, action);
    });
}

static void LaunchCopilotTarget(HWND hwnd) {
    if (!conf || conf->copilotAppPath.empty()) return;
    if (conf->copilotAppPath == "@cockpit") {
        ShowMainWindow(hwnd);
        return;
    }
    std::wstring rawPath = Utf8ToWide(conf->copilotAppPath);
    if (rawPath.empty()) return;

    wchar_t expanded[1024]{};
    DWORD expLen = ExpandEnvironmentStringsW(rawPath.c_str(), expanded, static_cast<DWORD>(sizeof(expanded) / sizeof(expanded[0])));
    std::wstring targetPath = (expLen > 0 && expLen < sizeof(expanded) / sizeof(expanded[0])) ? std::wstring(expanded) : rawPath;

    std::wstring workDir;
    if (targetPath.size() < MAX_PATH && PathFileExistsW(targetPath.c_str())) {
        wchar_t dirBuf[MAX_PATH]{};
        wcsncpy_s(dirBuf, targetPath.c_str(), _TRUNCATE);
        PathRemoveFileSpecW(dirBuf);
        workDir = dirBuf;
    }

    std::wstring argsW = Utf8ToWide(conf->copilotAppArgs);
    AllowSetForegroundWindow(ASFW_ANY);
    ShellExecuteW(
        nullptr,
        L"open",
        targetPath.c_str(),
        argsW.empty() ? nullptr : argsW.c_str(),
        workDir.empty() ? nullptr : workDir.c_str(),
        SW_SHOWNORMAL);
}

static void BrowseCopilotExecutable(HWND hwnd) {
    wchar_t fileBuf[MAX_PATH * 2]{};
    if (conf && !conf->copilotAppPath.empty() && conf->copilotAppPath != "@cockpit") {
        std::wstring cur = Utf8ToWide(conf->copilotAppPath);
        if (PathFileExistsW(cur.c_str())) {
            wcsncpy_s(fileBuf, cur.c_str(), _TRUNCATE);
        }
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(OPENFILENAMEW);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Applications (*.exe;*.lnk;*.bat;*.cmd)\0*.exe;*.lnk;*.bat;*.cmd\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(fileBuf) / sizeof(fileBuf[0]));
    ofn.lpstrTitle = L"Select Executable for Copilot (CP) Key";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn) && fileBuf[0] != L'\0' && conf) {
        conf->copilotAppPath = WideToUtf8(fileBuf);
        conf->copilotRemap = 1;
        conf->Save();
        PostJsonToUI(CockpitBridge::BuildFullStateJson());
    }
}

static void InitWebView(HWND hwnd) {
    if (g_webviewInitializing || g_webviewController || !hwnd || g_exiting.load(std::memory_order_acquire)) {
        return;
    }
    g_webviewInitializing = true;
    std::wstring userDataFolder = GetWebViewUserDataFolder();
    HRESULT hrEnv = CreateCoreWebView2EnvironmentWithOptions(nullptr, userDataFolder.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env || g_exiting.load(std::memory_order_acquire) || !IsWindow(hwnd)) {
                    g_webviewInitializing = false;
                    if (!g_exiting.load(std::memory_order_acquire) && IsWindow(hwnd) && IsWindowVisible(hwnd)) {
                        MessageBoxW(hwnd, L"Failed to initialize Microsoft Edge WebView2 Runtime.\nPlease ensure WebView2 Runtime is installed.", L"AlienCockpit", MB_OK | MB_ICONERROR);
                    }
                    return result;
                }
                ComPtr<ICoreWebView2Environment> envPtr(env);
                HRESULT hrCtrl = env->CreateCoreWebView2Controller(hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [hwnd, envPtr](HRESULT res, ICoreWebView2Controller* controller) -> HRESULT {
                            g_webviewInitializing = false;
                            if (FAILED(res) || !controller || g_exiting.load(std::memory_order_acquire) || !IsWindow(hwnd)) {
                                if (controller) controller->Close();
                                if (!g_exiting.load(std::memory_order_acquire) && IsWindow(hwnd) && IsWindowVisible(hwnd)) {
                                    MessageBoxW(hwnd, L"Failed to create WebView2 controller.", L"AlienCockpit", MB_OK | MB_ICONERROR);
                                }
                                return res;
                            }
                            g_webviewController = controller;
                            g_webviewController->get_CoreWebView2(&g_webview);

                            RECT bounds{};
                            GetClientRect(hwnd, &bounds);
                            g_webviewController->put_Bounds(bounds);
                            g_webviewController->put_IsVisible(IsWindowVisible(hwnd) ? TRUE : FALSE);
                            g_webviewController->NotifyParentWindowPositionChanged();

                            // Set dark background to prevent white flash
                            ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(g_webviewController.As(&ctrl2))) {
                                COREWEBVIEW2_COLOR bg = { 255, 5, 7, 13 };
                                ctrl2->put_DefaultBackgroundColor(bg);
                            }

                            ComPtr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(g_webview->get_Settings(&settings))) {
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_IsZoomControlEnabled(FALSE);
                                ComPtr<ICoreWebView2Settings9> settings9;
                                if (SUCCEEDED(settings.As(&settings9))) {
                                    settings9->put_IsNonClientRegionSupportEnabled(TRUE);
                                }
                            }

                            // Serve UI directly from embedded RCDATA resources (or external ui/ folder if present for dev override)
                            std::wstring uiDir = GetExeDirectory() + L"\\ui";
                            std::wstring externalIndex = uiDir + L"\\index.html";
                            if (PathFileExistsW(externalIndex.c_str()) != FALSE) {
                                ComPtr<ICoreWebView2_3> wv3;
                                if (SUCCEEDED(g_webview.As(&wv3))) {
                                    wv3->SetVirtualHostNameToFolderMapping(
                                        L"aliencockpit.local", uiDir.c_str(),
                                        COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                }
                            } else {
                                g_webview->AddWebResourceRequestedFilter(
                                    L"https://aliencockpit.local/*",
                                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                                g_webview->add_WebResourceRequested(
                                    Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                        [envPtr](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                            if (!args || !envPtr) return S_OK;
                                            ComPtr<ICoreWebView2WebResourceRequest> req;
                                            if (FAILED(args->get_Request(&req)) || !req) return S_OK;
                                            LPWSTR uriRaw = nullptr;
                                            if (FAILED(req->get_Uri(&uriRaw)) || !uriRaw) return S_OK;
                                            std::wstring uri(uriRaw);
                                            CoTaskMemFree(uriRaw);

                                            static const std::wstring kPrefix = L"https://aliencockpit.local";
                                            if (uri.size() < kPrefix.size() ||
                                                _wcsnicmp(uri.c_str(), kPrefix.c_str(), kPrefix.size()) != 0) {
                                                return S_OK;
                                            }
                                            std::wstring path = uri.substr(kPrefix.size());
                                            size_t qPos = path.find_first_of(L"?#");
                                            if (qPos != std::wstring::npos) {
                                                path = path.substr(0, qPos);
                                            }

                                            UINT resId = 0;
                                            const wchar_t* mime = nullptr;
                                            const BYTE* data = nullptr;
                                            DWORD size = 0;
                                            if (ResolveEmbeddedUiResource(path, resId, mime) &&
                                                LoadEmbeddedResource(resId, data, size)) {
                                                ComPtr<IStream> stream;
                                                stream.Attach(SHCreateMemStream(data, size));
                                                if (stream) {
                                                    std::wstring headers = std::wstring(L"Content-Type: ") + mime +
                                                        L"\r\nCache-Control: no-cache\r\nAccess-Control-Allow-Origin: *";
                                                    ComPtr<ICoreWebView2WebResourceResponse> response;
                                                    if (SUCCEEDED(envPtr->CreateWebResourceResponse(
                                                            stream.Get(), 200, L"OK", headers.c_str(), &response)) && response) {
                                                        args->put_Response(response.Get());
                                                    }
                                                }
                                            } else {
                                                ComPtr<ICoreWebView2WebResourceResponse> response;
                                                if (SUCCEEDED(envPtr->CreateWebResourceResponse(
                                                        nullptr, 404, L"Not Found", L"Content-Type: text/plain", &response)) && response) {
                                                    args->put_Response(response.Get());
                                                }
                                            }
                                            return S_OK;
                                        }).Get(), nullptr);
                            }

                            g_webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [hwnd](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        if (g_exiting.load(std::memory_order_acquire)) return S_OK;
                                        LPWSTR msgRaw = nullptr;
                                        if (SUCCEEDED(args->get_WebMessageAsJson(&msgRaw)) && msgRaw) {
                                            std::string jsonStr = WideToUtf8(msgRaw);
                                            CoTaskMemFree(msgRaw);
                                            if (jsonStr.find("\"windowDrag\"") != std::string::npos) {
                                                ReleaseCapture();
                                                PostMessageW(hwnd, WM_APP_WINDOW_DRAG, 0, 0);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"windowMinimize\"") != std::string::npos) {
                                                ShowWindow(hwnd, SW_MINIMIZE);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"windowMaximize\"") != std::string::npos) {
                                                ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"windowClose\"") != std::string::npos) {
                                                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"restartAsAdmin\"") != std::string::npos) {
                                                RelaunchAsAdmin(hwnd, false);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"checkUpdate\"") != std::string::npos) {
                                                SimpleJson::Value req = SimpleJson::parse(jsonStr);
                                                bool silent = req.get("silent").asBool(false);
                                                AppUpdater::CheckForUpdatesAsync(PostUiJsonFromAnyThread, silent);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"installUpdate\"") != std::string::npos) {
                                                SimpleJson::Value req = SimpleJson::parse(jsonStr);
                                                std::string dlUrl = req.get("downloadUrl").asString();
                                                std::uint64_t expectedSz = static_cast<std::uint64_t>(req.get("assetSize").asDouble(0.0));
                                                std::string targetVer = req.get("latestVersion").asString();
                                                AppUpdater::DownloadAndApplyAsync(
                                                    dlUrl,
                                                    expectedSz,
                                                    targetVer,
                                                    PostUiJsonFromAnyThread,
                                                    [hwnd]() {
                                                        if (IsWindow(hwnd)) {
                                                            PostMessageW(hwnd, WM_APP_EXIT_FOR_UPDATE, 0, 0);
                                                        }
                                                    });
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"browseCopilotExe\"") != std::string::npos) {
                                                PostMessageW(hwnd, WM_APP_BROWSE_COPILOT_EXE, 0, 0);
                                                return S_OK;
                                            }
                                            if (jsonStr.find("\"testCopilotKey\"") != std::string::npos) {
                                                PostMessageW(hwnd, WM_APP_LAUNCH_COPILOT_APP, 0, 0);
                                                return S_OK;
                                            }
                                            std::string resp = CockpitBridge::HandleMessage(jsonStr);
                                            if (jsonStr.find("\"setSettings\"") != std::string::npos) {
                                                OnIdleSettingsChanged(hwnd,
                                                    jsonStr.find("\"autoScreenOff") != std::string::npos,
                                                    jsonStr.find("\"autoKbdOff") != std::string::npos);
                                            }
                                            if (jsonStr.find("\"toggleLights\"") != std::string::npos ||
                                                (g_kbdAutoOffActive.load(std::memory_order_acquire) && fxhl && !fxhl->IsKeyboardIdleOff())) {
                                                g_kbdAutoOffActive.store(false, std::memory_order_release);
                                                if (conf && conf->lightsOn) {
                                                    g_kbdIdleArmMs = GetTickCount64();
                                                }
                                                SyncIdleTimer(hwnd);
                                            }
                                            if (jsonStr.find("\"toggleLights\"") != std::string::npos ||
                                                jsonStr.find("\"toggleWaves\"") != std::string::npos ||
                                                jsonStr.find("\"toggleSummer\"") != std::string::npos ||
                                                jsonStr.find("\"emergencyWhite\"") != std::string::npos ||
                                                jsonStr.find("\"activateProfile\"") != std::string::npos ||
                                                jsonStr.find("\"applyGamePreset\"") != std::string::npos ||
                                                jsonStr.find("\"restorePreset\"") != std::string::npos ||
                                                jsonStr.find("\"setBrightness\"") != std::string::npos ||
                                                jsonStr.find("\"setSettings\"") != std::string::npos) {
                                                UpdateTrayIconAndTooltip(false);
                                            }
                                            PostJsonToUI(resp);
                                            if (jsonStr.find("\"getState\"") != std::string::npos) {
                                                if (!g_pendingNavigateTab.empty()) {
                                                    std::string navMsg = "{\"type\":\"navigate\",\"tab\":\"" + g_pendingNavigateTab + "\"}";
                                                    g_pendingNavigateTab.clear();
                                                    PostJsonToUI(navMsg);
                                                }
                                                if (g_pendingUpdateCheck) {
                                                    g_pendingUpdateCheck = false;
                                                    AppUpdater::CheckForUpdatesAsync(PostUiJsonFromAnyThread, false);
                                                }
                                            }
                                        }
                                        return S_OK;
                                    }).Get(), nullptr);

                            g_webview->Navigate(L"https://aliencockpit.local/index.html");
                            return S_OK;
                        }).Get());
                if (FAILED(hrCtrl)) {
                    g_webviewInitializing = false;
                }
                return S_OK;
            }).Get());
    if (FAILED(hrEnv)) {
        g_webviewInitializing = false;
        if (IsWindowVisible(hwnd)) {
            MessageBoxW(hwnd, L"Could not start WebView2 Environment. Please install the Microsoft Edge WebView2 Runtime.", L"AlienCockpit", MB_OK | MB_ICONERROR);
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_wmTaskbarCreated && msg == g_wmTaskbarCreated) {
        g_trayAdded = false;
        InitTrayIcon(hwnd);
        return 0;
    }
    if (g_wmShowMainWindow && msg == g_wmShowMainWindow) {
        ShowMainWindow(hwnd);
        return 0;
    }

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            NCCALCSIZE_PARAMS* pncsp = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            UINT dpi = GetDpiForWindow(hwnd);
            int frameX = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            int frameY = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            if (IsZoomed(hwnd)) {
                pncsp->rgrc[0].left += frameX;
                pncsp->rgrc[0].top += frameY;
                pncsp->rgrc[0].right -= frameX;
                pncsp->rgrc[0].bottom -= frameY;
            } else {
                pncsp->rgrc[0].left += frameX;
                pncsp->rgrc[0].right -= frameX;
                pncsp->rgrc[0].bottom -= frameY;
            }
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(hwnd, msg, wParam, lParam);
        if (hit != HTCLIENT) return hit;
        if (IsZoomed(hwnd)) return HTCLIENT;
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        UINT dpi = GetDpiForWindow(hwnd);
        int border = MulDiv(6, dpi, 96);
        bool top = pt.y < border;
        bool bottom = pt.y >= rc.bottom - border;
        bool left = pt.x < border;
        bool right = pt.x >= rc.right - border;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        return HTCLIENT;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        UINT dpi = GetDpiForWindow(hwnd);
        if (!dpi) dpi = 96;
        mmi->ptMinTrackSize.x = MulDiv(960, dpi, 96);
        mmi->ptMinTrackSize.y = MulDiv(640, dpi, 96);
        return 0;
    }

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            HideMainWindow(hwnd);
        } else if (g_webviewController) {
            RECT bounds{};
            GetClientRect(hwnd, &bounds);
            g_webviewController->put_Bounds(bounds);
            g_webviewController->NotifyParentWindowPositionChanged();
        }
        return 0;

    case WM_MOVE:
        if (g_webviewController) {
            g_webviewController->NotifyParentWindowPositionChanged();
        }
        return 0;

    case WM_DPICHANGED: {
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(hwnd, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (g_webviewController) {
            RECT bounds{};
            GetClientRect(hwnd, &bounds);
            g_webviewController->put_Bounds(bounds);
            g_webviewController->NotifyParentWindowPositionChanged();
        }
        return 0;
    }

    case WM_ENTERSIZEMOVE:
        g_isMovingOrSizing = true;
        return 0;

    case WM_EXITSIZEMOVE:
        g_isMovingOrSizing = false;
        if (g_webviewController) {
            g_webviewController->NotifyParentWindowPositionChanged();
        }
        return 0;

    case WM_APP_WINDOW_DRAG:
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;

    case WM_APP_SYNC_TRAY:
        UpdateTrayIconAndTooltip(false);
        return 0;

    case WM_APP_POST_UI_JSON: {
        auto* payload = reinterpret_cast<std::string*>(lParam);
        if (payload) {
            PostJsonToUI(*payload);
            delete payload;
        }
        return 0;
    }

    case WM_APP_EXIT_FOR_UPDATE:
        g_exiting.store(true, std::memory_order_release);
        DestroyWindow(hwnd);
        return 0;

    case WM_APP_LAUNCH_COPILOT_APP:
        LaunchCopilotTarget(hwnd);
        return 0;

    case WM_APP_BROWSE_COPILOT_EXE:
        BrowseCopilotExecutable(hwnd);
        return 0;

    case WM_APP_IDLE_WAKE:
        g_idleWakePosted.store(false, std::memory_order_release);
        HandleIdleWake(hwnd, wParam != 0);
        return 0;

    case WM_APP_TURN_SCREEN_OFF:
        if (!g_exiting.load(std::memory_order_acquire) &&
            g_screenAutoOffActive.load(std::memory_order_acquire) &&
            !g_sessionLocked) {
            DefWindowProcW(hwnd, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        }
        return 0;

    case WM_CLOSE:
        // Minimize to tray instead of quitting
        HideMainWindow(hwnd);
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        if (wParam) {
            g_exiting.store(true, std::memory_order_release);
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_TIMER:
        if (g_exiting.load(std::memory_order_acquire)) return 0;
        if (wParam == TIMER_TELEMETRY) {
            if (!g_isMovingOrSizing) {
                UpdateTrayIconAndTooltip();
                if (IsWindowVisible(hwnd) && g_webview) {
                    PostJsonToUI(CockpitBridge::BuildTelemetryJson());
                }
            }
        } else if (wParam == TIMER_EFFECTS) {
            CockpitBridge::StepAnimatedEffects();
        } else if (wParam == TIMER_IDLE_CHECK) {
            CheckIdleAutoOff(hwnd);
        } else if (wParam == TIMER_TRAY_RETRY) {
            if (g_trayAdded) {
                KillTimer(hwnd, TIMER_TRAY_RETRY);
            } else {
                InitTrayIcon(hwnd);
            }
        } else if (wParam == TIMER_DEVCHANGE_RESCAN) {
            KillTimer(hwnd, TIMER_DEVCHANGE_RESCAN);
            if (conf && fxhl && !g_exiting.load(std::memory_order_acquire)) {
                fxhl->Stop();
                bool changed = conf->afx_dev.AlienFXEnumDevices(mon ? mon->acpi : nullptr);
                if (changed) {
                    EnsureDefaultDeviceMappings();
                }
                fxhl->Start();
                if (changed && g_webview) {
                    PostJsonToUI(CockpitBridge::BuildFullStateJson());
                }
                UpdateTrayIconAndTooltip(true);
            }
        }
        return 0;

    case WM_DEVICECHANGE:
        if (conf && fxhl && !g_exiting.load(std::memory_order_acquire) && wParam == 0x0007 /* DBT_DEVNODES_CHANGED */) {
            // Debounce hardware rescan so AC plug-in / USB-BT device storms never race with CLightsProc worker threads
            SetTimer(hwnd, TIMER_DEVCHANGE_RESCAN, 650, nullptr);
            if (g_telemetryBatteryWakeEvent) {
                SetEvent(g_telemetryBatteryWakeEvent);
            }
        }
        break;

    case WM_POWERBROADCAST:
        if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0) {
            const auto* pbs = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
            if (pbs->DataLength >= sizeof(DWORD) &&
                std::memcmp(&pbs->PowerSetting, &kGuidSessionDisplayStatus, sizeof(GUID)) == 0) {
                DWORD dispState = 1;
                std::memcpy(&dispState, pbs->Data, sizeof(DWORD));
                g_osDisplayState = dispState;
                if (dispState == 1 && g_screenAutoOffActive.load(std::memory_order_acquire) &&
                    (GetTickCount64() - g_screenOffTriggeredMs) > 600) {
                    g_screenAutoOffActive.store(false, std::memory_order_release);
                    g_screenIdleArmMs = GetTickCount64();
                    SyncScreenPowerRequests();
                    SyncIdleTimer(hwnd);
                }
            }
            return TRUE;
        }
        if (!g_exiting.load(std::memory_order_acquire) && !g_inPowerTransition &&
            (wParam == PBT_APMPOWERSTATUSCHANGE || wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)) {
            g_inPowerTransition = true;
            if (eve) eve->ChangePowerState();
            if (fxhl) fxhl->SetState(true);
            if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                g_screenAutoOffActive.store(false, std::memory_order_release);
                OnIdleSettingsChanged(hwnd, true, true);
            } else {
                SyncScreenPowerRequests();
            }
            UpdateTrayIconAndTooltip(true);
            if (g_webview) {
                PostJsonToUI(CockpitBridge::BuildFullStateJson());
            }
            g_inPowerTransition = false;
        }
        return TRUE;

    case WM_WTSSESSION_CHANGE:
        if (wParam == WTS_SESSION_LOCK || wParam == WTS_CONSOLE_DISCONNECT) {
            g_sessionLocked = true;
            SyncScreenPowerRequests();
        } else if (wParam == WTS_SESSION_UNLOCK || wParam == WTS_CONSOLE_CONNECT) {
            g_sessionLocked = false;
            g_screenAutoOffActive.store(false, std::memory_order_release);
            g_screenIdleArmMs = GetTickCount64();
            g_kbdIdleArmMs = GetTickCount64();
            if (g_kbdAutoOffActive.load(std::memory_order_acquire) || (fxhl && fxhl->IsKeyboardIdleOff())) {
                WakeKeyboardFromIdle();
            }
            SyncScreenPowerRequests();
            SyncIdleTimer(hwnd);
        }
        return 0;

    case WM_TRAYICON:
        if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
            TrayMenu::HideAll();
            ShowMainWindow(hwnd);
        } else if (lParam == WM_RBUTTONUP) {
            ShowTrayMenu(hwnd);
        } else if (lParam == WM_MOUSEMOVE) {
            static ULONGLONG s_lastHoverSync = 0;
            ULONGLONG now = GetTickCount64();
            if (now - s_lastHoverSync >= 3000) {
                s_lastHoverSync = now;
                if (g_telemetryBatteryWakeEvent) {
                    SetEvent(g_telemetryBatteryWakeEvent);
                }
            }
            TrayMenu::NotifyTrayHover(hwnd, 1, BuildTraySnapshot);
        }
        return 0;

    case WM_COMMAND: {
        UINT id = LOWORD(wParam);
        if (id == IDM_TRAY_OPEN) {
            ShowMainWindow(hwnd);
        } else if (id >= IDM_TRAY_BATT_BASE && id < IDM_TRAY_BATT_BASE + 16) {
            g_pendingNavigateTab = "battery";
            ShowMainWindow(hwnd);
            if (g_webview) {
                PostJsonToUI("{\"type\":\"navigate\",\"tab\":\"battery\"}");
                g_pendingNavigateTab.clear();
            }
        } else if (id == IDM_TRAY_LIGHTS && conf && fxhl) {
            conf->lightsOn = conf->lightsOn ? 0 : 1;
            if (!conf->lightsOn) {
                g_kbdAutoOffActive.store(false, std::memory_order_release);
                fxhl->kbdIdleOff.store(false, std::memory_order_release);
            } else {
                g_kbdAutoOffActive.store(false, std::memory_order_release);
                g_kbdIdleArmMs = GetTickCount64();
                if (fxhl->IsKeyboardIdleOff()) {
                    fxhl->kbdIdleOff.store(false, std::memory_order_release);
                    CockpitBridge::NotifyKeyboardWake();
                }
            }
            fxhl->SetState(true);
            if (conf->lightsOn) {
                fxhl->ClearAndRefresh(true);
            }
            conf->Save();
            SyncIdleTimer(hwnd);
            UpdateTrayIconAndTooltip(false);
            PostJsonToUI(CockpitBridge::BuildFullStateJson());
        } else if (id == IDM_TRAY_CHECK_UPDATE) {
            g_pendingNavigateTab = "about";
            ShowMainWindow(hwnd);
            if (g_webview) {
                PostJsonToUI("{\"type\":\"navigate\",\"tab\":\"about\"}");
                g_pendingNavigateTab.clear();
                g_pendingUpdateCheck = false;
                AppUpdater::CheckForUpdatesAsync(PostUiJsonFromAnyThread, false);
            } else {
                g_pendingUpdateCheck = true;
            }
        } else if (id == IDM_TRAY_KOFI) {
            ShellExecuteW(nullptr, L"open", L"https://ko-fi.com/irvingngr", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == IDM_TRAY_EXIT) {
            g_exiting.store(true, std::memory_order_release);
            DestroyWindow(hwnd);
        } else if (id >= IDM_TRAY_PROF_BASE && id < IDM_TRAY_PROF_BASE + 20 && conf && eve) {
            size_t idx = id - IDM_TRAY_PROF_BASE;
            if (idx < conf->profiles.size()) {
                eve->SwitchActiveProfile(conf->profiles[idx], true);
                UpdateTrayIconAndTooltip(false);
                PostJsonToUI(CockpitBridge::BuildFullStateJson());
            }
        }
        return 0;
    }

    case WM_DESTROY:
        g_exiting.store(true, std::memory_order_release);
        TrayMenu::HideAll();
        KillTimer(hwnd, TIMER_TELEMETRY);
        KillTimer(hwnd, TIMER_EFFECTS);
        KillTimer(hwnd, TIMER_IDLE_CHECK);
        g_idleTimerPeriodMs = 0;
        KillTimer(hwnd, TIMER_TRAY_RETRY);
        KillTimer(hwnd, TIMER_DEVCHANGE_RESCAN);
        ReleaseAllPowerRequests();
        if (g_displayPowerNotify) {
            UnregisterPowerSettingNotification(g_displayPowerNotify);
            g_displayPowerNotify = nullptr;
        }
        if (g_wtsRegistered) {
            WTSUnRegisterSessionNotification(hwnd);
            g_wtsRegistered = false;
        }
        if (fxhl && fxhl->IsKeyboardIdleOff()) {
            fxhl->SetKeyboardIdleOff(false);
        }
        if (g_kbdHook) {
            UnhookWindowsHookEx(g_kbdHook);
            g_kbdHook = nullptr;
        }
        RemoveTrayIcon();
        if (g_webviewController) {
            g_webviewController->Close();
            g_webviewController.Reset();
        }
        g_webview.Reset();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static LONG WINAPI AlienCockpitCrashFilter(EXCEPTION_POINTERS* ep) {
    wchar_t appData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData)) && appData[0] != L'\0') {
        std::wstring dir = std::wstring(appData) + L"\\AlienCockpit";
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        std::wstring logPath = dir + L"\\crash.log";
        HANDLE hFile = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
            void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
            uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            uintptr_t rva = (reinterpret_cast<uintptr_t>(addr) >= base) ? (reinterpret_cast<uintptr_t>(addr) - base) : 0;
            char line[256]{};
            int n = snprintf(line, sizeof(line),
                "[%04u-%02u-%02u %02u:%02u:%02u] v%s crash: code=0x%08lX addr=%p rva=0x%llX\r\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                ALIENCOCKPIT_VERSION, static_cast<unsigned long>(code), addr,
                static_cast<unsigned long long>(rva));
            if (n > 0) {
                DWORD written = 0;
                WriteFile(hFile, line, static_cast<DWORD>(n), &written, nullptr);
            }
            CloseHandle(hFile);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    hInst = hInstance;
    SetUnhandledExceptionFilter(AlienCockpitCrashFilter);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::wstring exeDir = GetExeDirectory();
    if (!exeDir.empty()) {
        SetCurrentDirectoryW(exeDir.c_str());
    }
    AppUpdater::CleanupResidualFiles();

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_wmShowMainWindow = RegisterWindowMessageW(L"AlienCockpit_ShowMainWindow");

    bool isRelaunch = (lpCmdLine && wcsstr(lpCmdLine, L"--relaunch") != nullptr);
    bool noElevate = (lpCmdLine && wcsstr(lpCmdLine, L"--no-elevate") != nullptr);
    bool startMin = (lpCmdLine && wcsstr(lpCmdLine, L"--minimized") != nullptr);

    g_hMutex = CreateMutexW(nullptr, TRUE, L"Local\\AlienCockpitSingleInstance");
    DWORD mutexErr = GetLastError();
    if (mutexErr == ERROR_ALREADY_EXISTS && isRelaunch) {
        for (int retry = 0; retry < 30; ++retry) {
            if (g_hMutex) {
                CloseHandle(g_hMutex);
                g_hMutex = nullptr;
            }
            Sleep(100);
            g_hMutex = CreateMutexW(nullptr, TRUE, L"Local\\AlienCockpitSingleInstance");
            mutexErr = GetLastError();
            if (mutexErr != ERROR_ALREADY_EXISTS) break;
        }
    }
    if (mutexErr == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"AlienCockpitWindowClass", nullptr);
        for (int retry = 0; !existing && retry < 25; ++retry) {
            Sleep(100);
            existing = FindWindowW(L"AlienCockpitWindowClass", nullptr);
        }
        if (existing) {
            DWORD targetPid = 0;
            GetWindowThreadProcessId(existing, &targetPid);
            if (targetPid) {
                AllowSetForegroundWindow(targetPid);
            }
            if (g_wmShowMainWindow) {
                PostMessageW(existing, g_wmShowMainWindow, 0, 0);
            }
        }
        if (g_hMutex) {
            CloseHandle(g_hMutex);
            g_hMutex = nullptr;
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // Initialize AlienFX & AlienFan backend
    conf = new ConfigHandler();
    conf->Load();

    if (conf->alwaysAdmin && !IsUserAnAdmin() && !noElevate) {
        if (RelaunchAsAdmin(nullptr, startMin)) {
            delete conf;
            conf = nullptr;
            CoUninitialize();
            return 0;
        }
    }

    if (isRelaunch && IsUserAnAdmin() && conf->startWindows && conf->alwaysAdmin && StartupManager::IsStartupEnabled()) {
        StartupManager::SetStartupEnabled(true, conf->startMinimized != 0, true);
    }

    mon = new MonHelper();
    fxhl = new FXHelper();
    eve = new EventHandler();
    if (conf->fanControl && mon) {
        eve->ToggleFans();
    }
    conf->afx_dev.AlienFXEnumDevices(mon ? mon->acpi : nullptr);
    EnsureDefaultDeviceMappings();
    EnsureDefaultAuroraProfile();
    const bool willRunStartupIntro = (conf->startupIntro && conf->lightsOn);
    if (willRunStartupIntro) {
        fxhl->deferV5Refresh = true;
        fxhl->softwareOverrideActive.store(true, std::memory_order_release);
    }
    fxhl->Start();
    eve->StartProfiles();

    g_telemetryStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_telemetryWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_telemetryBatteryWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_telemetryThread = CreateThread(nullptr, 0, TelemetryWorkerProc, nullptr, 0, nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_ALIENCOCKPIT), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_ALIENCOCKPIT), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(5, 7, 13));
    wc.lpszClassName = L"AlienCockpitWindowClass";
    RegisterClassExW(&wc);

    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    UINT sysDpi = GetDpiForSystem();
    if (!sysDpi) sysDpi = 96;
    int waW = wa.right - wa.left;
    int waH = wa.bottom - wa.top;
    int winW = MulDiv(1400, sysDpi, 96);
    int winH = MulDiv(880, sysDpi, 96);
    if (winW > waW - 24) winW = waW - 24;
    if (winH > waH - 24) winH = waH - 24;
    int winX = wa.left + (waW - winW) / 2;
    int winY = wa.top + (waH - winH) / 2;

    HWND hwnd = CreateWindowExW(
        0,
        L"AlienCockpitWindowClass",
        L"AlienCockpit",
        WS_OVERLAPPEDWINDOW,
        winX, winY, winW, winH,
        nullptr, nullptr, hInstance, nullptr);

    mDlg = hwnd;

    if (g_wmTaskbarCreated) {
        ChangeWindowMessageFilterEx(hwnd, g_wmTaskbarCreated, MSGFLT_ALLOW, nullptr);
    }
    if (g_wmShowMainWindow) {
        ChangeWindowMessageFilterEx(hwnd, g_wmShowMainWindow, MSGFLT_ALLOW, nullptr);
    }

    // Enable Windows 11 Immersive Dark Mode, Rounded Corners & Seamless Border
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    DWORD cornerPref = 2 /* DWMWCP_ROUND */;
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
    MARGINS margins = { 0, 0, 1, 0 };
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    TrayMenu::Init(hInstance);
    InitTrayIcon(hwnd);
    SetTimer(hwnd, TIMER_TELEMETRY, 1500, nullptr);
    SetTimer(hwnd, TIMER_EFFECTS, 33, nullptr);
    g_displayPowerNotify = RegisterPowerSettingNotification(hwnd, &kGuidSessionDisplayStatus, DEVICE_NOTIFY_WINDOW_HANDLE);
    g_wtsRegistered = (WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION) != FALSE);
    g_screenIdleArmMs = g_kbdIdleArmMs = GetTickCount64();
    SyncScreenPowerRequests();
    SyncIdleTimer(hwnd);
    fxhl->deferV5Refresh = false;
    if (conf->startupIntro && conf->lightsOn && conf->stateOn) {
        CockpitBridge::TriggerStartupIntro();
    } else if (willRunStartupIntro) {
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        if (conf->lightsOn && conf->stateOn) {
            fxhl->ClearAndRefresh(true);
        }
    }
    g_kbdHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, hInst, 0);

    if (!startMin) {
        ShowWindow(hwnd, nCmdShow ? nCmdShow : SW_SHOWNORMAL);
        UpdateWindow(hwnd);
        SetForegroundWindow(hwnd);
        InitWebView(hwnd);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_exiting.store(true, std::memory_order_release);
    TrayMenu::Shutdown();
    if (g_kbdHook) {
        UnhookWindowsHookEx(g_kbdHook);
        g_kbdHook = nullptr;
    }

    if (g_telemetryStopEvent) {
        SetEvent(g_telemetryStopEvent);
    }
    if (g_telemetryThread) {
        WaitForSingleObject(g_telemetryThread, 2000);
        CloseHandle(g_telemetryThread);
        g_telemetryThread = nullptr;
    }
    PerformanceMonitor::Shutdown();
    if (g_telemetryStopEvent) { CloseHandle(g_telemetryStopEvent); g_telemetryStopEvent = nullptr; }
    if (g_telemetryWakeEvent) { CloseHandle(g_telemetryWakeEvent); g_telemetryWakeEvent = nullptr; }
    if (g_telemetryBatteryWakeEvent) { CloseHandle(g_telemetryBatteryWakeEvent); g_telemetryBatteryWakeEvent = nullptr; }

    if (g_webviewController) {
        g_webviewController->Close();
        g_webviewController.Reset();
    }
    g_webview.Reset();

    // Graceful shutdown
    if (eve) {
        eve->StopProfiles();
        delete eve;
        eve = nullptr;
    }
    if (fxhl) {
        fxhl->Stop();
        delete fxhl;
        fxhl = nullptr;
    }
    if (mon) {
        delete mon;
        mon = nullptr;
    }
    if (conf) {
        conf->Save();
        delete conf;
        conf = nullptr;
    }

    CoUninitialize();
    if (g_hMutex) {
        CloseHandle(g_hMutex);
        g_hMutex = nullptr;
    }
    return static_cast<int>(msg.wParam);
}
