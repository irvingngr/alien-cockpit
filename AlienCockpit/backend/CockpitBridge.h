#pragma once
#include <string>
#include <vector>
#include "SimpleJson.h"
#include "BatteryMonitor.h"
#include "PerformanceMonitor.h"

class CockpitBridge {
public:
    static std::string HandleMessage(const std::string& jsonMessage);
    static void RefreshTelemetryCache(bool scanBatteries);
    static std::vector<BatteryDeviceInfo> GetCachedBatteries();
    static PerformanceSnapshot GetCachedPerformance();
    static std::string GetActivePerfProfile();
    static std::string BuildTelemetryJson();
    static std::string BuildFullStateJson();
    static void StepAnimatedEffects();
    static void TriggerStartupIntro(int styleOverride = -1);
    static void NotifyKeyPress(unsigned long vkCode);
    static void NotifyKeyboardWake();
    static void StartKeyboardIdleFadeOut(DWORD durationMs = 1200);
    static void StartKeyboardIdleFadeIn(DWORD durationMs = 350);
    static void CancelKeyboardIdleFade(bool restoreImmediately);
    static bool IsWavesModeActive();
};
