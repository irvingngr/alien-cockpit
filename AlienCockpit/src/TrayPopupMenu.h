#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <windows.h>
#include "BatteryMonitor.h"

namespace TrayMenu {

struct ProfileChoice {
    size_t index = 0;
    std::wstring name;
    bool active = false;
};

struct TraySnapshot {
    int cpuUtilPct = 0;
    int gpuUtilPct = 0;
    int memPct = 0;
    int cpuTempC = -1;
    int gpuTempC = -1;
    int cpuFanRpm = -1;

    bool lightsOn = true;
    bool lightsDimmed = false;
    bool lightsEffectiveOn = true;

    bool autoScreenOff = false;
    int  autoScreenOffSec = 300;
    bool autoKbdOff = false;
    int  autoKbdOffSec = 60;

    std::string activePerfProfile = "balanced"; // quiet, balanced, performance, overdrive, custom
    std::wstring activeProfileName;
    std::vector<ProfileChoice> profiles;
    std::vector<BatteryDeviceInfo> batteries;
    std::wstring appVersion = L"v1.0.27";
};

using SnapshotProvider = std::function<TraySnapshot()>;
using ActionCallback = std::function<void(const std::string& action)>;

void Init(HINSTANCE hInst);
void Shutdown();

// Shows the custom dark glass Fluent right-click popup menu near anchorPt.
void ShowContextMenu(HWND ownerHwnd, POINT anchorPt, SnapshotProvider provider, ActionCallback onAction);

// Call on tray WM_MOUSEMOVE to display the custom dark glass Hover HUD Card.
void NotifyTrayHover(HWND ownerHwnd, UINT trayIconId, SnapshotProvider provider);

// Immediately dismisses any open context menu, submenu, or hover HUD card.
void HideAll();

// Dismisses only the hover HUD card (e.g. before opening the main window or context menu).
void HideHoverCard();

bool IsContextMenuOpen();

} // namespace TrayMenu
