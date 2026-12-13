#include "CockpitBridge.h"
#include "alienfx-gui.h"
#include "FXHelper.h"
#include "EventHandler.h"
#include "SysMonHelper.h"
#include "BatteryMonitor.h"
#include "PerformanceMonitor.h"
#include "StartupManager.h"
#include "MonHelper.h"
#include "ConfigFan.h"
#include <winsvc.h>
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#pragma comment(lib, "advapi32.lib")

extern ConfigHandler* conf;
extern FXHelper* fxhl;
extern EventHandler* eve;
extern MonHelper* mon;
extern ConfigFan* fan_conf;

constexpr byte EFFECT_SUMMER        = 7;
constexpr byte EFFECT_REAR_SCANNER  = 8;
constexpr byte EFFECT_REAR_COMET    = 9;
constexpr byte EFFECT_REAR_CONVERGE = 10;
constexpr byte EFFECT_REAR_BREATH   = 11;
constexpr byte EFFECT_REAR_MORPH    = 12;
constexpr byte EFFECT_REAR_AURORA   = 13;

static unsigned g_prePresetProfileId = 0;
static std::string g_activePresetName;

static bool g_probeActive = false;
static bool g_introActive = false;
static bool g_introWaitReady = false;
static int g_activeIntroStyle = 0;
static ULONGLONG g_introStartMs = 0;
static bool g_lowBattPreviewActive = false;
static ULONGLONG g_lowBattPreviewStartMs = 0;
static ULONGLONG g_rearAnimEpochMs = 0;

struct WaterDrop {
    double x;
    double y;
    ULONGLONG startMs;
};
static std::vector<WaterDrop> g_waterDrops;
static std::mutex g_dropMutex;
static DWORD g_lastDropVk = 0;
static ULONGLONG g_lastDropTick = 0;

static std::mutex g_telemetryMutex;
static std::vector<BatteryDeviceInfo> g_cachedBatteries;
static bool g_hasBatteryCache = false;
static PerformanceSnapshot g_cachedPerformance;
static std::string g_cachedPerfProfile = "balanced";
static std::string g_cachedTelemetryJson;

struct CrossfadeState {
    bool active = false;
    ULONGLONG startMs = 0;
    DWORD durationMs = 700;
    std::unordered_map<DWORD, AlienFX_SDK::Afx_action> prevColors;
};
static std::unordered_map<DWORD, AlienFX_SDK::Afx_action> g_lastSentRgb;
static CrossfadeState g_crossfade;
static bool g_forceFullSoftwareFrame = true;

enum class KbdFadeMode { Awake, FadingOut, Off, FadingIn };
struct KbdIdleFadeState {
    KbdFadeMode mode = KbdFadeMode::Awake;
    ULONGLONG startMs = 0;
    DWORD durationMs = 1200;
    double startLevel = 1.0;
    double currentLevel = 1.0;
    bool forceNextFrame = false;
    ULONGLONG lastLegacyStepMs = 0;
    std::unordered_map<WORD, int> lastHwQuantStep;
    std::unordered_map<WORD, ULONGLONG> lastHwStepMs;
};
static KbdIdleFadeState g_kbdFade;

static bool UsesHwBrightnessFade(const AlienFX_SDK::Afx_device& dev) {
    return dev.dev && (dev.dev->version == AlienFX_SDK::API_V8 ||
        (conf && conf->activeProfile && !conf->activeProfile->effects[dev.devID].empty()));
}

static std::string SanitizeAlnum10(const std::string& raw) {
    std::string out;
    out.reserve(10);
    for (unsigned char ch : raw) {
        if (std::isalnum(ch)) {
            out.push_back(static_cast<char>(ch));
            if (out.size() >= 10) break;
        }
    }
    return out;
}

static std::string TrimWhitespace(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

static void SeedLastSentRgbIfEmpty() {
    if (!g_lastSentRgb.empty() || !conf || !conf->activeProfile) return;
    conf->modifyProfile.lockRead();
    for (const auto& ls : conf->activeProfile->lightsets) {
        if (ls.color.empty()) continue;
        AlienFX_SDK::Afx_group* grp = conf->afx_dev.GetGroupById(ls.group);
        if (!grp) continue;
        for (const auto& gl : grp->lights) {
            AlienFX_SDK::Afx_action act = ls.color[0];
            act.type = AlienFX_SDK::AlienFX_A_Color;
            g_lastSentRgb[gl.lgh] = act;
        }
    }
    conf->modifyProfile.unlockRead();
}

static void BeginCrossfade(DWORD durationMs = 700) {
    SeedLastSentRgbIfEmpty();
    g_crossfade.prevColors = g_lastSentRgb;
    g_crossfade.startMs = GetTickCount64();
    g_crossfade.durationMs = durationMs;
    g_crossfade.active = true;
}

static std::string ColorToHex(byte r, byte g, byte b) {
    char buf[16];
    snprintf(buf, sizeof(buf), "#%02x%02x%02x", r, g, b);
    return buf;
}

static void HexToRgb(const std::string& hex, byte& r, byte& g, byte& b) {
    std::string h = hex;
    if (!h.empty() && h[0] == '#') h = h.substr(1);
    if (h.size() >= 6) {
        unsigned int val = static_cast<unsigned int>(std::strtoul(h.substr(0, 6).c_str(), nullptr, 16));
        r = static_cast<byte>((val >> 16) & 0xFF);
        g = static_cast<byte>((val >> 8) & 0xFF);
        b = static_cast<byte>(val & 0xFF);
    }
}

static byte EffectNameToType(const std::string& eff) {
    if (eff == "breathing") return AlienFX_SDK::AlienFX_A_Breathing;
    if (eff == "pulse") return AlienFX_SDK::AlienFX_A_Pulse;
    if (eff == "morph") return AlienFX_SDK::AlienFX_A_Morph;
    if (eff == "spectrum") return AlienFX_SDK::AlienFX_A_Spectrum;
    if (eff == "rainbow" || eff == "wave" || eff == "aurora") return AlienFX_SDK::AlienFX_A_Rainbow;
    if (eff == "waves" || eff == "summer") return EFFECT_SUMMER;
    if (eff == "scanner") return EFFECT_REAR_SCANNER;
    if (eff == "comet") return EFFECT_REAR_COMET;
    if (eff == "converge") return EFFECT_REAR_CONVERGE;
    if (eff == "syncbreath") return EFFECT_REAR_BREATH;
    if (eff == "syncmorph") return EFFECT_REAR_MORPH;
    if (eff == "aurora_bar") return EFFECT_REAR_AURORA;
    return AlienFX_SDK::AlienFX_A_Color;
}

static std::string EffectTypeToName(byte t, size_t colorCount = 1) {
    switch (t) {
    case AlienFX_SDK::AlienFX_A_Breathing: return "breathing";
    case AlienFX_SDK::AlienFX_A_Pulse: return "pulse";
    case AlienFX_SDK::AlienFX_A_Morph: return "morph";
    case AlienFX_SDK::AlienFX_A_Spectrum: return "spectrum";
    case AlienFX_SDK::AlienFX_A_Rainbow: return (colorCount >= 3) ? "aurora" : "wave";
    case EFFECT_SUMMER: return "waves";
    case EFFECT_REAR_SCANNER: return "scanner";
    case EFFECT_REAR_COMET: return "comet";
    case EFFECT_REAR_CONVERGE: return "converge";
    case EFFECT_REAR_BREATH: return "syncbreath";
    case EFFECT_REAR_MORPH: return "syncmorph";
    case EFFECT_REAR_AURORA: return "aurora_bar";
    default: return "static";
    }
}

static int GetLiveCpuPercent() {
    static ULONGLONG prevIdle = 0, prevKernel = 0, prevUser = 0;
    static int lastPct = 0;
    FILETIME ftIdle{}, ftKernel{}, ftUser{};
    if (!GetSystemTimes(&ftIdle, &ftKernel, &ftUser)) return lastPct;
    auto toU64 = [](const FILETIME& ft) -> ULONGLONG {
        return (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    };
    ULONGLONG idle = toU64(ftIdle), kernel = toU64(ftKernel), user = toU64(ftUser);
    if (prevKernel != 0 || prevUser != 0) {
        ULONGLONG dIdle = idle - prevIdle;
        ULONGLONG dTotal = (kernel - prevKernel) + (user - prevUser);
        if (dTotal > 0 && dTotal >= dIdle) {
            lastPct = static_cast<int>(((dTotal - dIdle) * 100) / dTotal);
            if (lastPct < 0) lastPct = 0;
            if (lastPct > 100) lastPct = 100;
        }
    }
    prevIdle = idle; prevKernel = kernel; prevUser = user;
    return lastPct;
}

void CockpitBridge::RefreshTelemetryCache(bool scanBatteries) {
    SimpleJson::Value root = SimpleJson::Value::Object();
    root["type"] = "telemetry";

    int cpuPct = GetLiveCpuPercent();
    int sysBatt = -1;
    bool acOnline = true;
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        if (sps.BatteryFlag != 128 && sps.BatteryLifePercent <= 100) {
            sysBatt = static_cast<int>(sps.BatteryLifePercent);
        }
        acOnline = (sps.ACLineStatus == 1);
    }

    bool acpiReady = (mon != nullptr && mon->acpi != nullptr && mon->acpi->isSupported);
    std::map<WORD, short> senSnap, maxSnap;
    std::vector<std::pair<byte, std::pair<WORD, byte>>> fanSnap;
    if (acpiReady) {
        mon->GetSensorData(true);
        mon->GetTelemetrySnapshot(senSnap, maxSnap, fanSnap);
    } else if (mon) {
        mon->GetTelemetrySnapshot(senSnap, maxSnap, fanSnap);
    }

    std::vector<std::pair<WORD, std::string>> sensorNamePairs;
    std::vector<std::pair<BYTE, BYTE>> fanTypePairs;
    if (mon && mon->acpi) {
        for (const auto& asen : mon->acpi->sensors) {
            std::string nm = (fan_conf && fan_conf->sensors.count(asen.sid) && !fan_conf->sensors[asen.sid].empty())
                ? fan_conf->sensors[asen.sid]
                : asen.name;
            sensorNamePairs.push_back({ asen.sid, nm });
        }
        for (size_t fi = 0; fi < mon->acpi->fans.size(); ++fi) {
            fanTypePairs.push_back({ static_cast<BYTE>(fi), mon->acpi->fans[fi].type });
        }
    }

    PerformanceSnapshot perf = PerformanceMonitor::Sample(
        cpuPct, senSnap, fanSnap, sensorNamePairs, fanTypePairs);

    if (mon) {
        mon->UpdateExternalTemps(perf.cpuTempC, perf.cpuTempSource == "LHM", perf.gpuTempC, perf.diskTempC);
    }

    auto safeD = [](double v, double def = 0.0) -> double {
        return std::isfinite(v) ? v : def;
    };

    int liveTemp = 0;
    if (perf.cpuTempC > 0) {
        liveTemp = perf.cpuTempC;
    } else if (perf.gpuTempC > 0) {
        liveTemp = perf.gpuTempC;
    } else {
        for (const auto& kv : senSnap) {
            if (kv.second > liveTemp && kv.second < 130) {
                liveTemp = static_cast<int>(kv.second);
            }
        }
    }
    if (liveTemp == 0 && fxhl && fxhl->eData.Temp > 0) {
        liveTemp = static_cast<int>(fxhl->eData.Temp);
    }

    SimpleJson::Value sys = SimpleJson::Value::Object();
    sys["cpu"] = cpuPct;
    sys["ram"] = perf.memPct;
    sys["gpu"] = perf.gpuUtilPct;
    sys["hdd"] = perf.diskActivePct;
    sys["net"] = fxhl ? static_cast<int>(fxhl->eData.NET) : 0;
    sys["temp"] = liveTemp;
    sys["batt"] = sysBatt;
    sys["ac"] = acOnline;
    root["system"] = sys;

    std::vector<BatteryDeviceInfo> battsList;
    if (scanBatteries) {
        battsList = BatteryMonitor::GetAllBatteries();
        std::lock_guard<std::mutex> lock(g_telemetryMutex);
        g_cachedBatteries = battsList;
        g_hasBatteryCache = true;
    } else {
        std::lock_guard<std::mutex> lock(g_telemetryMutex);
        battsList = g_cachedBatteries;
    }

    // Batteries & Low-Battery Mouse Red Alert (<= 15%)
    bool mouseLowBattAlert = false;
    SimpleJson::Value batts = SimpleJson::Value::Array();
    for (const auto& b : battsList) {
        bool isLowMouse = (b.type == "mouse" && b.percentage >= 0 && b.percentage <= 15 && !b.charging);
        if (isLowMouse) mouseLowBattAlert = true;
        SimpleJson::Value bo = SimpleJson::Value::Object();
        bo["id"] = b.id;
        bo["name"] = b.name;
        bo["type"] = b.type;
        bo["percentage"] = b.percentage;
        bo["charging"] = b.charging;
        bo["acOnline"] = b.acOnline;
        bo["lifeSeconds"] = b.lifeSeconds;
        bo["lowBattAlert"] = isLowMouse;
        batts.push(bo);
    }
    root["batteries"] = batts;
    if (fxhl && !g_probeActive && conf && conf->lightsOn && conf->stateOn) {
        fxhl->ApplyMouseLowBatteryRed(mouseLowBattAlert);
    }

    // Fans & Sensors
    SimpleJson::Value fanData = SimpleJson::Value::Object();
    fanData["available"] = (acpiReady && (mon->fansize > 0 || mon->sensorSize > 0 || mon->powerSize > 0));
    fanData["isAdmin"] = (IsUserAnAdmin() != FALSE);
    bool hasActiveCurve = false;
    if (fan_conf && fan_conf->lastProf) {
        for (const auto& fkv : fan_conf->lastProf->fanControls) {
            for (const auto& skv : fkv.second) {
                if (skv.second.active) {
                    hasActiveCurve = true;
                    break;
                }
            }
            if (hasActiveCurve) break;
        }
    }

    byte curBiosCode = mon ? mon->GetCurrentBiosCode() : 0;
    std::string activePerfProfile = fan_conf ? fan_conf->activePerfProfile : "balanced";
    if (mon && acpiReady) {
        if (mon->fullSpeedManual || curBiosCode == 0xAB) {
            activePerfProfile = "overdrive";
        } else if (curBiosCode == 0x00 && hasActiveCurve && activePerfProfile != "custom") {
            activePerfProfile = "custom";
        }
    }

    if (mon) {
        int uiPowerMode = (mon->fullSpeedManual || (mon->powerSize > 0 && mon->powerMode >= mon->powerSize))
            ? 3
            : static_cast<int>(mon->powerMode);
        fanData["powerMode"] = uiPowerMode;
        fanData["fanAuto"] = (uiPowerMode == 0 && !mon->fullSpeedManual && hasActiveCurve);
        fanData["perfProfile"] = activePerfProfile;
        fanData["biosCode"] = static_cast<int>(curBiosCode);
        fanData["biosName"] = MonHelper::GetBiosPowerModeName(curBiosCode);
        SimpleJson::Value sensors = SimpleJson::Value::Array();
        WORD cpuSid = mon->GetCpuSensorSid();
        WORD gpuSid = mon->GetGpuSensorSid();
        bool addedCpu = false;
        bool addedGpu = false;
        for (const auto& kv : senSnap) {
            int displayTemp = static_cast<int>(kv.second);
            std::string sname;
            if (fan_conf && fan_conf->sensors.count(kv.first)) {
                sname = fan_conf->sensors[kv.first];
            } else if (mon->acpi) {
                for (const auto& asen : mon->acpi->sensors) {
                    if (asen.sid == kv.first && !asen.name.empty()) { sname = asen.name; break; }
                }
            }
            if (sname.empty()) sname = "Sensor " + std::to_string(kv.first);

            if (cpuSid != 0 && kv.first == cpuSid) {
                addedCpu = true;
                if (perf.cpuTempC > 0) {
                    displayTemp = perf.cpuTempC;
                    sname = (perf.cpuTempSource == "LHM") ? "CPU Package (LHM)"
                          : (perf.cpuTempSource == "ESIF" || perf.cpuTempSource == "ACPI") ? ("CPU (" + perf.cpuTempSource + ")")
                          : "CPU (BIOS / PECI)";
                }
            } else if (gpuSid != 0 && kv.first == gpuSid) {
                addedGpu = true;
                if (perf.gpuTempC > 0) {
                    displayTemp = perf.gpuTempC;
                    sname = (perf.gpuTempSource == "NVML") ? "GPU Core (NVML)"
                          : (perf.gpuTempSource == "LHM") ? "GPU Core (LHM)"
                          : "GPU (BIOS)";
                }
            }

            if (displayTemp <= 0 || displayTemp >= 130) continue;

            int maxVal = maxSnap.count(kv.first) ? static_cast<int>(maxSnap[kv.first]) : displayTemp;
            if (maxVal < displayTemp || maxVal >= 130) maxVal = displayTemp;

            SimpleJson::Value s = SimpleJson::Value::Object();
            s["id"] = static_cast<int>(kv.first);
            s["name"] = sname;
            s["temp"] = displayTemp;
            s["maxTemp"] = maxVal;
            sensors.push(s);
        }
        if (!addedCpu && perf.cpuTempC > 0) {
            SimpleJson::Value s = SimpleJson::Value::Object();
            s["id"] = static_cast<int>(MAKEWORD(0x01, 1));
            s["name"] = perf.cpuTempSource.empty() ? "CPU" : ("CPU (" + perf.cpuTempSource + ")");
            s["temp"] = perf.cpuTempC;
            s["maxTemp"] = perf.cpuTempC;
            sensors.push(s);
        }
        if (!addedGpu && perf.gpuTempC > 0) {
            SimpleJson::Value s = SimpleJson::Value::Object();
            s["id"] = static_cast<int>(MAKEWORD(0x06, 1));
            s["name"] = perf.gpuTempSource.empty() ? "GPU Core" : ("GPU Core (" + perf.gpuTempSource + ")");
            s["temp"] = perf.gpuTempC;
            s["maxTemp"] = perf.gpuTempC;
            sensors.push(s);
        }
        if (perf.diskTempC > 0) {
            SimpleJson::Value s = SimpleJson::Value::Object();
            s["id"] = static_cast<int>(MAKEWORD(0x00, 2));
            s["name"] = perf.diskTempSource.empty() ? "NVMe / SSD" : ("NVMe / SSD (" + perf.diskTempSource + ")");
            s["temp"] = perf.diskTempC;
            s["maxTemp"] = perf.diskTempC;
            sensors.push(s);
        }
        fanData["sensors"] = sensors;

        SimpleJson::Value fans = SimpleJson::Value::Array();
        for (const auto& fentry : fanSnap) {
            SimpleJson::Value f = SimpleJson::Value::Object();
            f["id"] = static_cast<int>(fentry.first);
            f["rpm"] = static_cast<int>(fentry.second.first);
            f["percent"] = static_cast<int>(fentry.second.second);
            fans.push(f);
        }
        fanData["fans"] = fans;
    }
    root["thermals"] = fanData;

    // Performance | System (AWCC-style telemetry & tuning state)
    SimpleJson::Value perfJson = SimpleJson::Value::Object();
    perfJson["available"] = acpiReady;
    perfJson["isAdmin"] = (IsUserAnAdmin() != FALSE);
    perfJson["acOnline"] = acOnline;
    perfJson["profile"] = activePerfProfile;
    perfJson["biosCode"] = static_cast<int>(curBiosCode);
    perfJson["biosName"] = MonHelper::GetBiosPowerModeName(curBiosCode);
    perfJson["gmodeSupported"] = (acpiReady && mon->acpi->isGmode);
    perfJson["fanAuto"] = (mon && mon->powerMode == 0 && !mon->fullSpeedManual && hasActiveCurve);

    SimpleJson::Value biosModes = SimpleJson::Value::Array();
    if (acpiReady && mon->acpi) {
        for (size_t i = 0; i < mon->acpi->powers.size(); ++i) {
            byte code = mon->acpi->powers[i];
            SimpleJson::Value bm = SimpleJson::Value::Object();
            bm["index"] = static_cast<int>(i);
            bm["code"] = static_cast<int>(code);
            char hbuf[16]{};
            snprintf(hbuf, sizeof(hbuf), "0x%02X", code);
            bm["hex"] = std::string(hbuf);
            bm["name"] = MonHelper::GetBiosPowerModeName(code);
            bm["active"] = (!mon->fullSpeedManual && mon->powerMode == i);
            biosModes.push(bm);
        }
        if (mon->acpi->isGmode) {
            SimpleJson::Value bm = SimpleJson::Value::Object();
            bm["index"] = static_cast<int>(mon->acpi->powers.size());
            bm["code"] = 0xAB;
            bm["hex"] = "0xAB";
            bm["name"] = "Overdrive (G-Mode)";
            bm["active"] = (mon->fullSpeedManual || mon->powerMode >= mon->powerSize);
            biosModes.push(bm);
        }
    }
    perfJson["biosModes"] = biosModes;

    DWORD acBoost = 2, dcBoost = 2, acMaxPct = 100, dcMaxPct = 100;
    if (mon) {
        mon->ReadCpuSettings(acBoost, dcBoost, acMaxPct, dcMaxPct);
    }

    bool tccSupported = (acpiReady && mon->acpi->isTcc && mon->acpi->maxTCC > 50 && mon->acpi->maxOffset > 0);
    int tccMax = tccSupported ? static_cast<int>(mon->acpi->maxTCC) : 100;
    int tccMin = tccSupported ? std::max<int>(50, tccMax - static_cast<int>(mon->acpi->maxOffset)) : 85;
    int tccCur = tccSupported ? mon->acpi->GetTCC() : -1;
    if (tccCur < tccMin || tccCur > tccMax) {
        tccCur = (fan_conf && fan_conf->lastProf && fan_conf->lastProf->currentTCC >= tccMin && fan_conf->lastProf->currentTCC <= tccMax)
            ? static_cast<int>(fan_conf->lastProf->currentTCC)
            : tccMax;
    }

    SimpleJson::Value cpuJ = SimpleJson::Value::Object();
    cpuJ["name"] = perf.cpuName;
    cpuJ["cores"] = perf.cpuLogicalCores;
    cpuJ["util"] = perf.cpuUtilPct;
    cpuJ["baseGhz"] = safeD(perf.cpuBaseGhz);
    cpuJ["currentGhz"] = safeD(perf.cpuCurrentGhz);
    cpuJ["powerW"] = safeD(perf.cpuPowerW, -1.0);
    cpuJ["voltageV"] = safeD(perf.cpuVoltageV, -1.0);
    cpuJ["temp"] = perf.cpuTempC;
    cpuJ["tempSource"] = perf.cpuTempSource;
    cpuJ["fanRpm"] = perf.cpuFanRpm;
    cpuJ["boostAc"] = static_cast<int>(acBoost);
    cpuJ["boostDc"] = static_cast<int>(dcBoost);
    cpuJ["maxAc"] = static_cast<int>(acMaxPct);
    cpuJ["maxDc"] = static_cast<int>(dcMaxPct);
    cpuJ["tccSupported"] = tccSupported;
    cpuJ["tccCurrent"] = tccCur;
    cpuJ["tccMin"] = tccMin;
    cpuJ["tccMax"] = tccMax;
    perfJson["cpu"] = cpuJ;

    SimpleJson::Value gpuJ = SimpleJson::Value::Object();
    gpuJ["name"] = perf.gpuName;
    gpuJ["source"] = perf.gpuSource;
    gpuJ["util"] = perf.gpuUtilPct;
    gpuJ["temp"] = perf.gpuTempC;
    gpuJ["tempSource"] = perf.gpuTempSource;
    gpuJ["powerW"] = safeD(perf.gpuPowerW, -1.0);
    gpuJ["powerLimitW"] = safeD(perf.gpuPowerLimitW, -1.0);
    gpuJ["clockMhz"] = perf.gpuClockMhz;
    gpuJ["memClockMhz"] = perf.gpuMemClockMhz;
    gpuJ["vramUsedGb"] = safeD(perf.gpuVramUsedGb, -1.0);
    gpuJ["vramTotalGb"] = safeD(perf.gpuVramTotalGb, -1.0);
    gpuJ["fanRpm"] = perf.gpuFanRpm;
    perfJson["gpu"] = gpuJ;

    int xmpCur = (acpiReady && mon->acpi->isXMP) ? mon->acpi->GetXMP() : -1;
    bool xmpSupported = (acpiReady && mon->acpi->isXMP && xmpCur >= 0);
    SimpleJson::Value memJ = SimpleJson::Value::Object();
    memJ["totalGb"] = safeD(perf.memTotalGb);
    memJ["usedGb"] = safeD(perf.memUsedGb);
    memJ["availGb"] = safeD(perf.memAvailGb);
    memJ["cachedGb"] = safeD(perf.memCachedGb);
    memJ["wiredGb"] = safeD(perf.memWiredGb);
    memJ["commitGb"] = safeD(perf.memCommitGb);
    memJ["pct"] = perf.memPct;
    memJ["speedMhz"] = perf.memSpeedMhz;
    memJ["type"] = perf.memType;
    memJ["xmpSupported"] = xmpSupported;
    memJ["xmpWmiPresent"] = (acpiReady && mon->acpi->isXMP);
    memJ["xmpProfile"] = (xmpCur >= 0) ? xmpCur : (fan_conf && fan_conf->lastProf ? static_cast<int>(fan_conf->lastProf->memoryXMP) : 0);
    perfJson["memory"] = memJ;

    SimpleJson::Value diskJ = SimpleJson::Value::Object();
    diskJ["totalGb"] = safeD(perf.diskTotalGb);
    diskJ["usedGb"] = safeD(perf.diskUsedGb);
    diskJ["freeGb"] = safeD(perf.diskFreeGb);
    diskJ["usedPct"] = perf.diskUsedPct;
    diskJ["activePct"] = perf.diskActivePct;
    diskJ["responseMs"] = safeD(perf.diskResponseMs);
    diskJ["readKbps"] = safeD(perf.diskReadKbps);
    diskJ["writeKbps"] = safeD(perf.diskWriteKbps);
    diskJ["temp"] = perf.diskTempC;
    perfJson["disk"] = diskJ;

    root["performance"] = perfJson;

    std::string serialized = root.dump();
    std::lock_guard<std::mutex> lock(g_telemetryMutex);
    g_cachedPerformance = perf;
    g_cachedPerfProfile = activePerfProfile;
    g_cachedTelemetryJson = std::move(serialized);
}

std::vector<BatteryDeviceInfo> CockpitBridge::GetCachedBatteries() {
    std::lock_guard<std::mutex> lock(g_telemetryMutex);
    return g_cachedBatteries;
}

PerformanceSnapshot CockpitBridge::GetCachedPerformance() {
    std::lock_guard<std::mutex> lock(g_telemetryMutex);
    return g_cachedPerformance;
}

std::string CockpitBridge::GetActivePerfProfile() {
    std::lock_guard<std::mutex> lock(g_telemetryMutex);
    return g_cachedPerfProfile;
}

std::string CockpitBridge::BuildTelemetryJson() {
    {
        std::lock_guard<std::mutex> lock(g_telemetryMutex);
        if (!g_cachedTelemetryJson.empty()) {
            return g_cachedTelemetryJson;
        }
    }
    RefreshTelemetryCache(false);
    std::lock_guard<std::mutex> lock(g_telemetryMutex);
    return g_cachedTelemetryJson;
}

std::string CockpitBridge::BuildFullStateJson() {
    SimpleJson::Value root = SimpleJson::Value::Object();
    root["type"] = "state";

    if (!conf) return root.dump();

    // Settings
    SimpleJson::Value settings = SimpleJson::Value::Object();
    settings["lightsOn"] = (conf->lightsOn != 0);
    settings["dimmed"] = (conf->dimmed != 0);
    settings["brightness"] = static_cast<int>(conf->stateDimmed ? conf->dimmingPower : conf->fullPower);
    settings["gammaCorrection"] = (conf->gammaCorrection != 0);
    settings["enableProfSwitch"] = (conf->enableProfSwitch != 0);
    settings["enableEffects"] = (conf->enableEffects != 0);
    settings["fanControl"] = (conf->fanControl != 0);
    settings["offOnBattery"] = (conf->offOnBattery != 0);
    settings["dimmedBatt"] = (conf->dimmedBatt != 0);
    settings["startWindows"] = StartupManager::IsStartupEnabled();
    settings["startMinimized"] = (conf->startMinimized != 0);
    settings["alwaysAdmin"] = (conf->alwaysAdmin != 0);
    settings["startupIntro"] = (conf->startupIntro != 0);
    settings["introStyle"] = static_cast<int>(conf->introStyle);
    settings["introSpeed"] = static_cast<int>(conf->introSpeed);
    settings["introText"] = conf->introText;
    settings["wavesMode"] = (conf->wavesMode != 0);
    {
        char wHex[16]{};
        snprintf(wHex, sizeof(wHex), "#%02x%02x%02x",
            static_cast<unsigned>((conf->wavesColor >> 16) & 0xFF),
            static_cast<unsigned>((conf->wavesColor >> 8) & 0xFF),
            static_cast<unsigned>(conf->wavesColor & 0xFF));
        settings["wavesColor"] = std::string(wHex);
    }
    settings["wavesBrightness"] = static_cast<int>(conf->wavesBrightness);
    settings["touchpadAlwaysOn"] = (conf->touchpadAlwaysOn != 0);
    settings["touchpadTimeout"] = static_cast<int>(conf->touchpadTimeout);
    settings["lowBatteryAlert"] = (conf->lowBatteryAlert != 0);
    settings["copilotRemap"] = (conf->copilotRemap != 0);
    settings["copilotAppPath"] = conf->copilotAppPath;
    settings["copilotAppArgs"] = conf->copilotAppArgs;
    settings["autoScreenOff"] = (conf->autoScreenOff != 0);
    settings["autoScreenOffSec"] = static_cast<int>(conf->autoScreenOffSec);
    settings["autoKbdOff"] = (conf->autoKbdOff != 0);
    settings["autoKbdOffSec"] = static_cast<int>(conf->autoKbdOffSec);
    settings["isAdmin"] = (IsUserAnAdmin() != FALSE);
    {
        SimpleJson::Value favs = SimpleJson::Value::Array();
        const std::string& rawFav = conf->favoriteColors;
        size_t pos = 0;
        while (pos < rawFav.size()) {
            size_t comma = rawFav.find(',', pos);
            std::string tok = (comma == std::string::npos) ? rawFav.substr(pos) : rawFav.substr(pos, comma - pos);
            tok = TrimWhitespace(tok);
            if (!tok.empty()) favs.push(tok);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        settings["favorites"] = favs;
    }
    root["settings"] = settings;

    // Devices & Lights
    SimpleJson::Value devs = SimpleJson::Value::Array();
    for (const auto& dev : conf->afx_dev.fxdevs) {
        SimpleJson::Value d = SimpleJson::Value::Object();
        d["pid"] = static_cast<int>(dev.pid);
        d["vid"] = static_cast<int>(dev.vid);
        std::string dname = TrimWhitespace(dev.name);
        if (dname.empty()) {
            if (dev.vid == 0x187c) {
                dname = "Alienware Chassis / AW-ELC (Lid & Tron)";
            } else if (dev.vid == 0x0461 || (dev.dev && dev.dev->version == AlienFX_SDK::API_V7)) {
                dname = "Alienware Gaming Mouse";
            } else if (dev.vid == 0x0d62 || (dev.dev && dev.dev->version == AlienFX_SDK::API_V5)) {
                dname = "Alienware RGB Keyboard";
            } else {
                char pbuf[32];
                snprintf(pbuf, sizeof(pbuf), "AlienFX Device 0x%04X", dev.pid);
                dname = pbuf;
            }
        }
        d["name"] = dname;
        d["present"] = (dev.dev != nullptr);
        d["version"] = dev.dev ? dev.dev->version : -1;

        std::vector<AlienFX_SDK::Afx_light> sortedLights = dev.lights;
        std::sort(sortedLights.begin(), sortedLights.end(),
            [](const AlienFX_SDK::Afx_light& a, const AlienFX_SDK::Afx_light& b) {
                return a.lightid < b.lightid;
            });

        SimpleJson::Value lights = SimpleJson::Value::Array();
        for (const auto& l : sortedLights) {
            SimpleJson::Value lo = SimpleJson::Value::Object();
            lo["id"] = static_cast<int>(l.lightid);
            lo["name"] = l.name;
            lo["scancode"] = static_cast<int>(l.scancode);
            lo["flags"] = static_cast<int>(l.flags);
            lights.push(lo);
        }
        d["lights"] = lights;
        devs.push(d);
    }
    root["devices"] = devs;

    // Profiles
    root["activeProfileId"] = conf->activeProfile ? static_cast<int>(conf->activeProfile->id) : 0;
    root["activePreset"] = (conf->activeProfile && conf->activeProfile->id == 9999) ? g_activePresetName : std::string("");
    SimpleJson::Value profs = SimpleJson::Value::Array();
    for (const auto& p : conf->profiles) {
        SimpleJson::Value po = SimpleJson::Value::Object();
        po["id"] = static_cast<int>(p->id);
        po["name"] = p->name;
        po["isDefault"] = ((p->flags & PROF_DEFAULT) != 0);
        po["isPreset"] = (p->id == 9999);
        po["active"] = (conf->activeProfile && conf->activeProfile->id == p->id);
        po["triggerFlags"] = static_cast<int>(p->triggerFlags);

        SimpleJson::Value apps = SimpleJson::Value::Array();
        for (const auto& a : p->triggerapp) apps.push(a);
        po["triggerApps"] = apps;

        SimpleJson::Value lsets = SimpleJson::Value::Array();
        for (const auto& gs : p->lightsets) {
            SimpleJson::Value gso = SimpleJson::Value::Object();
            gso["group"] = gs.group;
            AlienFX_SDK::Afx_group* grp = conf->afx_dev.GetGroupById(gs.group);
            gso["name"] = grp ? grp->name : ("Zone " + std::to_string(gs.group));

            SimpleJson::Value glights = SimpleJson::Value::Array();
            if (grp) {
                for (const auto& gl : grp->lights) {
                    SimpleJson::Value glo = SimpleJson::Value::Object();
                    glo["did"] = static_cast<int>(gl.did);
                    glo["lid"] = static_cast<int>(gl.lid);
                    glights.push(glo);
                }
            }
            gso["lights"] = glights;

            int zb = std::clamp(static_cast<int>(gs.brightness), 5, 100);
            gso["brightness"] = zb;
            auto unscaleChan = [zb](byte v) -> byte {
                if (zb >= 100) return v;
                return static_cast<byte>(std::clamp(static_cast<int>(std::lround((v * 100.0) / zb)), 0, 255));
            };

            if (!gs.color.empty()) {
                if (gs.baseColor.br != 0) {
                    gso["color"] = ColorToHex(gs.baseColor.r, gs.baseColor.g, gs.baseColor.b);
                } else {
                    gso["color"] = ColorToHex(unscaleChan(gs.color[0].r), unscaleChan(gs.color[0].g), unscaleChan(gs.color[0].b));
                }
                gso["effect"] = EffectTypeToName(gs.color[0].type, gs.color.size());
                gso["speed"] = static_cast<int>(gs.color[0].tempo);
                if (gs.color.size() > 1)
                    gso["color2"] = ColorToHex(unscaleChan(gs.color[1].r), unscaleChan(gs.color[1].g), unscaleChan(gs.color[1].b));
                if (gs.color.size() > 2)
                    gso["color3"] = ColorToHex(unscaleChan(gs.color[2].r), unscaleChan(gs.color[2].g), unscaleChan(gs.color[2].b));
            } else {
                gso["color"] = "#00f0ff";
                gso["effect"] = "static";
                gso["speed"] = 50;
            }
            lsets.push(gso);
        }
        po["lightsets"] = lsets;
        profs.push(po);
    }
    root["profiles"] = profs;

    // Power Modes & Fan Curves
    SimpleJson::Value powerModes = SimpleJson::Value::Array();
    if (fan_conf) {
        for (const auto& kv : fan_conf->powers) {
            SimpleJson::Value pm = SimpleJson::Value::Object();
            pm["id"] = static_cast<int>(kv.first);
            pm["name"] = kv.second;
            powerModes.push(pm);
        }
    }
    root["powerModes"] = powerModes;

    SimpleJson::Value fanCurves = SimpleJson::Value::Array();
    if (fan_conf && fan_conf->lastProf) {
        WORD cpuSid = mon ? mon->GetCpuSensorSid() : 0;
        std::vector<SimpleJson::Value> activePrimary;
        std::vector<SimpleJson::Value> activeFan0Other;
        std::vector<SimpleJson::Value> activeOther;
        std::vector<SimpleJson::Value> inactiveCurves;
        for (const auto& fkv : fan_conf->lastProf->fanControls) {
            for (const auto& skv : fkv.second) {
                SimpleJson::Value fc = SimpleJson::Value::Object();
                fc["fanId"] = static_cast<int>(fkv.first);
                fc["sensorId"] = static_cast<int>(skv.first);
                fc["active"] = skv.second.active;
                SimpleJson::Value pts = SimpleJson::Value::Array();
                for (const auto& pt : skv.second.points) {
                    SimpleJson::Value pto = SimpleJson::Value::Object();
                    pto["temp"] = static_cast<int>(pt.temp);
                    pto["boost"] = static_cast<int>(pt.boost);
                    pts.push(pto);
                }
                fc["points"] = pts;
                if (skv.second.active && fkv.first == 0 && (cpuSid == 0 || skv.first == cpuSid)) {
                    activePrimary.push_back(fc);
                } else if (skv.second.active && fkv.first == 0) {
                    activeFan0Other.push_back(fc);
                } else if (skv.second.active) {
                    activeOther.push_back(fc);
                } else {
                    inactiveCurves.push_back(fc);
                }
            }
        }
        for (const auto& fc : activePrimary) fanCurves.push(fc);
        for (const auto& fc : activeFan0Other) fanCurves.push(fc);
        for (const auto& fc : activeOther) fanCurves.push(fc);
        for (const auto& fc : inactiveCurves) fanCurves.push(fc);
    }
    root["fanCurves"] = fanCurves;

    return root.dump();
}

std::string CockpitBridge::HandleMessage(const std::string& jsonMessage) {
    SimpleJson::Value msg = SimpleJson::parse(jsonMessage);
    std::string cmd = msg.get("cmd").asString();

    if (cmd == "getState") {
        return BuildFullStateJson();
    }
    if (cmd == "getTelemetry") {
        return BuildTelemetryJson();
    }

    if (cmd == "toggleLights" && conf && fxhl) {
        conf->lightsOn = msg.get("on").asBool(true) ? 1 : 0;
        if (!conf->lightsOn) {
            g_introActive = false;
            g_introWaitReady = false;
            fxhl->softwareOverrideActive.store(false, std::memory_order_release);
            CancelKeyboardIdleFade(false);
        } else if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(false);
        }
        fxhl->SetState(true);
        if (conf->lightsOn) {
            g_forceFullSoftwareFrame = true;
            fxhl->ClearAndRefresh(true);
        }
        conf->Save();
        return BuildFullStateJson();
    }

    if ((cmd == "toggleWaves" || cmd == "toggleSummer") && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        conf->wavesMode = msg.get("enabled").asBool(false) ? 1 : 0;
        if (msg.has("color")) {
            byte r = 0, g = 240, b = 255;
            HexToRgb(msg.get("color").asString("#00f0ff"), r, g, b);
            conf->wavesColor = (static_cast<DWORD>(r) << 16) | (static_cast<DWORD>(g) << 8) | static_cast<DWORD>(b);
        }
        if (msg.has("brightness")) {
            conf->wavesBrightness = static_cast<DWORD>(std::clamp(msg.get("brightness").asInt(100), 10, 100));
        }
        if (!conf->wavesMode) {
            std::lock_guard<std::mutex> lock(g_dropMutex);
            g_waterDrops.clear();
            BeginCrossfade(350);
            fxhl->deferV5Refresh = true;
            fxhl->ClearAndRefresh(true);
            fxhl->deferV5Refresh = false;
        }
        g_forceFullSoftwareFrame = true;
        CockpitBridge::StepAnimatedEffects();
        conf->Save();
        return BuildFullStateJson();
    }

    if (cmd == "setWavesOptions" && conf) {
        if (fxhl && (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading())) {
            CancelKeyboardIdleFade(true);
        }
        if (msg.has("color")) {
            byte r = 0, g = 240, b = 255;
            HexToRgb(msg.get("color").asString("#00f0ff"), r, g, b);
            conf->wavesColor = (static_cast<DWORD>(r) << 16) | (static_cast<DWORD>(g) << 8) | static_cast<DWORD>(b);
        }
        if (msg.has("brightness")) {
            conf->wavesBrightness = static_cast<DWORD>(std::clamp(msg.get("brightness").asInt(100), 10, 100));
        }
        g_forceFullSoftwareFrame = true;
        conf->Save();
        return BuildFullStateJson();
    }

    if (cmd == "setBrightness" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(false);
        }
        int val = msg.get("value").asInt(100);
        if (val < 0) val = 0;
        if (val > 255) val = 255;
        conf->fullPower = static_cast<DWORD>(val);
        conf->dimmingPower = static_cast<DWORD>(val);
        fxhl->SetState(true);
        conf->Save();
        return "{\"ok\":true}";
    }

    if (cmd == "applyZoneColor" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        g_probeActive = false;
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        if (!pid) {
            for (const auto& d : conf->afx_dev.fxdevs) {
                if (d.present) {
                    pid = d.pid;
                    break;
                }
            }
        }
        std::string hex1 = msg.get("color").asString("#00f0ff");
        std::string hex2 = msg.get("color2").asString("#7b2cbf");
        std::string eff = msg.get("effect").asString("static");
        byte speed = static_cast<byte>(msg.get("speed").asInt(50));
        int zBright = std::clamp(msg.get("zoneBrightness").asInt(100), 5, 100);
        std::string zoneName = msg.get("zoneName").asString("Custom Zone");
        const auto& lightIds = msg.get("lightIds").arrVal;

        auto scaleChan = [zBright](byte v) -> byte {
            return static_cast<byte>(std::clamp(static_cast<int>(std::lround(v * (zBright / 100.0))), 0, 255));
        };

        byte r1Raw = 0, g1Raw = 240, b1Raw = 255;
        byte r2 = 123, g2 = 44, b2 = 191;
        HexToRgb(hex1, r1Raw, g1Raw, b1Raw);
        HexToRgb(hex2, r2, g2, b2);
        byte r1 = scaleChan(r1Raw), g1 = scaleChan(g1Raw), b1 = scaleChan(b1Raw);
        r2 = scaleChan(r2); g2 = scaleChan(g2); b2 = scaleChan(b2);

        if (!conf->activeProfile) {
            conf->activeProfile = conf->FindDefaultProfile();
        }

        if (conf->activeProfile && pid && !lightIds.empty()) {
            BeginCrossfade(700);
            conf->modifyProfile.lockWrite();

            auto isGroupShared = [&](DWORD gid) {
                int refs = 0;
                for (const auto* prof : conf->profiles) {
                    if (!prof) continue;
                    for (const auto& ls : prof->lightsets) {
                        if (ls.group == static_cast<int>(gid)) {
                            ++refs;
                            break;
                        }
                    }
                }
                return refs > 1;
            };

            auto* groupsVec = conf->afx_dev.GetGroups();
            auto allocGroupId = [&]() -> DWORD {
                DWORD maxGid = 0x10000;
                if (groupsVec) {
                    for (const auto& g : *groupsVec) {
                        if (g.gid >= maxGid) maxGid = g.gid + 1;
                    }
                }
                return maxGid;
            };

            // Remove newly-targeted (pid, lid) pairs from existing groups in active profile so they don't conflict
            for (auto it = conf->activeProfile->lightsets.begin(); it != conf->activeProfile->lightsets.end(); ) {
                AlienFX_SDK::Afx_group* existingGrp = conf->afx_dev.GetGroupById(it->group);
                if (existingGrp) {
                    bool touchesTarget = false;
                    for (const auto& gl : existingGrp->lights) {
                        if (gl.did == pid) {
                            for (const auto& lidVal : lightIds) {
                                if (gl.lid == static_cast<WORD>(lidVal.asInt(0))) {
                                    touchesTarget = true;
                                    break;
                                }
                            }
                        }
                        if (touchesTarget) break;
                    }

                    if (touchesTarget && groupsVec && isGroupShared(existingGrp->gid)) {
                        // Clone group for active profile before mutating so other profiles keep their layout
                        AlienFX_SDK::Afx_group cloned = *existingGrp;
                        cloned.gid = allocGroupId();
                        groupsVec->push_back(cloned);
                        it->group = static_cast<int>(cloned.gid);
                        existingGrp = conf->afx_dev.GetGroupById(cloned.gid);
                    }

                    if (existingGrp) {
                        for (auto lit = existingGrp->lights.begin(); lit != existingGrp->lights.end(); ) {
                            bool match = false;
                            if (lit->did == pid) {
                                for (const auto& lidVal : lightIds) {
                                    if (lit->lid == static_cast<WORD>(lidVal.asInt(0))) {
                                        match = true;
                                        break;
                                    }
                                }
                            }
                            if (match) lit = existingGrp->lights.erase(lit);
                            else ++lit;
                        }
                        if (existingGrp->lights.empty()) {
                            it = conf->activeProfile->lightsets.erase(it);
                            continue;
                        }
                    }
                }
                ++it;
            }

            // Build deduplicated light list for new/updated group
            std::vector<AlienFX_SDK::Afx_groupLight> targetLights;
            AlienFX_SDK::Afx_device* targetDev = conf->afx_dev.GetDeviceById(pid);
            bool allPowerLights = (targetDev != nullptr);
            for (const auto& lidVal : lightIds) {
                WORD lid = static_cast<WORD>(lidVal.asInt(0));
                bool dup = false;
                for (const auto& existing : targetLights) {
                    if (existing.did == pid && existing.lid == lid) { dup = true; break; }
                }
                if (!dup) {
                    AlienFX_SDK::Afx_groupLight gl{};
                    gl.did = pid;
                    gl.lid = lid;
                    targetLights.push_back(gl);
                    if (targetDev && !(conf->afx_dev.GetFlags(targetDev, lid) & ALIENFX_FLAG_POWER)) {
                        allPowerLights = false;
                    }
                }
            }
            if (allPowerLights && !targetLights.empty()) {
                // Keep hardware Power Button steady static to prevent bank reprogramming flicker
                eff = "static";
            }

            // Find or create group for this zone
            DWORD targetGid = static_cast<DWORD>(msg.get("groupId").asInt(0));
            AlienFX_SDK::Afx_group* grp = targetGid ? conf->afx_dev.GetGroupById(targetGid) : nullptr;
            if (!grp || isGroupShared(targetGid)) {
                DWORD newGid = allocGroupId();
                if (groupsVec) {
                    AlienFX_SDK::Afx_group newGrp;
                    newGrp.gid = newGid;
                    newGrp.name = zoneName;
                    newGrp.lights = targetLights;
                    groupsVec->push_back(newGrp);
                }
                targetGid = newGid;
            } else {
                grp->name = zoneName;
                grp->lights = targetLights;
            }

            // Prune orphaned groups no longer referenced by any profile
            if (groupsVec) {
                for (auto git = groupsVec->begin(); git != groupsVec->end(); ) {
                    bool referenced = (git->gid == targetGid);
                    if (!referenced) {
                        for (const auto* prof : conf->profiles) {
                            if (!prof) continue;
                            for (const auto& ls : prof->lightsets) {
                                if (ls.group == static_cast<int>(git->gid)) {
                                    referenced = true;
                                    break;
                                }
                            }
                            if (referenced) break;
                        }
                    }
                    if (!referenced && git->gid >= 0x10000) {
                        git = groupsVec->erase(git);
                    } else {
                        ++git;
                    }
                }
            }

            // Find or create groupset in active profile
            groupset* targetSet = nullptr;
            for (auto& ls : conf->activeProfile->lightsets) {
                if (ls.group == static_cast<int>(targetGid)) {
                    targetSet = &ls;
                    break;
                }
            }
            if (!targetSet) {
                groupset gs;
                gs.group = static_cast<int>(targetGid);
                conf->activeProfile->lightsets.push_back(gs);
                targetSet = &conf->activeProfile->lightsets.back();
            }

            targetSet->brightness = static_cast<byte>(zBright);
            targetSet->baseColor = AlienFX_SDK::Afx_colorcode(b1Raw, g1Raw, r1Raw, 0xff);
            targetSet->color.clear();
            AlienFX_SDK::Afx_action act1{};
            act1.type = EffectNameToType(eff);
            act1.r = r1; act1.g = g1; act1.b = b1;
            act1.tempo = speed;
            act1.time = 5;
            targetSet->color.push_back(act1);

            if (eff == "morph" || eff == "breathing" || eff == "pulse" || eff == "aurora" ||
                eff == "scanner" || eff == "comet" || eff == "converge" ||
                eff == "syncbreath" || eff == "syncmorph" || eff == "aurora_bar") {
                AlienFX_SDK::Afx_action act2{};
                act2.type = act1.type;
                act2.r = r2; act2.g = g2; act2.b = b2;
                act2.tempo = speed;
                act2.time = 5;
                targetSet->color.push_back(act2);
            }
            if (eff == "aurora" || eff == "aurora_bar") {
                std::string hex3 = msg.get("color3").asString("#7b2cbf");
                byte r3 = 123, g3 = 44, b3 = 191;
                HexToRgb(hex3, r3, g3, b3);
                AlienFX_SDK::Afx_action act3{};
                act3.type = act1.type;
                act3.r = scaleChan(r3); act3.g = scaleChan(g3); act3.b = scaleChan(b3);
                act3.tempo = speed;
                act3.time = 5;
                targetSet->color.push_back(act3);
            }
            if (act1.type >= EFFECT_REAR_SCANNER) {
                g_rearAnimEpochMs = GetTickCount64();
            }

            conf->modifyProfile.unlockWrite();

            g_forceFullSoftwareFrame = true;
            fxhl->deferV5Refresh = true;
            fxhl->ClearAndRefresh(true);
            fxhl->deferV5Refresh = false;
            CockpitBridge::StepAnimatedEffects();
            conf->Save();
            conf->afx_dev.SaveMappings();
        }
        return BuildFullStateJson();
    }

    if (cmd == "addLight" && conf) {
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        byte lid = static_cast<byte>(msg.get("lightId").asInt(0));
        std::string name = msg.get("name").asString();
        if (name.empty()) name = "LED Zone " + std::to_string(lid);
        AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
        if (dev) {
            bool exists = false;
            for (const auto& l : dev->lights) {
                if (l.lightid == lid) { exists = true; break; }
            }
            if (!exists) {
                AlienFX_SDK::Afx_light nl{};
                nl.lightid = lid;
                nl.name = name;
                dev->lights.push_back(nl);
                conf->afx_dev.SaveMappings();
                if (fxhl) {
                    fxhl->SetState(true);
                }
            }
        }
        return BuildFullStateJson();
    }

    if (cmd == "removeLight" && conf) {
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        byte lid = static_cast<byte>(msg.get("lightId").asInt(0));
        AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
        if (dev) {
            conf->modifyProfile.lockWrite();
            for (auto lit = dev->lights.begin(); lit != dev->lights.end(); ) {
                if (lit->lightid == lid) lit = dev->lights.erase(lit);
                else ++lit;
            }
            if (auto* groupsVec = conf->afx_dev.GetGroups()) {
                for (auto& g : *groupsVec) {
                    for (auto git = g.lights.begin(); git != g.lights.end(); ) {
                        if (git->did == pid && git->lid == lid) git = g.lights.erase(git);
                        else ++git;
                    }
                }
            }
            for (auto* prof : conf->profiles) {
                if (!prof) continue;
                for (auto it = prof->lightsets.begin(); it != prof->lightsets.end(); ) {
                    AlienFX_SDK::Afx_group* grp = conf->afx_dev.GetGroupById(it->group);
                    if (!grp || grp->lights.empty()) it = prof->lightsets.erase(it);
                    else ++it;
                }
            }
            conf->modifyProfile.unlockWrite();
            conf->afx_dev.SaveMappings();
            conf->Save();
            if (fxhl && !g_probeActive) {
                fxhl->SetState(true);
                fxhl->deferV5Refresh = true;
                fxhl->ClearAndRefresh(true);
                fxhl->deferV5Refresh = false;
                CockpitBridge::StepAnimatedEffects();
            }
        }
        return BuildFullStateJson();
    }

    if (cmd == "blinkLight" && conf && fxhl) {
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        int lid = msg.get("lightId").asInt(-1);
        AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
        if (dev) {
            fxhl->TestLight(dev, lid, true);
        }
        return "{\"ok\":true}";
    }

    if (cmd == "probeLed" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        int lid = std::clamp(msg.get("lightId").asInt(0), 0, 255);
        AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
        g_probeActive = true;
        g_introActive = false;
        g_introWaitReady = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        if (dev && dev->present && dev->dev) {
            fxhl->QueueProbeLight(dev->pid, lid);
        }
        return "{\"ok\":true,\"probing\":true}";
    }

    if (cmd == "endProbe" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(false);
        }
        g_probeActive = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        g_forceFullSoftwareFrame = true;
        BeginCrossfade(500);
        fxhl->SetState(true);
        fxhl->deferV5Refresh = true;
        fxhl->ClearAndRefresh(true);
        fxhl->deferV5Refresh = false;
        CockpitBridge::StepAnimatedEffects();
        return "{\"ok\":true,\"probing\":false}";
    }

    if (cmd == "testIntro") {
        if (conf) {
            if (msg.has("speed")) conf->introSpeed = static_cast<DWORD>(std::clamp(msg.get("speed").asInt(2), 0, 4));
            if (msg.has("text")) {
                std::string t = SanitizeAlnum10(msg.get("text").asString());
                if (!t.empty()) conf->introText = t;
            }
        }
        int style = msg.has("style") ? msg.get("style").asInt(-1) : -1;
        CockpitBridge::TriggerStartupIntro(style);
        return "{\"ok\":true}";
    }

    if (cmd == "previewLowBatteryAlert" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        g_probeActive = false;
        g_introActive = false;
        g_introWaitReady = false;
        fxhl->softwareOverrideActive.store(true, std::memory_order_release);
        g_lowBattPreviewActive = true;
        g_lowBattPreviewStartMs = GetTickCount64();
        g_lastSentRgb.clear();
        g_forceFullSoftwareFrame = true;
        return "{\"ok\":true}";
    }

    if (cmd == "openExternalUrl") {
        std::string url = TrimWhitespace(msg.get("url").asString());
        if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) {
            int wlen = MultiByteToWideChar(CP_UTF8, 0, url.c_str(), -1, nullptr, 0);
            if (wlen > 0) {
                std::wstring wurl(wlen, L'\0');
                MultiByteToWideChar(CP_UTF8, 0, url.c_str(), -1, wurl.data(), wlen);
                ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            return "{\"ok\":true}";
        }
        return "{\"ok\":false}";
    }

    if (cmd == "openProfilesLocation") {
        wchar_t appData[MAX_PATH]{};
        std::wstring dirW;
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData)) && appData[0] != L'\0') {
            dirW = std::wstring(appData) + L"\\AlienCockpit\\Profiles";
            std::wstring baseW = std::wstring(appData) + L"\\AlienCockpit";
            CreateDirectoryW(baseW.c_str(), nullptr);
            CreateDirectoryW(dirW.c_str(), nullptr);

            std::wstring regPath = dirW + L"\\AlienCockpit-Profiles.reg";
            std::wstring regCmd = L"export \"HKCU\\SOFTWARE\\AlienCockpit\\Profiles\" \"" + regPath + L"\" /y";
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"open";
            sei.lpFile = L"reg.exe";
            sei.lpParameters = regCmd.c_str();
            sei.nShow = SW_HIDE;
            if (ShellExecuteExW(&sei) && sei.hProcess) {
                WaitForSingleObject(sei.hProcess, 2000);
                CloseHandle(sei.hProcess);
            }

            std::wstring readmePath = dirW + L"\\README.txt";
            std::ofstream rf(readmePath, std::ios::binary | std::ios::trunc);
            if (rf.is_open()) {
                rf << "AlienCockpit stores live profiles in Windows Registry:\r\n"
                   << "  HKEY_CURRENT_USER\\SOFTWARE\\AlienCockpit\\Profiles\r\n"
                   << "Device LED mappings are stored in:\r\n"
                   << "  HKEY_CURRENT_USER\\SOFTWARE\\AlienCockpit\\SDK\r\n\r\n"
                   << "A fresh backup (AlienCockpit-Profiles.reg) is exported to this folder whenever you click Open Profiles Folder.\r\n";
                rf.close();
            }

            ShellExecuteW(nullptr, L"open", dirW.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return "{\"ok\":true}";
        }
        return "{\"ok\":false}";
    }

    if (cmd == "emergencyWhite" && conf && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        g_probeActive = false;
        g_introActive = false;
        g_introWaitReady = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        bool ok = fxhl->EmergencyWhiteAll();
        int cnt = 0;
        for (const auto& d : conf->afx_dev.fxdevs) {
            if (d.present && d.dev) cnt++;
        }
        SimpleJson::Value resp = SimpleJson::Value::Object();
        resp["ok"] = ok;
        resp["count"] = cnt;
        return resp.dump();
    }

    if (cmd == "detectHardware" && conf) {
        SimpleJson::Value resp = SimpleJson::Value::Object();
        resp["ok"] = true;

        SimpleJson::Value wmi = SimpleJson::Value::Object();
        bool acpiReady = (mon != nullptr && mon->acpi != nullptr);
        wmi["isAlienware"] = (acpiReady && mon->acpi->isAlienware);
        wmi["isSupported"] = (acpiReady && mon->acpi->isSupported);
        wmi["isGmode"] = (acpiReady && mon->acpi->isGmode);
        wmi["isTcc"] = (acpiReady && mon->acpi->isTcc);
        wmi["maxTCC"] = (acpiReady && mon->acpi->isTcc) ? static_cast<int>(mon->acpi->maxTCC) : 0;
        wmi["maxOffset"] = (acpiReady && mon->acpi->isTcc) ? static_cast<int>(mon->acpi->maxOffset) : 0;
        wmi["isXMP"] = (acpiReady && mon->acpi->isXMP);
        wmi["fans"] = mon ? static_cast<int>(mon->fansize) : 0;
        wmi["sensors"] = mon ? static_cast<int>(mon->sensorSize) : 0;
        wmi["powerModes"] = mon ? static_cast<int>(mon->powerSize) : 0;
        SimpleJson::Value pCodes = SimpleJson::Value::Array();
        if (acpiReady) {
            for (byte pc : mon->acpi->powers) {
                char pb[64]{};
                snprintf(pb, sizeof(pb), "0x%02X (%s)", pc, MonHelper::GetBiosPowerModeName(pc).c_str());
                pCodes.push(std::string(pb));
            }
        }
        wmi["powerCodes"] = pCodes;
        resp["wmi"] = wmi;

        SimpleJson::Value ctrls = SimpleJson::Value::Array();
        for (const auto& e : AlienFX_SDK::Mappings::CollectHardwareDiagnostics()) {
            SimpleJson::Value co = SimpleJson::Value::Object();
            char hexBuf[16];
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", e.vid);
            co["vid"] = std::string(hexBuf);
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", e.pid);
            co["pid"] = std::string(hexBuf);
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", e.usagePage);
            co["usagePage"] = std::string(hexBuf);
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", e.usage);
            co["usage"] = std::string(hexBuf);
            co["inLen"] = static_cast<int>(e.inLen);
            co["outLen"] = static_cast<int>(e.outLen);
            co["featLen"] = static_cast<int>(e.featLen);
            co["api"] = e.detectedApi;
            co["openError"] = static_cast<int>(e.openError);
            co["product"] = e.product;
            co["probeInfo"] = e.probeInfo;
            co["path"] = e.path;
            ctrls.push(co);
        }
        resp["controllers"] = ctrls;

        SimpleJson::Value mapped = SimpleJson::Value::Array();
        for (const auto& d : conf->afx_dev.fxdevs) {
            SimpleJson::Value mo = SimpleJson::Value::Object();
            char hexBuf[16];
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", d.vid);
            mo["vid"] = std::string(hexBuf);
            snprintf(hexBuf, sizeof(hexBuf), "0x%04X", d.pid);
            mo["pid"] = std::string(hexBuf);
            mo["name"] = d.name;
            mo["present"] = (d.present && d.dev != nullptr);
            mo["version"] = d.dev ? d.dev->version : -1;
            mo["v4MaxZones"] = d.dev ? static_cast<int>(d.dev->v4MaxZones) : 0;
            mo["lightCount"] = static_cast<int>(d.lights.size());
            mapped.push(mo);
        }
        resp["mappedDevices"] = mapped;

        SimpleJson::Value services = SimpleJson::Value::Array();
        SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
        if (scm) {
            DWORD bytesNeeded = 0, svcCount = 0, resume = 0;
            EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                nullptr, 0, &bytesNeeded, &svcCount, &resume, nullptr);
            if (bytesNeeded > 0) {
                std::vector<BYTE> sbuf(bytesNeeded);
                if (EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                    sbuf.data(), bytesNeeded, &bytesNeeded, &svcCount, &resume, nullptr)) {
                    auto toLower = [](std::string str) {
                        for (char& ch : str) {
                            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                        }
                        return str;
                    };
                    auto stateStr = [](DWORD st) -> const char* {
                        switch (st) {
                        case SERVICE_RUNNING: return "RUNNING";
                        case SERVICE_STOPPED: return "STOPPED";
                        case SERVICE_PAUSED: return "PAUSED";
                        case SERVICE_START_PENDING: return "START_PENDING";
                        case SERVICE_STOP_PENDING: return "STOP_PENDING";
                        default: return "OTHER";
                        }
                    };
                    const auto* entries = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSA*>(sbuf.data());
                    for (DWORD si = 0; si < svcCount; ++si) {
                        std::string sname = entries[si].lpServiceName ? entries[si].lpServiceName : "";
                        std::string dname = entries[si].lpDisplayName ? entries[si].lpDisplayName : "";
                        std::string low = toLower(sname + " " + dname);
                        if (low.find("alien") != std::string::npos ||
                            low.find("awcc") != std::string::npos ||
                            low.find("dell") != std::string::npos) {
                            SimpleJson::Value so = SimpleJson::Value::Object();
                            so["name"] = sname;
                            so["displayName"] = dname;
                            so["state"] = stateStr(entries[si].ServiceStatusProcess.dwCurrentState);
                            services.push(so);
                        }
                    }
                }
            }
            CloseServiceHandle(scm);
        }
        resp["services"] = services;
        return resp.dump();
    }

    if (cmd == "bindLightMapping" && conf) {
        WORD pid = static_cast<WORD>(msg.get("pid").asInt(0));
        byte lid = static_cast<byte>(msg.get("lightId").asInt(0));
        std::string name = msg.get("name").asString();
        WORD scancode = static_cast<WORD>(msg.get("scancode").asInt(0));
        int flagsVal = msg.get("flags").asInt(-1);
        AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
        if (dev) {
            bool found = false;
            for (auto& l : dev->lights) {
                if (l.lightid == lid) {
                    if (!name.empty()) l.name = name;
                    if (scancode) l.scancode = scancode;
                    if (flagsVal >= 0) l.flags = static_cast<WORD>(flagsVal);
                    found = true;
                    break;
                }
            }
            if (!found) {
                AlienFX_SDK::Afx_light nl{};
                nl.lightid = lid;
                nl.name = name.empty() ? ("LED Zone " + std::to_string(lid)) : name;
                nl.scancode = scancode;
                nl.flags = (flagsVal >= 0) ? static_cast<WORD>(flagsVal) : 0;
                dev->lights.push_back(nl);
            }
            conf->afx_dev.SaveMappings();
            conf->Save();
            if (fxhl) {
                fxhl->SetState(true);
                if (!g_probeActive) {
                    fxhl->deferV5Refresh = true;
                    fxhl->ClearAndRefresh(true);
                    fxhl->deferV5Refresh = false;
                    CockpitBridge::StepAnimatedEffects();
                }
            }
        }
        return BuildFullStateJson();
    }

    if (cmd == "activateProfile" && conf && eve && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        unsigned id = static_cast<unsigned>(msg.get("id").asInt(0));
        profile* p = conf->FindProfile(id);
        if (p) {
            BeginCrossfade(700);
            if (id != 9999) {
                g_activePresetName.clear();
            }
            fxhl->deferV5Refresh = true;
            eve->SwitchActiveProfile(p, true);
            if (id != 9999) {
                for (auto it = conf->profiles.begin(); it != conf->profiles.end(); ) {
                    if ((*it)->id == 9999) {
                        delete *it;
                        it = conf->profiles.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            fxhl->ClearAndRefresh(true);
            fxhl->deferV5Refresh = false;
            CockpitBridge::StepAnimatedEffects();
            conf->Save();
        }
        return BuildFullStateJson();
    }

    if (cmd == "applyGamePreset" && conf && eve && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        std::string presetName = msg.get("name").asString("Preset");
        std::string hex1 = msg.get("color").asString("#00f0ff");
        std::string hex2 = msg.get("color2").asString("#7b2cbf");
        std::string hex3 = msg.get("color3").asString("#7b2cbf");
        std::string eff = msg.get("effect").asString("static");
        byte speed = static_cast<byte>(std::clamp(msg.get("speed").asInt(50), 1, 100));

        byte r1 = 0, g1 = 240, b1 = 255;
        byte r2 = 123, g2 = 44, b2 = 191;
        byte r3 = 123, g3 = 44, b3 = 191;
        HexToRgb(hex1, r1, g1, b1);
        HexToRgb(hex2, r2, g2, b2);
        HexToRgb(hex3, r3, g3, b3);

        if (conf->activeProfile && conf->activeProfile->id != 9999) {
            g_prePresetProfileId = conf->activeProfile->id;
        }
        BeginCrossfade(700);
        g_activePresetName = presetName;

        conf->modifyProfile.lockWrite();
        profile* presetProf = conf->FindProfile(9999);
        if (!presetProf) {
            presetProf = new profile();
            presetProf->id = 9999;
            conf->profiles.push_back(presetProf);
        }
        presetProf->name = "Preset: " + presetName;
        presetProf->flags = 0;
        presetProf->lightsets.clear();

        auto* groupsVec = conf->afx_dev.GetGroups();
        for (const auto& dev : conf->afx_dev.fxdevs) {
            if (!dev.present || dev.lights.empty()) continue;
            std::vector<AlienFX_SDK::Afx_groupLight> targetLights;
            for (const auto& l : dev.lights) {
                if (l.flags & ALIENFX_FLAG_POWER) continue;
                AlienFX_SDK::Afx_groupLight gl{};
                gl.did = dev.pid;
                gl.lid = l.lightid;
                targetLights.push_back(gl);
            }
            if (targetLights.empty()) continue;

            DWORD gid = 0x20000 + dev.pid;
            AlienFX_SDK::Afx_group* grp = conf->afx_dev.GetGroupById(gid);
            if (!grp && groupsVec) {
                AlienFX_SDK::Afx_group ng;
                ng.gid = gid;
                ng.name = presetProf->name;
                ng.lights = targetLights;
                groupsVec->push_back(ng);
            } else if (grp) {
                grp->name = presetProf->name;
                grp->lights = targetLights;
            }

            groupset gs;
            gs.group = static_cast<int>(gid);
            AlienFX_SDK::Afx_action act1{};
            act1.type = EffectNameToType(eff);
            act1.r = r1; act1.g = g1; act1.b = b1;
            act1.tempo = speed;
            act1.time = 5;
            gs.color.push_back(act1);

            if (eff == "morph" || eff == "breathing" || eff == "pulse" || eff == "aurora") {
                AlienFX_SDK::Afx_action act2{};
                act2.type = act1.type;
                act2.r = r2; act2.g = g2; act2.b = b2;
                act2.tempo = speed;
                act2.time = 5;
                gs.color.push_back(act2);
            }
            if (eff == "aurora") {
                AlienFX_SDK::Afx_action act3{};
                act3.type = act1.type;
                act3.r = r3; act3.g = g3; act3.b = b3;
                act3.tempo = speed;
                act3.time = 5;
                gs.color.push_back(act3);
            }
            presetProf->lightsets.push_back(gs);
        }
        conf->modifyProfile.unlockWrite();

        fxhl->deferV5Refresh = true;
        eve->SwitchActiveProfile(presetProf, true);
        fxhl->ClearAndRefresh(true);
        fxhl->deferV5Refresh = false;
        CockpitBridge::StepAnimatedEffects();
        return BuildFullStateJson();
    }

    if (cmd == "restorePreset" && conf && eve && fxhl) {
        if (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading()) {
            CancelKeyboardIdleFade(true);
        }
        profile* target = conf->FindProfile(g_prePresetProfileId);
        if (!target || target->id == 9999) {
            target = conf->FindDefaultProfile();
        }
        if (target) {
            BeginCrossfade(700);
            g_activePresetName.clear();
            fxhl->deferV5Refresh = true;
            eve->SwitchActiveProfile(target, true);
            for (auto it = conf->profiles.begin(); it != conf->profiles.end(); ) {
                if ((*it)->id == 9999) {
                    delete *it;
                    it = conf->profiles.erase(it);
                } else {
                    ++it;
                }
            }
            fxhl->ClearAndRefresh(true);
            fxhl->deferV5Refresh = false;
            CockpitBridge::StepAnimatedEffects();
            conf->Save();
        }
        return BuildFullStateJson();
    }

    if (cmd == "createProfile" && conf) {
        std::string name = TrimWhitespace(msg.get("name").asString("New Profile"));
        if (name.empty()) name = "New Profile";
        unsigned maxId = 1;
        for (const auto& p : conf->profiles) {
            if (p->id != 9999 && p->id >= maxId) maxId = p->id + 1;
        }
        profile* np = new profile();
        np->id = maxId;
        np->name = name;
        conf->profiles.push_back(np);
        conf->Save();
        return BuildFullStateJson();
    }

    if (cmd == "renameProfile" && conf) {
        unsigned id = static_cast<unsigned>(msg.get("id").asInt(0));
        std::string newName = TrimWhitespace(msg.get("name").asString(""));
        if (id != 9999 && !newName.empty()) {
            profile* p = conf->FindProfile(id);
            if (p) {
                p->name = newName;
                conf->Save();
            }
        }
        return BuildFullStateJson();
    }

    if (cmd == "duplicateProfile" && conf) {
        unsigned id = static_cast<unsigned>(msg.get("id").asInt(0));
        profile* src = conf->FindProfile(id);
        if (src && src->id != 9999) {
            unsigned maxId = 1;
            for (const auto& p : conf->profiles) {
                if (p->id != 9999 && p->id >= maxId) maxId = p->id + 1;
            }
            profile* np = new profile();
            np->id = maxId;
            np->name = src->name + " (Copy)";
            np->flags = static_cast<WORD>(src->flags & ~(PROF_DEFAULT | PROF_ACTIVE));
            np->effmode = src->effmode;
            np->triggerFlags = src->triggerFlags;
            np->triggerkey = src->triggerkey;
            np->triggerapp = src->triggerapp;
            np->lightsets = src->lightsets;
            for (auto& ls : np->lightsets) {
                ls.effect.capt = NULL;
            }
            np->fansets = NULL;
            np->effects = src->effects;
            np->script = src->script;
            np->freqMode = src->freqMode;
            conf->profiles.push_back(np);
            conf->Save();
        }
        return BuildFullStateJson();
    }

    if (cmd == "deleteProfile" && conf && eve) {
        unsigned id = static_cast<unsigned>(msg.get("id").asInt(0));
        for (auto it = conf->profiles.begin(); it != conf->profiles.end(); ++it) {
            if ((*it)->id == id && !((*it)->flags & PROF_DEFAULT)) {
                if (conf->activeProfile == *it) {
                    eve->SwitchActiveProfile(conf->FindProfile(0), true);
                }
                delete *it;
                conf->profiles.erase(it);
                conf->Save();
                break;
            }
        }
        return BuildFullStateJson();
    }

    auto disableFanCurves = [&]() {
        if (fan_conf && fan_conf->lastProf) {
            for (auto& fkv : fan_conf->lastProf->fanControls) {
                for (auto& skv : fkv.second) {
                    skv.second.active = false;
                }
            }
        }
    };

    auto applyNamedPerfProfile = [&](const std::string& profileKey) {
        if (!mon || !fan_conf || !fan_conf->lastProf) return;
        std::string key = profileKey;
        for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

        if (key == "battery") {
            disableFanCurves();
            int idx = mon->FindPowerIndexByCodes({ 0xA5, 0xA3, 0x96, 0xA2, 0xA0 });
            if (idx >= 0) mon->SetPowerMode(static_cast<byte>(idx));
            fan_conf->lastProf->acMode = 0; // Off
            fan_conf->lastProf->dcMode = 0; // Off
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(95, 80);
            fan_conf->activePerfProfile = "battery";
        } else if (key == "quiet") {
            disableFanCurves();
            int idx = mon->FindPowerIndexByCodes({ 0xA3, 0x96, 0xA2, 0xA5, 0xA0 });
            if (idx >= 0) mon->SetPowerMode(static_cast<byte>(idx));
            fan_conf->lastProf->acMode = 3; // Efficient
            fan_conf->lastProf->dcMode = 0; // Off
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(100, 90);
            fan_conf->activePerfProfile = "quiet";
        } else if (key == "balanced") {
            disableFanCurves();
            int idx = mon->FindPowerIndexByCodes({ 0xA0, 0x97, 0xA1, 0x98 });
            if (idx < 0 && mon->powerSize > 1) idx = 1;
            if (idx >= 0) mon->SetPowerMode(static_cast<byte>(idx));
            fan_conf->lastProf->acMode = 4; // Efficient Aggressive
            fan_conf->lastProf->dcMode = 3; // Efficient
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(100, 100);
            fan_conf->activePerfProfile = "balanced";
        } else if (key == "performance") {
            disableFanCurves();
            int idx = mon->FindPowerIndexByCodes({ 0xA4, 0xA1, 0x99, 0x98, 0xA0 });
            if (idx < 0 && mon->powerSize > 1) idx = mon->powerSize - 1;
            if (idx >= 0) mon->SetPowerMode(static_cast<byte>(idx));
            fan_conf->lastProf->acMode = 2; // Aggressive
            fan_conf->lastProf->dcMode = 1; // Enabled
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(100, 100);
            fan_conf->activePerfProfile = "performance";
        } else if (key == "overdrive") {
            disableFanCurves();
            mon->SetFullSpeed();
            fan_conf->lastProf->acMode = 2; // Aggressive
            fan_conf->lastProf->dcMode = 2; // Aggressive
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(100, 100);
            if (mon->acpi && mon->acpi->isTcc && mon->acpi->maxTCC > 50) {
                fan_conf->lastProf->currentTCC = mon->acpi->maxTCC;
                mon->SetOC(true);
            }
            fan_conf->activePerfProfile = "overdrive";
        } else {
            // Custom: unlock manual fan curve mode (0x00) and apply user's saved CPU/OC tuning
            mon->SetPowerMode(0);
            mon->SetCpuModes();
            mon->SetCpuThrottleMax(fan_conf->cpuMaxAc, fan_conf->cpuMaxDc);
            if (fan_conf->ocEnable) mon->SetOC(true);
            fan_conf->activePerfProfile = "custom";
        }
        fan_conf->Save();
    };

    if (cmd == "applyPerformanceProfile" && mon && fan_conf) {
        std::string profileKey = msg.get("profile").asString("balanced");
        applyNamedPerfProfile(profileKey);
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "resetPerformanceDefaults" && mon && fan_conf) {
        if (mon->acpi && mon->acpi->isTcc && mon->acpi->maxTCC > 50) {
            fan_conf->lastProf->currentTCC = mon->acpi->maxTCC;
            mon->SetOC(true);
        }
        applyNamedPerfProfile("balanced");
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setBiosPowerMode" && mon && fan_conf) {
        int idx = msg.has("index") ? msg.get("index").asInt(-1) : -1;
        int code = msg.has("code") ? msg.get("code").asInt(-1) : -1;
        if (code == 0xAB || (idx >= 0 && mon->powerSize > 0 && idx >= mon->powerSize)) {
            disableFanCurves();
            mon->SetFullSpeed();
            fan_conf->activePerfProfile = "overdrive";
        } else {
            if (idx < 0 && code >= 0) {
                idx = mon->FindPowerIndexByCodes({ static_cast<byte>(code) });
            }
            if (idx >= 0 && idx < mon->powerSize) {
                byte targetCode = (mon->acpi && idx < static_cast<int>(mon->acpi->powers.size()))
                    ? mon->acpi->powers[idx] : 0;
                if (idx != 0) disableFanCurves();
                mon->SetPowerMode(static_cast<byte>(idx));
                switch (targetCode) {
                case 0x00: fan_conf->activePerfProfile = "custom"; break;
                case 0xA5: fan_conf->activePerfProfile = "battery"; break;
                case 0xA3: case 0x96: case 0xA2: fan_conf->activePerfProfile = "quiet"; break;
                case 0xA0: case 0x97: fan_conf->activePerfProfile = "balanced"; break;
                case 0xA4: case 0xA1: case 0x99: case 0x98: fan_conf->activePerfProfile = "performance"; break;
                default: fan_conf->activePerfProfile = "custom"; break;
                }
            }
        }
        fan_conf->Save();
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setCpuTuning" && mon && fan_conf && fan_conf->lastProf) {
        if (msg.has("boostAc")) {
            fan_conf->lastProf->acMode = static_cast<WORD>(std::clamp(msg.get("boostAc").asInt(2), 0, 4));
        }
        if (msg.has("boostDc")) {
            fan_conf->lastProf->dcMode = static_cast<WORD>(std::clamp(msg.get("boostDc").asInt(2), 0, 4));
        }
        mon->SetCpuModes();

        DWORD maxAc = msg.has("maxAc") ? static_cast<DWORD>(std::clamp(msg.get("maxAc").asInt(100), 25, 100)) : fan_conf->cpuMaxAc;
        DWORD maxDc = msg.has("maxDc") ? static_cast<DWORD>(std::clamp(msg.get("maxDc").asInt(100), 25, 100)) : fan_conf->cpuMaxDc;
        mon->SetCpuThrottleMax(maxAc, maxDc);

        if (msg.has("tcc") && mon->acpi && mon->acpi->isTcc && mon->acpi->maxTCC > 50) {
            int tMin = std::max<int>(50, static_cast<int>(mon->acpi->maxTCC) - static_cast<int>(mon->acpi->maxOffset));
            int tMax = static_cast<int>(mon->acpi->maxTCC);
            int tccVal = std::clamp(msg.get("tcc").asInt(tMax), tMin, tMax);
            fan_conf->ocEnable = 1;
            fan_conf->lastProf->currentTCC = static_cast<byte>(tccVal);
            mon->acpi->SetTCC(static_cast<byte>(tccVal));
        }
        fan_conf->activePerfProfile = "custom";
        fan_conf->Save();
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setMemoryXmp" && mon && fan_conf && fan_conf->lastProf) {
        int prof = std::clamp(msg.get("profile").asInt(0), 0, 2);
        fan_conf->ocEnable = 1;
        fan_conf->lastProf->memoryXMP = static_cast<byte>(prof);
        if (mon->acpi && mon->acpi->isXMP) {
            mon->acpi->SetXMP(static_cast<byte>(prof));
        }
        fan_conf->Save();
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setPowerMode" && mon && fan_conf) {
        int rawMode = msg.get("mode").asInt(0);
        if (rawMode == 0) {
            applyNamedPerfProfile("quiet");
        } else if (rawMode == 1) {
            applyNamedPerfProfile("balanced");
        } else if (rawMode == 2) {
            applyNamedPerfProfile("performance");
        } else {
            applyNamedPerfProfile("overdrive");
        }
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setFanAuto" && mon && fan_conf) {
        WORD cpuSid = mon->GetCpuSensorSid();
        WORD gpuSid = mon->GetGpuSensorSid();
        WORD fallbackSid = !mon->senValues.empty() ? mon->senValues.begin()->first : 0;
        if (cpuSid == 0) {
            cpuSid = (gpuSid != 0) ? gpuSid : fallbackSid;
        }
        auto isValidBiosSid = [&](WORD sid) -> bool {
            if (sid == 0) return false;
            if (mon->acpi && !mon->acpi->sensors.empty()) {
                for (const auto& s : mon->acpi->sensors) {
                    if (s.sid == sid) return true;
                }
                return false;
            }
            return !mon->senValues.empty() && mon->senValues.count(sid) > 0;
        };
        if (fan_conf->lastProf) {
            int fc = std::max<int>(1, static_cast<int>(mon->fansize));
            for (int fi = 0; fi < fc; ++fi) {
                byte fId = static_cast<byte>(fi);
                WORD targetSid = (mon->acpi && fId < mon->acpi->fans.size() && mon->acpi->fans[fId].type == 6 && gpuSid != 0)
                    ? gpuSid : cpuSid;
                if (targetSid == 0) {
                    targetSid = fallbackSid;
                }
                auto& fanMap = fan_conf->lastProf->fanControls[fId];
                WORD chosenSid = 0;
                std::vector<fan_point> orphanedPoints;
                for (auto& skv : fanMap) {
                    if (!skv.second.points.empty()) {
                        if (isValidBiosSid(skv.first)) {
                            if (chosenSid == 0 || skv.first == targetSid) {
                                chosenSid = skv.first;
                            }
                        } else if (orphanedPoints.empty()) {
                            orphanedPoints = skv.second.points;
                        }
                    }
                }
                if (chosenSid == 0) {
                    chosenSid = targetSid;
                    sen_block& blk = fanMap[chosenSid];
                    if (blk.points.empty()) {
                        blk.points = !orphanedPoints.empty()
                            ? orphanedPoints
                            : std::vector<fan_point>{ {30, 0}, {50, 30}, {65, 55}, {80, 85}, {90, 100} };
                    }
                }
                for (auto& skv : fanMap) {
                    skv.second.active = (skv.first == chosenSid);
                }
            }
        }
        mon->SetPowerMode(0);
        fan_conf->activePerfProfile = "custom";
        fan_conf->Save();
        RefreshTelemetryCache(false);
        return BuildTelemetryJson();
    }

    if (cmd == "setFanCurve" && fan_conf && mon) {
        int reqFanId = msg.get("fanId").asInt(-1);
        WORD sensorId = static_cast<WORD>(msg.get("sensorId").asInt(0));
        bool active = msg.get("active").asBool(true);
        const auto& pts = msg.get("points").arrVal;

        WORD cpuSid = mon->GetCpuSensorSid();
        WORD gpuSid = mon->GetGpuSensorSid();
        WORD fallbackSid = !mon->senValues.empty() ? mon->senValues.begin()->first : 0;
        if (cpuSid == 0) {
            cpuSid = (gpuSid != 0) ? gpuSid : fallbackSid;
        }
        auto isValidBiosSid = [&](WORD sid) -> bool {
            if (sid == 0) return false;
            if (mon->acpi && !mon->acpi->sensors.empty()) {
                for (const auto& s : mon->acpi->sensors) {
                    if (s.sid == sid) return true;
                }
                return false;
            }
            return !mon->senValues.empty() && mon->senValues.count(sid) > 0;
        };

        if (fan_conf->lastProf) {
            std::vector<byte> targetFans;
            if (reqFanId < 0) {
                int fc = std::max<int>(1, static_cast<int>(mon->fansize));
                for (int fi = 0; fi < fc; ++fi) {
                    targetFans.push_back(static_cast<byte>(fi));
                }
            } else {
                targetFans.push_back(static_cast<byte>(std::clamp(reqFanId, 0, 255)));
            }

            for (byte fId : targetFans) {
                WORD targetSid = (reqFanId < 0 || !isValidBiosSid(sensorId))
                    ? ((mon->acpi && fId < mon->acpi->fans.size() && mon->acpi->fans[fId].type == 6 && gpuSid != 0)
                        ? gpuSid
                        : (isValidBiosSid(sensorId) ? sensorId : cpuSid))
                    : sensorId;
                if (targetSid == 0) {
                    targetSid = fallbackSid;
                }
                for (auto& skv : fan_conf->lastProf->fanControls[fId]) {
                    if (skv.first != targetSid) {
                        skv.second.active = false;
                    }
                }
                sen_block& blk = fan_conf->lastProf->fanControls[fId][targetSid];
                blk.active = active;
                blk.points.clear();
                for (const auto& pt : pts) {
                    fan_point fp;
                    fp.temp = static_cast<byte>(std::clamp(pt.get("temp").asInt(40), 0, 120));
                    fp.boost = static_cast<byte>(std::clamp(pt.get("boost").asInt(50), 0, 100));
                    blk.points.push_back(fp);
                }
            }
            if (active && (mon->powerMode != 0 || mon->fullSpeedManual)) {
                mon->SetPowerMode(0);
            }
            if (active) {
                fan_conf->activePerfProfile = "custom";
            }
            fan_conf->Save();
        }
        return BuildFullStateJson();
    }

    if (cmd == "setSettings" && conf) {
        if (msg.has("alwaysAdmin")) {
            conf->alwaysAdmin = msg.get("alwaysAdmin").asBool(false) ? 1 : 0;
            if (StartupManager::IsStartupEnabled()) {
                StartupManager::SetStartupEnabled(true, conf->startMinimized != 0, conf->alwaysAdmin != 0);
            }
        }
        if (msg.has("startWindows")) {
            bool en = msg.get("startWindows").asBool(false);
            bool min = msg.has("startMinimized") ? msg.get("startMinimized").asBool(true) : (conf->startMinimized != 0);
            conf->startWindows = en ? 1 : 0;
            StartupManager::SetStartupEnabled(en, min, conf->alwaysAdmin != 0);
        }
        if (msg.has("startMinimized")) {
            conf->startMinimized = msg.get("startMinimized").asBool(false) ? 1 : 0;
            if (StartupManager::IsStartupEnabled())
                StartupManager::SetStartupEnabled(true, conf->startMinimized != 0, conf->alwaysAdmin != 0);
        }
        if (msg.has("startupIntro")) conf->startupIntro = msg.get("startupIntro").asBool(true) ? 1 : 0;
        if (msg.has("introStyle")) conf->introStyle = static_cast<DWORD>(std::clamp(msg.get("introStyle").asInt(1), 0, 2));
        if (msg.has("introSpeed")) conf->introSpeed = static_cast<DWORD>(std::clamp(msg.get("introSpeed").asInt(2), 0, 4));
        if (msg.has("introText")) {
            std::string t = SanitizeAlnum10(msg.get("introText").asString());
            conf->introText = t.empty() ? "COCKPIT" : t;
        }
        if (msg.has("wavesColor")) {
            byte r = 0, g = 240, b = 255;
            HexToRgb(msg.get("wavesColor").asString("#00f0ff"), r, g, b);
            conf->wavesColor = (static_cast<DWORD>(r) << 16) | (static_cast<DWORD>(g) << 8) | static_cast<DWORD>(b);
        }
        if (msg.has("wavesBrightness")) conf->wavesBrightness = static_cast<DWORD>(std::clamp(msg.get("wavesBrightness").asInt(100), 10, 100));
        if (msg.has("lowBatteryAlert")) conf->lowBatteryAlert = msg.get("lowBatteryAlert").asBool(true) ? 1 : 0;
        if (msg.has("copilotRemap")) conf->copilotRemap = msg.get("copilotRemap").asBool(false) ? 1 : 0;
        if (msg.has("copilotAppPath")) {
            std::string p = TrimWhitespace(msg.get("copilotAppPath").asString());
            if (p.size() >= 2 && p.front() == '"' && p.back() == '"') p = p.substr(1, p.size() - 2);
            if (p.size() > 1000) p.resize(1000);
            conf->copilotAppPath = p;
        }
        if (msg.has("copilotAppArgs")) {
            std::string a = TrimWhitespace(msg.get("copilotAppArgs").asString());
            if (a.size() > 500) a.resize(500);
            conf->copilotAppArgs = a;
        }
        if (msg.has("gammaCorrection")) conf->gammaCorrection = msg.get("gammaCorrection").asBool(true) ? 1 : 0;
        if (msg.has("enableProfSwitch")) conf->enableProfSwitch = msg.get("enableProfSwitch").asBool(true) ? 1 : 0;
        if (msg.has("enableEffects")) conf->enableEffects = msg.get("enableEffects").asBool(true) ? 1 : 0;
        if (msg.has("offOnBattery")) conf->offOnBattery = msg.get("offOnBattery").asBool(false) ? 1 : 0;
        if (msg.has("dimmedBatt")) conf->dimmedBatt = msg.get("dimmedBatt").asBool(false) ? 1 : 0;
        if (msg.has("autoScreenOff")) conf->autoScreenOff = msg.get("autoScreenOff").asBool(false) ? 1 : 0;
        if (msg.has("autoScreenOffSec")) {
            conf->autoScreenOffSec = static_cast<DWORD>(std::clamp(msg.get("autoScreenOffSec").asInt(300), 10, 14400));
        }
        if (msg.has("autoKbdOff")) conf->autoKbdOff = msg.get("autoKbdOff").asBool(false) ? 1 : 0;
        if (msg.has("autoKbdOffSec")) {
            conf->autoKbdOffSec = static_cast<DWORD>(std::clamp(msg.get("autoKbdOffSec").asInt(60), 5, 14400));
        }
        if (msg.has("fanControl")) {
            conf->fanControl = msg.get("fanControl").asBool(false) ? 1 : 0;
            if (eve) eve->ToggleFans();
        }
        if (msg.has("favorites")) {
            const auto& favArr = msg.get("favorites").arrVal;
            std::string joined;
            for (const auto& fv : favArr) {
                std::string c = TrimWhitespace(fv.asString());
                if (c.size() == 7 && c[0] == '#') {
                    if (!joined.empty()) joined += ",";
                    joined += c;
                }
            }
            conf->favoriteColors = joined;
        }
        conf->Save();
        if (fxhl) {
            if (!conf->autoKbdOff && (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading())) {
                CancelKeyboardIdleFade(false);
            }
            fxhl->SetState(true);
            fxhl->Refresh(true);
        }
        return BuildFullStateJson();
    }

    return "{\"ok\":false,\"error\":\"unknown_command\"}";
}

static void HsvToRgb(double hDeg, double s, double v, byte& r, byte& g, byte& b) {
    double h = std::fmod(hDeg, 360.0);
    if (h < 0.0) h += 360.0;
    double c = v * s;
    double x = c * (1.0 - std::fabs(std::fmod(h / 60.0, 2.0) - 1.0));
    double m = v - c;
    double rp = 0, gp = 0, bp = 0;
    if (h < 60.0) { rp = c; gp = x; }
    else if (h < 120.0) { rp = x; gp = c; }
    else if (h < 180.0) { gp = c; bp = x; }
    else if (h < 240.0) { gp = x; bp = c; }
    else if (h < 300.0) { rp = x; bp = c; }
    else { rp = c; bp = x; }
    r = static_cast<byte>(std::clamp((rp + m) * 255.0, 0.0, 255.0));
    g = static_cast<byte>(std::clamp((gp + m) * 255.0, 0.0, 255.0));
    b = static_cast<byte>(std::clamp((bp + m) * 255.0, 0.0, 255.0));
}

static AlienFX_SDK::Afx_action LerpColor(const AlienFX_SDK::Afx_action& a, const AlienFX_SDK::Afx_action& b, double t) {
    t = std::clamp(t, 0.0, 1.0);
    AlienFX_SDK::Afx_action out{};
    out.type = AlienFX_SDK::AlienFX_A_Color;
    out.r = static_cast<byte>(std::clamp(a.r + (b.r - a.r) * t, 0.0, 255.0));
    out.g = static_cast<byte>(std::clamp(a.g + (b.g - a.g) * t, 0.0, 255.0));
    out.b = static_cast<byte>(std::clamp(a.b + (b.b - a.b) * t, 0.0, 255.0));
    return out;
}

static void GetDarfonKeyXY(byte lid, double& nx, double& ny) {
    if (lid <= 19) { nx = lid / 19.0; ny = 0.0; }
    else if (lid <= 39) { nx = (lid - 20) / 19.0; ny = 0.2; }
    else if (lid <= 59) { nx = (lid - 40) / 19.0; ny = 0.4; }
    else if (lid <= 79) { nx = (lid - 60) / 19.0; ny = 0.6; }
    else if (lid <= 99) { nx = (lid - 80) / 19.0; ny = 0.8; }
    else if (lid == 114) { nx = 14.5 / 19.0; ny = 0.8; }
    else if (lid <= 119) { nx = (lid - 100) / 19.0; ny = 1.0; }
    else if (lid >= 133 && lid <= 135) { nx = (13.5 + (lid - 133)) / 19.0; ny = 1.0; }
    else { nx = (lid % 8) / 7.0; ny = 0.5; }
}

static void VkToKeyXY(DWORD vk, double& nx, double& ny) {
    nx = 0.42; ny = 0.52;
    switch (vk) {
    case VK_ESCAPE: nx = 0.0 / 19.0; ny = 0.0; break;
    case VK_F1: case VK_F2: case VK_F3: case VK_F4: case VK_F5: case VK_F6:
    case VK_F7: case VK_F8: case VK_F9: case VK_F10: case VK_F11: case VK_F12:
        nx = (1.0 + (vk - VK_F1)) / 19.0; ny = 0.0; break;
    case VK_HOME: nx = 13.0 / 19.0; ny = 0.0; break;
    case VK_END: nx = 14.0 / 19.0; ny = 0.0; break;
    case VK_DELETE: nx = 15.0 / 19.0; ny = 0.0; break;
    case VK_OEM_3: nx = 0.0 / 19.0; ny = 0.2; break;
    case '1': case '2': case '3': case '4': case '5':
    case '6': case '7': case '8': case '9':
        nx = (1.0 + (vk - '1')) / 19.0; ny = 0.2; break;
    case '0': nx = 10.0 / 19.0; ny = 0.2; break;
    case VK_OEM_MINUS: nx = 11.0 / 19.0; ny = 0.2; break;
    case VK_OEM_PLUS: nx = 12.0 / 19.0; ny = 0.2; break;
    case VK_BACK: nx = 14.0 / 19.0; ny = 0.2; break;
    case VK_NUMLOCK: nx = 16.0 / 19.0; ny = 0.2; break;
    case VK_DIVIDE: nx = 17.0 / 19.0; ny = 0.2; break;
    case VK_MULTIPLY: nx = 18.0 / 19.0; ny = 0.2; break;
    case VK_SUBTRACT: nx = 19.0 / 19.0; ny = 0.2; break;
    case VK_TAB: nx = 0.5 / 19.0; ny = 0.4; break;
    case 'Q': nx = 2.0 / 19.0; ny = 0.4; break;
    case 'W': nx = 3.0 / 19.0; ny = 0.4; break;
    case 'E': nx = 4.0 / 19.0; ny = 0.4; break;
    case 'R': nx = 5.0 / 19.0; ny = 0.4; break;
    case 'T': nx = 6.0 / 19.0; ny = 0.4; break;
    case 'Y': nx = 7.0 / 19.0; ny = 0.4; break;
    case 'U': nx = 8.0 / 19.0; ny = 0.4; break;
    case 'I': nx = 9.0 / 19.0; ny = 0.4; break;
    case 'O': nx = 10.0 / 19.0; ny = 0.4; break;
    case 'P': nx = 11.0 / 19.0; ny = 0.4; break;
    case VK_OEM_4: nx = 12.0 / 19.0; ny = 0.4; break;
    case VK_OEM_6: nx = 13.0 / 19.0; ny = 0.4; break;
    case VK_OEM_5: nx = 14.5 / 19.0; ny = 0.4; break;
    case VK_NUMPAD7: nx = 16.0 / 19.0; ny = 0.4; break;
    case VK_NUMPAD8: nx = 17.0 / 19.0; ny = 0.4; break;
    case VK_NUMPAD9: nx = 18.0 / 19.0; ny = 0.4; break;
    case VK_CAPITAL: nx = 0.5 / 19.0; ny = 0.6; break;
    case 'A': nx = 2.0 / 19.0; ny = 0.6; break;
    case 'S': nx = 3.0 / 19.0; ny = 0.6; break;
    case 'D': nx = 4.0 / 19.0; ny = 0.6; break;
    case 'F': nx = 5.0 / 19.0; ny = 0.6; break;
    case 'G': nx = 6.0 / 19.0; ny = 0.6; break;
    case 'H': nx = 7.0 / 19.0; ny = 0.6; break;
    case 'J': nx = 8.0 / 19.0; ny = 0.6; break;
    case 'K': nx = 9.0 / 19.0; ny = 0.6; break;
    case 'L': nx = 10.0 / 19.0; ny = 0.6; break;
    case VK_OEM_1: nx = 11.0 / 19.0; ny = 0.6; break;
    case VK_OEM_7: nx = 12.0 / 19.0; ny = 0.6; break;
    case VK_RETURN: nx = 14.0 / 19.0; ny = 0.6; break;
    case VK_NUMPAD4: nx = 16.0 / 19.0; ny = 0.6; break;
    case VK_NUMPAD5: nx = 17.0 / 19.0; ny = 0.6; break;
    case VK_NUMPAD6: nx = 18.0 / 19.0; ny = 0.6; break;
    case VK_ADD: nx = 19.0 / 19.0; ny = 0.5; break;
    case VK_SHIFT: case VK_LSHIFT: nx = 0.8 / 19.0; ny = 0.8; break;
    case 'Z': nx = 3.0 / 19.0; ny = 0.8; break;
    case 'X': nx = 4.0 / 19.0; ny = 0.8; break;
    case 'C': nx = 5.0 / 19.0; ny = 0.8; break;
    case 'V': nx = 6.0 / 19.0; ny = 0.8; break;
    case 'B': nx = 7.0 / 19.0; ny = 0.8; break;
    case 'N': nx = 8.0 / 19.0; ny = 0.8; break;
    case 'M': nx = 9.0 / 19.0; ny = 0.8; break;
    case VK_OEM_COMMA: nx = 10.0 / 19.0; ny = 0.8; break;
    case VK_OEM_PERIOD: nx = 11.0 / 19.0; ny = 0.8; break;
    case VK_OEM_2: nx = 12.0 / 19.0; ny = 0.8; break;
    case VK_RSHIFT: nx = 13.5 / 19.0; ny = 0.8; break;
    case VK_UP: nx = 14.5 / 19.0; ny = 0.8; break;
    case VK_NUMPAD1: nx = 16.0 / 19.0; ny = 0.8; break;
    case VK_NUMPAD2: nx = 17.0 / 19.0; ny = 0.8; break;
    case VK_NUMPAD3: nx = 18.0 / 19.0; ny = 0.8; break;
    case VK_CONTROL: case VK_LCONTROL: nx = 0.0 / 19.0; ny = 1.0; break;
    case VK_LWIN: nx = 2.0 / 19.0; ny = 1.0; break;
    case VK_MENU: case VK_LMENU: nx = 4.0 / 19.0; ny = 1.0; break;
    case VK_SPACE: nx = 6.5 / 19.0; ny = 1.0; break;
    case VK_RMENU: nx = 10.5 / 19.0; ny = 1.0; break;
    case VK_RWIN: nx = 11.5 / 19.0; ny = 1.0; break;
    case VK_RCONTROL: nx = 12.5 / 19.0; ny = 1.0; break;
    case VK_LEFT: nx = 13.5 / 19.0; ny = 1.0; break;
    case VK_DOWN: nx = 14.5 / 19.0; ny = 1.0; break;
    case VK_RIGHT: nx = 15.5 / 19.0; ny = 1.0; break;
    case VK_NUMPAD0: nx = 16.5 / 19.0; ny = 1.0; break;
    case VK_DECIMAL: nx = 18.0 / 19.0; ny = 1.0; break;
    default: break;
    }
}

void CockpitBridge::TriggerStartupIntro(int styleOverride) {
    if (!conf || !conf->lightsOn || !conf->stateOn) {
        if (fxhl) fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        return;
    }
    if (fxhl && (fxhl->IsKeyboardIdleActive() || fxhl->IsKeyboardIdleFading())) {
        CancelKeyboardIdleFade(true);
    }
    g_probeActive = false;
    if (fxhl) fxhl->softwareOverrideActive.store(true, std::memory_order_release);
    g_lastSentRgb.clear();
    g_forceFullSoftwareFrame = true;
    g_activeIntroStyle = (styleOverride >= 0) ? std::clamp(styleOverride, 0, 2) : std::clamp(static_cast<int>(conf->introStyle), 0, 2);
    g_introActive = true;
    g_introWaitReady = true;
    g_introStartMs = GetTickCount64();
}

void CockpitBridge::NotifyKeyboardWake() {
    if (conf && fxhl) {
        bool hasDedicated = fxhl->HasDedicatedKeyboardDevice();
        for (auto it = g_lastSentRgb.begin(); it != g_lastSentRgb.end(); ) {
            WORD pid = LOWORD(it->first);
            WORD lid = HIWORD(it->first);
            AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(pid);
            bool eraseEntry = false;
            if (!dev || !dev->dev) {
                eraseEntry = true;
            } else if (FXHelper::IsKeyboardDevice(*dev)) {
                eraseEntry = true;
            } else if (!hasDedicated) {
                auto* lmap = conf->afx_dev.GetMappingByDev(dev, lid);
                if (lmap && FXHelper::IsKeyboardLightName(lmap->name)) {
                    eraseEntry = true;
                }
            }
            if (eraseEntry) {
                it = g_lastSentRgb.erase(it);
            } else {
                ++it;
            }
        }
    } else {
        g_lastSentRgb.clear();
    }
    g_forceFullSoftwareFrame = true;
}

void CockpitBridge::StartKeyboardIdleFadeOut(DWORD durationMs) {
    if (!conf || !fxhl || !conf->lightsOn || !conf->stateOn) return;
    if (!conf->activeProfile) {
        fxhl->SetKeyboardIdleOff(true);
        return;
    }
    if (g_kbdFade.mode == KbdFadeMode::FadingOut || g_kbdFade.mode == KbdFadeMode::Off) return;

    double fromLvl = (g_kbdFade.mode == KbdFadeMode::FadingIn)
        ? std::clamp(g_kbdFade.currentLevel, 0.05, 1.0)
        : 1.0;
    DWORD minDur = (std::min)(static_cast<DWORD>(250), durationMs);
    DWORD dur = std::clamp<DWORD>(
        static_cast<DWORD>(std::lround(static_cast<double>(durationMs) * fromLvl)),
        minDur, durationMs);

    g_kbdFade.mode = KbdFadeMode::FadingOut;
    g_kbdFade.startMs = GetTickCount64();
    g_kbdFade.durationMs = dur;
    g_kbdFade.startLevel = fromLvl;
    g_kbdFade.currentLevel = fromLvl;
    g_kbdFade.forceNextFrame = true;
    g_kbdFade.lastLegacyStepMs = 0;
    g_kbdFade.lastHwQuantStep.clear();
    g_kbdFade.lastHwStepMs.clear();

    fxhl->kbdIdleSleeping.store(true, std::memory_order_release);
    fxhl->kbdIdleFading.store(true, std::memory_order_release);
    CockpitBridge::StepAnimatedEffects();
}

void CockpitBridge::StartKeyboardIdleFadeIn(DWORD durationMs) {
    if (!conf || !fxhl) {
        g_kbdFade.mode = KbdFadeMode::Awake;
        g_kbdFade.startLevel = 1.0;
        g_kbdFade.currentLevel = 1.0;
        g_kbdFade.forceNextFrame = false;
        return;
    }
    if (!conf->lightsOn || !conf->stateOn || !conf->activeProfile) {
        CancelKeyboardIdleFade(false);
        return;
    }

    bool wasFullyOff = (g_kbdFade.mode == KbdFadeMode::Off) || fxhl->IsKeyboardIdleOff();
    if (!wasFullyOff && g_kbdFade.mode != KbdFadeMode::FadingOut) {
        fxhl->kbdIdleSleeping.store(false, std::memory_order_release);
        return;
    }

    if (wasFullyOff) {
        fxhl->PrepareKeyboardFadeIn();
        NotifyKeyboardWake();
        g_kbdFade.startLevel = 0.0;
        g_kbdFade.currentLevel = 0.0;
        g_kbdFade.durationMs = durationMs;
    } else {
        fxhl->kbdIdleSleeping.store(false, std::memory_order_release);
        double cur = std::clamp(g_kbdFade.currentLevel, 0.0, 0.99);
        g_kbdFade.startLevel = cur;
        g_kbdFade.currentLevel = cur;
        DWORD minDur = (std::min)(static_cast<DWORD>(100), durationMs);
        g_kbdFade.durationMs = std::clamp<DWORD>(
            static_cast<DWORD>(std::lround(static_cast<double>(durationMs) * (1.0 - cur))),
            minDur, durationMs);
    }

    g_kbdFade.mode = KbdFadeMode::FadingIn;
    g_kbdFade.startMs = GetTickCount64();
    g_kbdFade.forceNextFrame = true;
    g_kbdFade.lastLegacyStepMs = 0;
    g_kbdFade.lastHwQuantStep.clear();
    g_kbdFade.lastHwStepMs.clear();
    fxhl->kbdIdleFading.store(true, std::memory_order_release);
    CockpitBridge::StepAnimatedEffects();
}

void CockpitBridge::CancelKeyboardIdleFade(bool restoreImmediately) {
    KbdFadeMode prevMode = g_kbdFade.mode;
    g_kbdFade.mode = KbdFadeMode::Awake;
    g_kbdFade.startLevel = 1.0;
    g_kbdFade.currentLevel = 1.0;
    g_kbdFade.forceNextFrame = false;
    g_kbdFade.lastLegacyStepMs = 0;
    g_kbdFade.lastHwQuantStep.clear();
    g_kbdFade.lastHwStepMs.clear();
    if (!fxhl) return;

    bool wasOff = fxhl->IsKeyboardIdleOff();
    bool wasFading = fxhl->IsKeyboardIdleFading() || prevMode == KbdFadeMode::FadingOut || prevMode == KbdFadeMode::FadingIn;
    fxhl->kbdIdleFading.store(false, std::memory_order_release);
    fxhl->kbdIdleSleeping.store(false, std::memory_order_release);

    if (restoreImmediately) {
        if (wasOff) {
            fxhl->SetKeyboardIdleOff(false);
            NotifyKeyboardWake();
        } else if (wasFading && conf && conf->lightsOn && conf->stateOn) {
            for (auto& dev : conf->afx_dev.fxdevs) {
                if (!dev.present || !dev.dev) continue;
                if (FXHelper::IsKeyboardDevice(dev) && UsesHwBrightnessFade(dev)) {
                    LightQueryElement brEl{ 0, 2, 2 };
                    fxhl->QueryCommand(dev.pid, brEl);
                }
            }
            NotifyKeyboardWake();
            fxhl->RefreshKeyboardOnly(false);
        }
    } else {
        fxhl->kbdIdleOff.store(false, std::memory_order_release);
        if (wasOff || wasFading) {
            NotifyKeyboardWake();
        }
    }
}

void CockpitBridge::NotifyKeyPress(unsigned long vkCode) {
    ULONGLONG nowMs = GetTickCount64();
    if (vkCode == g_lastDropVk && (nowMs - g_lastDropTick) < 110) return;
    g_lastDropVk = vkCode;
    g_lastDropTick = nowMs;

    double kx = 0.5, ky = 0.5;
    VkToKeyXY(static_cast<DWORD>(vkCode), kx, ky);

    std::unique_lock<std::mutex> lock(g_dropMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    g_waterDrops.erase(
        std::remove_if(g_waterDrops.begin(), g_waterDrops.end(),
            [nowMs](const WaterDrop& d) { return (nowMs - d.startMs) > 2200; }),
        g_waterDrops.end());
    if (g_waterDrops.size() >= 12) {
        g_waterDrops.erase(g_waterDrops.begin());
    }
    g_waterDrops.push_back({ kx, ky, nowMs });
}

bool CockpitBridge::IsWavesModeActive() {
    if (!conf || !conf->lightsOn || !conf->stateOn || !conf->activeProfile) return false;
    if (conf->wavesMode) return true;
    conf->modifyProfile.lockRead();
    bool active = false;
    for (const auto& ls : conf->activeProfile->lightsets) {
        if (!ls.color.empty() && ls.color[0].type == EFFECT_SUMMER) {
            active = true;
            break;
        }
    }
    conf->modifyProfile.unlockRead();
    return active;
}

static void GetGlyph5x5(char ch, unsigned char outRows[5]) {
    unsigned char uc = static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(ch)));
    static const unsigned char kAlpha[26][5] = {
        { 0x0E, 0x11, 0x1F, 0x11, 0x11 }, // A
        { 0x1E, 0x11, 0x1E, 0x11, 0x1E }, // B
        { 0x0E, 0x10, 0x10, 0x10, 0x0E }, // C
        { 0x1C, 0x12, 0x11, 0x12, 0x1C }, // D
        { 0x1F, 0x10, 0x1E, 0x10, 0x1F }, // E
        { 0x1F, 0x10, 0x1E, 0x10, 0x10 }, // F
        { 0x0E, 0x10, 0x13, 0x11, 0x0E }, // G
        { 0x11, 0x11, 0x1F, 0x11, 0x11 }, // H
        { 0x1F, 0x04, 0x04, 0x04, 0x1F }, // I
        { 0x07, 0x02, 0x02, 0x12, 0x0C }, // J
        { 0x11, 0x12, 0x1C, 0x12, 0x11 }, // K
        { 0x10, 0x10, 0x10, 0x10, 0x1F }, // L
        { 0x11, 0x1B, 0x15, 0x11, 0x11 }, // M
        { 0x11, 0x19, 0x15, 0x13, 0x11 }, // N
        { 0x0E, 0x11, 0x11, 0x11, 0x0E }, // O
        { 0x1E, 0x11, 0x1E, 0x10, 0x10 }, // P
        { 0x0E, 0x11, 0x15, 0x12, 0x0D }, // Q
        { 0x1E, 0x11, 0x1E, 0x12, 0x11 }, // R
        { 0x0F, 0x10, 0x0E, 0x01, 0x1E }, // S
        { 0x1F, 0x04, 0x04, 0x04, 0x04 }, // T
        { 0x11, 0x11, 0x11, 0x11, 0x0E }, // U
        { 0x11, 0x11, 0x11, 0x0A, 0x04 }, // V
        { 0x11, 0x11, 0x15, 0x1B, 0x11 }, // W
        { 0x11, 0x0A, 0x04, 0x0A, 0x11 }, // X
        { 0x11, 0x0A, 0x04, 0x04, 0x04 }, // Y
        { 0x1F, 0x02, 0x04, 0x08, 0x1F }  // Z
    };
    static const unsigned char kDigits[10][5] = {
        { 0x0E, 0x13, 0x15, 0x19, 0x0E }, // 0
        { 0x04, 0x0C, 0x04, 0x04, 0x0E }, // 1
        { 0x1E, 0x01, 0x0E, 0x10, 0x1F }, // 2
        { 0x1E, 0x01, 0x0E, 0x01, 0x1E }, // 3
        { 0x11, 0x11, 0x1F, 0x01, 0x01 }, // 4
        { 0x1F, 0x10, 0x1E, 0x01, 0x1E }, // 5
        { 0x0F, 0x10, 0x1E, 0x11, 0x0E }, // 6
        { 0x1F, 0x01, 0x02, 0x04, 0x04 }, // 7
        { 0x0E, 0x11, 0x0E, 0x11, 0x0E }, // 8
        { 0x0E, 0x11, 0x0F, 0x01, 0x1E }  // 9
    };
    if (uc >= 'A' && uc <= 'Z') {
        for (int r = 0; r < 5; ++r) outRows[r] = kAlpha[uc - 'A'][r];
    } else if (uc >= '0' && uc <= '9') {
        for (int r = 0; r < 5; ++r) outRows[r] = kDigits[uc - '0'][r];
    } else if (uc == '-') {
        outRows[0] = 0x00; outRows[1] = 0x00; outRows[2] = 0x1F; outRows[3] = 0x00; outRows[4] = 0x00;
    } else if (uc == '_') {
        outRows[0] = 0x00; outRows[1] = 0x00; outRows[2] = 0x00; outRows[3] = 0x00; outRows[4] = 0x1F;
    } else if (uc == '!') {
        outRows[0] = 0x04; outRows[1] = 0x04; outRows[2] = 0x04; outRows[3] = 0x00; outRows[4] = 0x04;
    } else if (uc == '.') {
        outRows[0] = 0x00; outRows[1] = 0x00; outRows[2] = 0x00; outRows[3] = 0x00; outRows[4] = 0x04;
    } else if (uc == '+') {
        outRows[0] = 0x00; outRows[1] = 0x04; outRows[2] = 0x0E; outRows[3] = 0x04; outRows[4] = 0x00;
    } else {
        for (int r = 0; r < 5; ++r) outRows[r] = 0x00;
    }
}

static bool SampleBannerTextPixel(int col, int row, double scrollCol, const std::string& text) {
    if (col < 0 || col > 19 || row < 0 || row > 4 || text.empty()) return false;
    int totalCols = static_cast<int>(text.size()) * 6 - 1;
    int relCol = static_cast<int>(std::lround(col - scrollCol));
    if (relCol < 0 || relCol >= totalCols) return false;
    int chIdx = relCol / 6;
    int glyphCol = relCol % 6;
    if (glyphCol >= 5 || chIdx < 0 || chIdx >= static_cast<int>(text.size())) return false;
    unsigned char rows[5]{};
    GetGlyph5x5(text[chIdx], rows);
    return ((rows[row] >> (4 - glyphCol)) & 1) != 0;
}

static bool IsLowBatteryWordKey(byte lid) {
    // Crisp 4-row alphanumeric layout for "LOW" on staggered ANSI Darfon keyboards (Rows 1-4):
    //   L: 1 (21), Q (42), A (62), Z (83), X (84)
    //   O: 4 (24), 5 (25), 6 (26), R (45), Y (47), F (65), H (67), V (86), B (87), N (88)
    //   W: 8 (28), = (32), I (49), P (51), ] (53), K (69), ' (72), , (90), / (92)
    switch (lid) {
    case 21: case 42: case 62: case 83: case 84:
    case 24: case 25: case 26: case 45: case 47: case 65: case 67: case 86: case 87: case 88:
    case 28: case 32: case 49: case 51: case 53: case 69: case 72: case 90: case 92:
        return true;
    default:
        return false;
    }
}

static void GetChassisV4XY(byte lid, double& nx, double& ny) {
    if (lid <= 30) {
        nx = static_cast<double>(lid) / 30.0;
        ny = 0.0;
    } else if (lid >= 35 && lid <= 44) {
        nx = static_cast<double>(lid - 35) / 9.0;
        ny = 1.0;
    } else if (lid == 31) {
        nx = 0.5; ny = 0.2;
    } else if (lid == 32) {
        nx = 0.5; ny = 0.35;
    } else if (lid == 33) {
        nx = 0.85; ny = 0.5;
    } else if (lid == 34) {
        nx = 0.15; ny = 0.5;
    } else {
        nx = 0.5; ny = 0.5;
    }
}

static int SampleAlienheadPixel(int col, int row) {
    // Returns 0 = background, 1 = head silhouette, 2 = glowing eyes
    // Centered across cols 6..12 (7 cols) x rows 0..5 (6 rows)
    int lc = col - 6;
    if (lc < 0 || lc > 6 || row < 0 || row > 5) return 0;
    static const unsigned char kHead[6][7] = {
        { 0, 1, 1, 1, 1, 1, 0 },
        { 1, 1, 1, 1, 1, 1, 1 },
        { 1, 2, 2, 1, 2, 2, 1 },
        { 1, 1, 2, 1, 2, 1, 1 },
        { 0, 1, 1, 1, 1, 1, 0 },
        { 0, 0, 1, 1, 1, 0, 0 }
    };
    return kHead[row][lc];
}

void CockpitBridge::StepAnimatedEffects() {
    if (!conf || !fxhl || !conf->lightsOn || !conf->stateOn || !conf->activeProfile) {
        if (fxhl) {
            fxhl->softwareOverrideActive.store(false, std::memory_order_release);
            fxhl->kbdIdleFading.store(false, std::memory_order_release);
            fxhl->kbdIdleSleeping.store(false, std::memory_order_release);
        }
        g_introActive = false;
        g_introWaitReady = false;
        g_kbdFade.mode = KbdFadeMode::Awake;
        g_kbdFade.startLevel = 1.0;
        g_kbdFade.currentLevel = 1.0;
        g_kbdFade.forceNextFrame = false;
        g_kbdFade.lastLegacyStepMs = 0;
        g_kbdFade.lastHwQuantStep.clear();
        g_kbdFade.lastHwStepMs.clear();
        return;
    }
    if (g_probeActive) return;

    const bool kbdIdleOff = fxhl->IsKeyboardIdleOff();
    const bool kbdIdleSuppress = kbdIdleOff || (g_kbdFade.mode == KbdFadeMode::FadingOut);

    auto sameFrame = [](const AlienFX_SDK::Afx_action& a, const AlienFX_SDK::Afx_action& b) -> bool {
        return a.r == b.r && a.g == b.g && a.b == b.b;
    };

    ULONGLONG nowMs = GetTickCount64();
    double nowSec = static_cast<double>(nowMs) / 1000.0;

    if (g_introActive) {
        if (g_introWaitReady) {
            bool deviceBusy = false;
            for (const auto& dev : conf->afx_dev.fxdevs) {
                if (!dev.present || !dev.dev) continue;
                if (kbdIdleOff && FXHelper::IsKeyboardDevice(dev)) continue;
                if (dev.dev->version != AlienFX_SDK::API_V5 &&
                    dev.dev->version != AlienFX_SDK::API_ACPI) {
                    continue;
                }
                fxhl->modifyQuery.lockRead();
                auto qIt = fxhl->devLightQuery.find(dev.pid);
                bool cmdBusy = (qIt != fxhl->devLightQuery.end()) ? qIt->second.busy : false;
                size_t qSize = (qIt != fxhl->devLightQuery.end()) ? qIt->second.lightQuery.size() : 0;
                int pending = (qIt != fxhl->devLightQuery.end()) ? qIt->second.pendingUpdates : 0;
                HANDLE hEvt = (qIt != fxhl->devLightQuery.end()) ? qIt->second.haveNewElement : nullptr;
                fxhl->modifyQuery.unlockRead();
                if (cmdBusy || qSize > 0 || pending > 0) {
                    if (hEvt) SetEvent(hEvt);
                    deviceBusy = true;
                }
            }
            if (deviceBusy) {
                g_introStartMs = nowMs;
                return;
            }
            g_introWaitReady = false;
            g_introStartMs = nowMs;
        }

        ULONGLONG elapsed = (nowMs >= g_introStartMs) ? (nowMs - g_introStartMs) : 0;
        static const double kIntroSpeedMult[5] = { 1.80, 1.35, 1.00, 0.68, 0.45 };
        int spdIdx = std::clamp(static_cast<int>(conf->introSpeed), 0, 4);
        std::string bannerText = (g_activeIntroStyle == 2 && !conf->introText.empty()) ? conf->introText : "COCKPIT";
        if (bannerText.size() > 10) bannerText.resize(10);
        double baseDurMs = (g_activeIntroStyle >= 1)
            ? (2200.0 + static_cast<double>(bannerText.size()) * 230.0)
            : 2600.0;
        double durMs = baseDurMs * kIntroSpeedMult[spdIdx];
        double p = static_cast<double>(elapsed) / durMs;
        if (p < 1.0) {
            bool introUpdated = false;
            bool anyIntroSkipped = false;
            for (const auto& dev : conf->afx_dev.fxdevs) {
                if (!dev.present || !dev.dev) continue;
                if (kbdIdleOff && FXHelper::IsKeyboardDevice(dev)) continue;
                if (dev.dev->version != AlienFX_SDK::API_V5 &&
                    dev.dev->version != AlienFX_SDK::API_ACPI) {
                    continue;
                }
                fxhl->modifyQuery.lockRead();
                auto qIt = fxhl->devLightQuery.find(dev.pid);
                size_t qSize = (qIt != fxhl->devLightQuery.end()) ? qIt->second.lightQuery.size() : 0;
                int pending = (qIt != fxhl->devLightQuery.end()) ? qIt->second.pendingUpdates : 0;
                HANDLE hEvt = (qIt != fxhl->devLightQuery.end()) ? qIt->second.haveNewElement : nullptr;
                fxhl->modifyQuery.unlockRead();
                if ((qSize > 0 || pending > 0) && hEvt) SetEvent(hEvt);
                if (pending >= 2 || qSize > 250) {
                    anyIntroSkipped = true;
                    continue;
                }

                for (const auto& l : dev.lights) {
                    if (l.flags & ALIENFX_FLAG_POWER) continue;
                    double nx = 0.0, ny = 0.0;
                    GetDarfonKeyXY(static_cast<byte>(l.lightid), nx, ny);

                    AlienFX_SDK::Afx_action frame{};
                    frame.type = AlienFX_SDK::AlienFX_A_Color;

                    if (g_activeIntroStyle >= 1) {
                        int col = static_cast<int>(std::lround(nx * 19.0));
                        int row = static_cast<int>(std::lround(ny * 5.0));
                        if (p < 0.72) {
                            double sp = p / 0.72;
                            double totalCols = static_cast<double>(bannerText.size() * 6 - 1);
                            double scrollCol = 20.0 - sp * (20.0 + totalCols);
                            bool lit = SampleBannerTextPixel(col, row, scrollCol, bannerText);
                            double scanBar = (row == 5) ? (0.35 + 0.65 * (0.5 + 0.5 * std::sin(p * 18.0 - col * 0.45))) : 0.0;
                            if (lit) {
                                double hue = 185.0 + 95.0 * (nx * 0.7 + sp * 0.3);
                                HsvToRgb(hue, 0.90, 1.0, frame.r, frame.g, frame.b);
                            } else if (scanBar > 0.0) {
                                HsvToRgb(205.0, 0.95, 0.32 * scanBar, frame.r, frame.g, frame.b);
                            } else {
                                frame.r = 2; frame.g = 8; frame.b = 20;
                            }
                        } else {
                            double ep = (p - 0.72) / 0.28;
                            double pulse = std::sin(ep * 3.14159265);
                            int cell = SampleAlienheadPixel(col, row);
                            if (cell == 2) {
                                frame.r = static_cast<byte>(std::lround(215.0 * pulse));
                                frame.g = static_cast<byte>(std::lround(252.0 * pulse));
                                frame.b = static_cast<byte>(std::lround(255.0 * pulse));
                            } else if (cell == 1) {
                                frame.r = static_cast<byte>(std::lround(36.0 * pulse));
                                frame.g = static_cast<byte>(std::lround(200.0 * pulse));
                                frame.b = static_cast<byte>(std::lround(255.0 * pulse));
                            } else {
                                double distCenter = std::hypot(nx - 0.5, ny - 0.5);
                                double ring = std::exp(-((distCenter - ep * 0.75) * (distCenter - ep * 0.75)) / 0.015);
                                frame.r = static_cast<byte>(std::lround(95.0 * ring * (1.0 - ep)));
                                frame.g = static_cast<byte>(std::lround(20.0 * ring * (1.0 - ep)));
                                frame.b = static_cast<byte>(std::lround(170.0 * ring * (1.0 - ep)));
                            }
                        }
                    } else {
                        double sweepX = (p < 0.65)
                            ? ((p / 0.65) * 1.45 - 0.2)
                            : (1.25 - ((p - 0.65) / 0.35) * 1.45);
                        double d = std::fabs((nx * 0.88 + ny * 0.22) - sweepX);
                        double beam = std::exp(-(d * d) / 0.02);
                        double tail = 0.22 * (1.0 - p) * (0.5 + 0.5 * std::sin(p * 12.0 + nx * 4.5));
                        double v = std::clamp(beam + tail, 0.0, 1.0);
                        double hue = 185.0 + 95.0 * std::sin(p * 6.2831853 + nx * 2.4);
                        HsvToRgb(hue, 0.92, v, frame.r, frame.g, frame.b);
                    }

                    DWORD lgh = MAKELONG(dev.pid, l.lightid);
                    auto lastIt = g_lastSentRgb.find(lgh);
                    if (!g_forceFullSoftwareFrame && lastIt != g_lastSentRgb.end() && sameFrame(lastIt->second, frame)) {
                        continue;
                    }
                    g_lastSentRgb[lgh] = frame;
                    std::vector<AlienFX_SDK::Afx_action> acts{ frame };
                    fxhl->SetLight(lgh, &acts);
                    introUpdated = true;
                }
            }
            if (introUpdated) {
                fxhl->QueryUpdate();
            }
            if (!anyIntroSkipped && g_forceFullSoftwareFrame) {
                g_forceFullSoftwareFrame = false;
            }
            return;
        }
        g_introActive = false;
        g_introWaitReady = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        g_forceFullSoftwareFrame = true;
        BeginCrossfade(650);
    }

    bool isFading = g_crossfade.active;
    double fadeT = 1.0;
    if (isFading) {
        ULONGLONG elapsed = (nowMs >= g_crossfade.startMs) ? (nowMs - g_crossfade.startMs) : 0;
        double rawT = (g_crossfade.durationMs > 0)
            ? std::clamp(static_cast<double>(elapsed) / static_cast<double>(g_crossfade.durationMs), 0.0, 1.0)
            : 1.0;
        double inv = 1.0 - rawT;
        fadeT = 1.0 - (inv * inv * inv);
    }

    bool kbdFadeActive = (g_kbdFade.mode == KbdFadeMode::FadingOut || g_kbdFade.mode == KbdFadeMode::FadingIn);
    bool kbdFadeOutFinishing = false;
    bool kbdFadeInFinishing = false;
    double kbdFadeLevel = (g_kbdFade.mode == KbdFadeMode::Off || kbdIdleOff) ? 0.0 : 1.0;
    if (g_kbdFade.mode == KbdFadeMode::FadingOut) {
        ULONGLONG fElapsed = (nowMs >= g_kbdFade.startMs) ? (nowMs - g_kbdFade.startMs) : 0;
        double u = (g_kbdFade.durationMs > 0)
            ? std::clamp(static_cast<double>(fElapsed) / static_cast<double>(g_kbdFade.durationMs), 0.0, 1.0)
            : 1.0;
        double eased = 0.5 * (1.0 + std::cos(u * 3.141592653589793));
        kbdFadeLevel = (u >= 1.0) ? 0.0 : (g_kbdFade.startLevel * eased);
        g_kbdFade.currentLevel = kbdFadeLevel;
        kbdFadeOutFinishing = (u >= 1.0);
    } else if (g_kbdFade.mode == KbdFadeMode::FadingIn) {
        ULONGLONG fElapsed = (nowMs >= g_kbdFade.startMs) ? (nowMs - g_kbdFade.startMs) : 0;
        double u = (g_kbdFade.durationMs > 0)
            ? std::clamp(static_cast<double>(fElapsed) / static_cast<double>(g_kbdFade.durationMs), 0.0, 1.0)
            : 1.0;
        double inv = 1.0 - u;
        double eased = 1.0 - (inv * inv * inv);
        kbdFadeLevel = (u >= 1.0) ? 1.0 : (g_kbdFade.startLevel + (1.0 - g_kbdFade.startLevel) * eased);
        g_kbdFade.currentLevel = kbdFadeLevel;
        kbdFadeInFinishing = (u >= 1.0);
    }
    const bool kbdFadeFinalFrame = kbdFadeOutFinishing || kbdFadeInFinishing;
    const double kbdRgbScale = (kbdFadeLevel <= 0.0) ? 0.0
        : (kbdFadeLevel >= 1.0 ? 1.0
        : (conf->gammaCorrection ? kbdFadeLevel : std::pow(kbdFadeLevel, 1.65)));
    const bool hasDedicatedKbd = fxhl->HasDedicatedKeyboardDevice();

    // Snapshot active water drops outside lock so global Waves Mode stays zero-contention
    static bool s_lowBattActive = false;
    static bool s_lowBattIsPreview = false;
    static ULONGLONG s_lowBattStartMs = 0;
    static ULONGLONG s_lastLowBattTriggerMs = 0;
    static ULONGLONG s_lastPowerPollMs = 0;
    static bool s_lowBattCondition = false;

    if (g_lowBattPreviewActive) {
        g_lowBattPreviewActive = false;
        s_lowBattIsPreview = true;
        s_lowBattActive = true;
        fxhl->softwareOverrideActive.store(true, std::memory_order_release);
        s_lowBattStartMs = g_lowBattPreviewStartMs ? g_lowBattPreviewStartMs : nowMs;
        g_lastSentRgb.clear();
        g_forceFullSoftwareFrame = true;
    } else if (conf->lowBatteryAlert) {
        if (s_lastPowerPollMs == 0 || (nowMs - s_lastPowerPollMs) >= 2000) {
            s_lastPowerPollMs = nowMs;
            SYSTEM_POWER_STATUS sps{};
            if (GetSystemPowerStatus(&sps)) {
                s_lowBattCondition = (sps.ACLineStatus == 0 && sps.BatteryLifePercent < 30 && sps.BatteryLifePercent != 255);
            }
        }
        if (!kbdIdleSuppress && s_lowBattCondition && !s_lowBattActive &&
            (s_lastLowBattTriggerMs == 0 || (nowMs - s_lastLowBattTriggerMs) >= 300000)) {
            s_lowBattIsPreview = false;
            s_lowBattActive = true;
            fxhl->softwareOverrideActive.store(true, std::memory_order_release);
            s_lowBattStartMs = nowMs;
            s_lastLowBattTriggerMs = nowMs;
            g_lastSentRgb.clear();
            g_forceFullSoftwareFrame = true;
        }
    } else if (!s_lowBattIsPreview) {
        if (s_lowBattActive) {
            fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        }
        s_lowBattActive = false;
        s_lowBattCondition = false;
    }

    if (s_lowBattActive && !s_lowBattIsPreview && kbdIdleSuppress) {
        s_lowBattActive = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
    }

    if (s_lowBattActive) {
        ULONGLONG elapsed = (nowMs >= s_lowBattStartMs) ? (nowMs - s_lowBattStartMs) : 0;
        if (elapsed < 2000) {
            bool blinkOn = ((elapsed / 333) % 2) == 0;
            bool battUpdated = false;
            for (const auto& dev : conf->afx_dev.fxdevs) {
                if (!dev.present || !dev.dev) continue;
                if (kbdIdleOff && FXHelper::IsKeyboardDevice(dev)) continue;
                if (dev.dev->version != AlienFX_SDK::API_V5 &&
                    dev.dev->version != AlienFX_SDK::API_ACPI) {
                    continue;
                }
                fxhl->modifyQuery.lockRead();
                auto qIt = fxhl->devLightQuery.find(dev.pid);
                size_t qSize = (qIt != fxhl->devLightQuery.end()) ? qIt->second.lightQuery.size() : 0;
                int pending = (qIt != fxhl->devLightQuery.end()) ? qIt->second.pendingUpdates : 0;
                HANDLE hEvt = (qIt != fxhl->devLightQuery.end()) ? qIt->second.haveNewElement : nullptr;
                fxhl->modifyQuery.unlockRead();
                if ((qSize > 0 || pending > 0) && hEvt) SetEvent(hEvt);
                if (pending >= 2 || qSize > 250) continue;

                bool isPerKeyDarfon = (dev.vid == 0x0D62) || (dev.lights.size() >= 80);
                for (const auto& l : dev.lights) {
                    if (l.flags & ALIENFX_FLAG_POWER) continue;
                    bool lit = isPerKeyDarfon ? IsLowBatteryWordKey(static_cast<byte>(l.lightid)) : true;

                    AlienFX_SDK::Afx_action frame{};
                    frame.type = AlienFX_SDK::AlienFX_A_Color;
                    if (blinkOn && lit) {
                        frame.r = 255; frame.g = 0; frame.b = 12;
                    } else {
                        frame.r = 0; frame.g = 0; frame.b = 0;
                    }

                    DWORD lgh = MAKELONG(dev.pid, l.lightid);
                    auto lastIt = g_lastSentRgb.find(lgh);
                    if (g_forceFullSoftwareFrame || lastIt == g_lastSentRgb.end() || !sameFrame(lastIt->second, frame)) {
                        g_lastSentRgb[lgh] = frame;
                        std::vector<AlienFX_SDK::Afx_action> acts{ frame };
                        fxhl->SetLight(lgh, &acts);
                        battUpdated = true;
                    }
                }
            }
            if (battUpdated) fxhl->QueryUpdate();
            g_forceFullSoftwareFrame = false;
            return;
        }
        s_lowBattActive = false;
        s_lowBattIsPreview = false;
        fxhl->softwareOverrideActive.store(false, std::memory_order_release);
        g_crossfade.active = false;
        g_crossfade.prevColors.clear();
        g_lastSentRgb.clear();
        g_forceFullSoftwareFrame = true;
        for (const auto& dev : conf->afx_dev.fxdevs) {
            if (!dev.present || !dev.dev) continue;
            if (dev.dev->version != AlienFX_SDK::API_V5 &&
                dev.dev->version != AlienFX_SDK::API_ACPI) {
                continue;
            }
            std::vector<AlienFX_SDK::Afx_action> offActs{ { AlienFX_SDK::AlienFX_A_Color, 0, 0, 0, 0, 0 } };
            for (const auto& l : dev.lights) {
                if (l.flags & ALIENFX_FLAG_POWER) continue;
                fxhl->SetLight(MAKELONG(dev.pid, l.lightid), &offActs);
            }
        }
        fxhl->deferV5Refresh = false;
        fxhl->ClearAndRefresh(true);
    }

    std::vector<WaterDrop> dropsSnapshot;
    {
        std::lock_guard<std::mutex> lock(g_dropMutex);
        g_waterDrops.erase(
            std::remove_if(g_waterDrops.begin(), g_waterDrops.end(),
                [nowMs](const WaterDrop& d) { return (nowMs - d.startMs) > 2200; }),
            g_waterDrops.end());
        dropsSnapshot = g_waterDrops;
    }

    static bool s_hadActiveDrops = false;
    bool wavesEnabled = (conf->wavesMode != 0);
    bool hasDrops = wavesEnabled && !dropsSnapshot.empty();
    bool settleWaves = wavesEnabled && !hasDrops && s_hadActiveDrops;
    bool needWavePass = hasDrops || settleWaves;

    auto computeWaveEnergy = [&](double nx, double ny, double speedNorm) -> double {
        double waveEnergy = 0.0;
        for (const auto& drop : dropsSnapshot) {
            double ageSec = static_cast<double>(nowMs - drop.startMs) / 1000.0;
            if (ageSec < 0.0 || ageSec > 1.85) continue;
            double dist = std::hypot((nx - drop.x) * 1.85, (ny - drop.y));
            double radius = ageSec * (0.72 + speedNorm * 0.85);
            double env = 1.0 - std::clamp(ageSec / 1.85, 0.0, 1.0);
            env *= env;
            double ring1 = std::exp(-((dist - radius) * (dist - radius)) / 0.032);
            double ring2 = (radius > 0.28)
                ? 0.45 * std::exp(-((dist - (radius - 0.28)) * (dist - (radius - 0.28))) / 0.025)
                : 0.0;
            double splash = (ageSec < 0.25 && dist < 0.22)
                ? (1.0 - ageSec / 0.25) * (1.0 - dist / 0.22)
                : 0.0;
            waveEnergy += (ring1 + ring2 + splash) * env;
        }
        return std::clamp(waveEnergy, 0.0, 1.0);
    };

    double wbScale = std::clamp(static_cast<double>(conf->wavesBrightness), 10.0, 100.0) / 100.0;
    AlienFX_SDK::Afx_action waveCrest{};
    waveCrest.type = AlienFX_SDK::AlienFX_A_Color;
    waveCrest.r = static_cast<byte>(std::lround(((conf->wavesColor >> 16) & 0xFF) * wbScale));
    waveCrest.g = static_cast<byte>(std::lround(((conf->wavesColor >> 8) & 0xFF) * wbScale));
    waveCrest.b = static_cast<byte>(std::lround((conf->wavesColor & 0xFF) * wbScale));

    static ULONGLONG s_lastV4FrameMs = 0;
    bool allowV4Frame = (nowMs - s_lastV4FrameMs) >= 34;
    bool v4FrameSent = false;
    double rearElapsedSec = (g_rearAnimEpochMs > 0 && nowMs >= g_rearAnimEpochMs)
        ? static_cast<double>(nowMs - g_rearAnimEpochMs) / 1000.0
        : nowSec;

    bool anyUpdated = false;
    bool anyDevSkipped = false;
    bool kbdDevSkipped = false;
    bool finalSettleFrame = (isFading && fadeT >= 1.0) || settleWaves;
    bool allowLegacyKbdStep = !g_kbdFade.lastLegacyStepMs || (nowMs - g_kbdFade.lastLegacyStepMs) >= 65 ||
                              kbdFadeFinalFrame || g_kbdFade.forceNextFrame;
    bool legacyKbdSent = false;

    if (kbdFadeActive) {
        int baseBr = conf->stateDimmed ? static_cast<int>(conf->dimmingPower) : static_cast<int>(conf->fullPower);
        int rawBr = std::clamp(static_cast<int>(std::lround(static_cast<double>(baseBr) * kbdFadeLevel)), 0, 255);
        for (const auto& dev : conf->afx_dev.fxdevs) {
            if (!dev.present || !dev.dev) continue;
            if (!FXHelper::IsKeyboardDevice(dev) || !UsesHwBrightnessFade(dev)) continue;
            int scaleMax = (dev.dev->version == AlienFX_SDK::API_V8) ? 10
                         : ((dev.dev->version == AlienFX_SDK::API_ACPI) ? 15 : 255);
            int quant = (dev.dev->version == AlienFX_SDK::API_ACPI)
                ? ((rawBr * 15) / 255)
                : ((((rawBr * static_cast<int>(dev.brightness)) / 255) * scaleMax) / 255);
            bool sendHw = kbdFadeFinalFrame || !g_kbdFade.lastHwQuantStep.count(dev.pid) ||
                (g_kbdFade.lastHwQuantStep[dev.pid] != quant && (nowMs - g_kbdFade.lastHwStepMs[dev.pid]) >= 45);
            if (sendHw) {
                g_kbdFade.lastHwQuantStep[dev.pid] = quant;
                g_kbdFade.lastHwStepMs[dev.pid] = nowMs;
                LightQueryElement brEl{};
                brEl.light = 0;
                brEl.command = 2;
                brEl.actsize = 3;
                brEl.actions[0].r = static_cast<byte>(rawBr);
                fxhl->QueryCommand(dev.pid, brEl);
            }
        }
    }

    std::unordered_map<WORD, bool> devBusy;
    std::unordered_set<DWORD> updatedLights;

    conf->modifyProfile.lockRead();
    for (const auto& ls : conf->activeProfile->lightsets) {
        if (ls.color.empty()) continue;
        byte effType = ls.color[0].type;
        bool isStaticLs = (effType == AlienFX_SDK::AlienFX_A_Color);
        if (isStaticLs && !isFading && !needWavePass && !kbdFadeActive) continue;

        AlienFX_SDK::Afx_group* grp = conf->afx_dev.GetGroupById(ls.group);
        if (!grp || grp->lights.empty()) continue;

        const auto& c1 = ls.color[0];
        AlienFX_SDK::Afx_action c2 = (ls.color.size() > 1) ? ls.color[1] : AlienFX_SDK::Afx_action{ 0 };
        AlienFX_SDK::Afx_action c3 = (ls.color.size() > 2) ? ls.color[2] : c1;

        double tNorm = std::clamp(static_cast<double>(c1.tempo), 1.0, 100.0) / 100.0;
        double cyclesPerSec = 0.035 + std::pow(tNorm, 1.75) * 0.65;
        double angle = nowSec * cyclesPerSec * 6.283185307179586;
        bool isAurora = (effType == AlienFX_SDK::AlienFX_A_Rainbow && ls.color.size() >= 3);

        for (const auto& gl : grp->lights) {
            AlienFX_SDK::Afx_device* dev = conf->afx_dev.GetDeviceById(gl.did);
            if (!dev || !dev->present || !dev->dev) continue;
            bool isKbdLight = FXHelper::IsKeyboardDevice(*dev);
            if (!isKbdLight && !hasDedicatedKbd) {
                auto* lmap = conf->afx_dev.GetMappingByDev(dev, gl.lid);
                if (lmap && FXHelper::IsKeyboardLightName(lmap->name)) {
                    isKbdLight = true;
                }
            }
            if (kbdIdleOff && isKbdLight) {
                continue;
            }
            if (kbdFadeActive && isKbdLight && UsesHwBrightnessFade(*dev)) {
                continue;
            }
            bool isV4 = (dev->dev->version == AlienFX_SDK::API_V4);
            bool isSwKbd = (dev->dev->version == AlienFX_SDK::API_V5 || dev->dev->version == AlienFX_SDK::API_ACPI);
            bool isLegacyKbdFade = kbdFadeActive && isKbdLight && !isSwKbd;
            if (!isV4 && !isSwKbd && !isLegacyKbdFade) {
                continue;
            }
            if (isLegacyKbdFade) {
                if (!allowLegacyKbdStep) {
                    continue;
                }
            } else if (isV4) {
                if (isStaticLs) {
                    continue;
                }
                if (!allowV4Frame && !finalSettleFrame && !g_forceFullSoftwareFrame) {
                    continue;
                }
            } else if (isStaticLs && !isFading && !needWavePass && !(kbdFadeActive && isKbdLight)) {
                continue;
            }
            // Never drive hardware Power Button indicator in software loop
            if (conf->afx_dev.GetFlags(dev, gl.lid) & ALIENFX_FLAG_POWER) {
                continue;
            }

            auto busyIt = devBusy.find(dev->pid);
            if (busyIt == devBusy.end()) {
                fxhl->modifyQuery.lockRead();
                auto qIt = fxhl->devLightQuery.find(dev->pid);
                size_t qSize = (qIt != fxhl->devLightQuery.end()) ? qIt->second.lightQuery.size() : 0;
                int pending = (qIt != fxhl->devLightQuery.end()) ? qIt->second.pendingUpdates : 0;
                HANDLE hEvt = (qIt != fxhl->devLightQuery.end()) ? qIt->second.haveNewElement : nullptr;
                fxhl->modifyQuery.unlockRead();
                if ((qSize > 0 || pending > 0) && hEvt) {
                    SetEvent(hEvt);
                }
                bool forceThisDev = finalSettleFrame || (kbdFadeFinalFrame && isKbdLight);
                bool skipDev = (isV4 || isLegacyKbdFade)
                    ? ((!forceThisDev && pending >= 1) || (qSize > 64))
                    : ((!forceThisDev && pending >= 2) || (qSize > 250));
                if (skipDev) anyDevSkipped = true;
                busyIt = devBusy.emplace(dev->pid, skipDev).first;
            }
            if (busyIt->second) {
                if (kbdFadeActive && isKbdLight) kbdDevSkipped = true;
                continue;
            }

            double nx = 0.0, ny = 0.0;
            if (isV4) {
                GetChassisV4XY(static_cast<byte>(gl.lid), nx, ny);
            } else {
                GetDarfonKeyXY(static_cast<byte>(gl.lid), nx, ny);
            }
            double barIdx = (isV4 && gl.lid <= 30) ? static_cast<double>(gl.lid) : (nx * 30.0);

            AlienFX_SDK::Afx_action frame{};
            frame.type = AlienFX_SDK::AlienFX_A_Color;

            if (isLegacyKbdFade) {
                frame = c1;
                frame.type = AlienFX_SDK::AlienFX_A_Color;
            } else if (effType == EFFECT_REAR_SCANNER) {
                double scanCycles = 0.14 + std::pow(tNorm, 1.35) * 0.95;
                double scanAngle = rearElapsedSec * scanCycles * 6.283185307179586;
                double scanPos = 15.0 * (1.0 - std::cos(scanAngle));
                double dist = std::fabs(barIdx - scanPos);
                double w = std::exp(-(dist * dist) / (2.0 * 2.15 * 2.15));
                if (w < 0.025) w = 0.0;
                double k = (w > 0.0 && conf->gammaCorrection) ? std::pow(w, 0.65) : w;
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == EFFECT_REAR_COMET) {
                double cometSpeed = 0.22 + std::pow(tNorm, 1.35) * 1.35;
                double head = std::fmod(rearElapsedSec * cometSpeed * 31.0, 31.0);
                double tailDist = std::fmod(head - barIdx + 31.0, 31.0);
                double ahead = std::fmod(barIdx - head + 31.0, 31.0);
                double w = (ahead < 1.5) ? std::exp(-(ahead * ahead) / 0.45) : std::exp(-(tailDist * tailDist) / 14.0);
                if (w < 0.025) w = 0.0;
                double k = (w > 0.0 && conf->gammaCorrection) ? std::pow(w, 0.65) : w;
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == EFFECT_REAR_CONVERGE) {
                double convCycles = 0.16 + std::pow(tNorm, 1.35) * 1.0;
                double radius = 15.0 * (0.5 - 0.5 * std::cos(rearElapsedSec * convCycles * 6.283185307179586));
                double d = std::fabs(std::fabs(barIdx - 15.0) - radius);
                double w = std::exp(-(d * d) / (2.0 * 1.9 * 1.9));
                if (w < 0.025) w = 0.0;
                double k = (w > 0.0 && conf->gammaCorrection) ? std::pow(w, 0.65) : w;
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == EFFECT_REAR_BREATH) {
                double bCycles = 0.12 + std::pow(tNorm, 1.45) * 0.75;
                double k = 0.04 + 0.96 * (0.5 - 0.5 * std::cos(rearElapsedSec * bCycles * 6.283185307179586));
                if (conf->gammaCorrection) k = std::pow(k, 0.75);
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == EFFECT_REAR_MORPH) {
                double mCycles = 0.10 + std::pow(tNorm, 1.45) * 0.70;
                double k = 0.5 - 0.5 * std::cos(rearElapsedSec * mCycles * 6.283185307179586);
                frame = LerpColor(c1, c2, k);
            } else if (effType == EFFECT_REAR_AURORA) {
                double aCycles = 0.10 + std::pow(tNorm, 1.45) * 0.65;
                double aPhase = rearElapsedSec * aCycles * 6.283185307179586;
                double tNormBar = barIdx / 30.0;
                double w1 = 0.5 + 0.5 * std::sin(aPhase + tNormBar * 3.141592653589793);
                double w2 = 0.5 + 0.5 * std::sin(aPhase * 0.7 - tNormBar * 2.4 + 1.5);
                AlienFX_SDK::Afx_action mix12 = LerpColor(c1, c2, w1);
                frame = LerpColor(mix12, c3, w2 * 0.65);
            } else if (isAurora) {
                double posCoord = nx * 2.2 + ny * 0.8;
                double w1 = 0.5 + 0.5 * std::sin(angle + posCoord);
                double w2 = 0.5 + 0.5 * std::sin(angle * 0.67 - nx * 1.7 + ny * 1.1 + 1.9);
                AlienFX_SDK::Afx_action mix12 = LerpColor(c1, c2, w1);
                frame = LerpColor(mix12, c3, w2 * 0.65);
            } else if (effType == EFFECT_SUMMER) {
                double shimmer = 0.48 + 0.09 * (0.5 + 0.5 * std::sin(angle * 0.85 + nx * 3.1 - ny * 2.2));
                AlienFX_SDK::Afx_action waterBase{ 0 };
                waterBase.r = (c1.r > 0 || c1.g > 0 || c1.b > 0) ? c1.r : 42;
                waterBase.g = (c1.r > 0 || c1.g > 0 || c1.b > 0) ? c1.g : 196;
                waterBase.b = (c1.r > 0 || c1.g > 0 || c1.b > 0) ? c1.b : 255;
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, waterBase, shimmer);
                if (!hasDrops && !dropsSnapshot.empty()) {
                    double we = computeWaveEnergy(nx, ny, tNorm);
                    if (we > 0.002) frame = LerpColor(frame, waveCrest, we);
                }
            } else if (effType == AlienFX_SDK::AlienFX_A_Breathing) {
                double k = 0.05 + 0.95 * (0.5 - 0.5 * std::cos(angle));
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == AlienFX_SDK::AlienFX_A_Pulse) {
                double pw = 0.5 - 0.5 * std::cos(angle);
                double k = 0.04 + 0.96 * (pw * pw * pw);
                AlienFX_SDK::Afx_action dark{ 0 };
                frame = LerpColor(dark, c1, k);
            } else if (effType == AlienFX_SDK::AlienFX_A_Morph) {
                double k = 0.5 - 0.5 * std::cos(angle);
                frame = LerpColor(c1, c2, k);
            } else if (effType == AlienFX_SDK::AlienFX_A_Spectrum) {
                double hue = std::fmod(nowSec * cyclesPerSec * 120.0, 360.0);
                HsvToRgb(hue, 1.0, 1.0, frame.r, frame.g, frame.b);
            } else if (effType == AlienFX_SDK::AlienFX_A_Rainbow) {
                double hue = std::fmod(nowSec * cyclesPerSec * 150.0 + nx * 240.0 + ny * 35.0, 360.0);
                HsvToRgb(hue, 1.0, 1.0, frame.r, frame.g, frame.b);
            } else {
                frame = c1;
                frame.type = AlienFX_SDK::AlienFX_A_Color;
            }

            if (!isLegacyKbdFade && hasDrops && !isV4) {
                double we = computeWaveEnergy(nx, ny, 0.5);
                if (we > 0.002) {
                    frame = LerpColor(frame, waveCrest, we);
                }
            }

            if (!isLegacyKbdFade && !isV4 && isFading && fadeT < 1.0) {
                auto pIt = g_crossfade.prevColors.find(gl.lgh);
                AlienFX_SDK::Afx_action prev = (pIt != g_crossfade.prevColors.end()) ? pIt->second : AlienFX_SDK::Afx_action{ 0 };
                frame = LerpColor(prev, frame, fadeT);
            }

            if (kbdFadeActive && isKbdLight) {
                frame.r = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.r * kbdRgbScale)), 0, 255));
                frame.g = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.g * kbdRgbScale)), 0, 255));
                frame.b = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.b * kbdRgbScale)), 0, 255));
            }

            updatedLights.insert(gl.lgh);
            auto lastIt = g_lastSentRgb.find(gl.lgh);
            if (finalSettleFrame || g_forceFullSoftwareFrame ||
                (kbdFadeActive && isKbdLight && (kbdFadeFinalFrame || g_kbdFade.forceNextFrame)) ||
                lastIt == g_lastSentRgb.end() || !sameFrame(lastIt->second, frame)) {
                g_lastSentRgb[gl.lgh] = frame;
                std::vector<AlienFX_SDK::Afx_action> acts{ frame };
                fxhl->SetLight(gl.lgh, &acts);
                anyUpdated = true;
                if (isV4) v4FrameSent = true;
                if (isLegacyKbdFade) legacyKbdSent = true;
            }
        }
    }
    conf->modifyProfile.unlockRead();

    if (v4FrameSent) s_lastV4FrameMs = nowMs;
    if (legacyKbdSent) g_kbdFade.lastLegacyStepMs = nowMs;

    if (needWavePass || isFading || kbdFadeActive) {
        for (const auto& dev : conf->afx_dev.fxdevs) {
            if (!dev.present || !dev.dev) continue;
            bool devIsKbd = FXHelper::IsKeyboardDevice(dev);
            if (kbdIdleOff && devIsKbd) {
                continue;
            }
            if (dev.dev->version != AlienFX_SDK::API_V5 &&
                dev.dev->version != AlienFX_SDK::API_ACPI) {
                continue;
            }
            if (!needWavePass && !isFading && (!kbdFadeActive || !devIsKbd || UsesHwBrightnessFade(dev))) {
                continue;
            }
            auto busyIt = devBusy.find(dev.pid);
            if (busyIt == devBusy.end()) {
                fxhl->modifyQuery.lockRead();
                auto qIt = fxhl->devLightQuery.find(dev.pid);
                size_t qSize = (qIt != fxhl->devLightQuery.end()) ? qIt->second.lightQuery.size() : 0;
                int pending = (qIt != fxhl->devLightQuery.end()) ? qIt->second.pendingUpdates : 0;
                HANDLE hEvt = (qIt != fxhl->devLightQuery.end()) ? qIt->second.haveNewElement : nullptr;
                fxhl->modifyQuery.unlockRead();
                if ((qSize > 0 || pending > 0) && hEvt) SetEvent(hEvt);
                bool forceThisDev = finalSettleFrame || (kbdFadeFinalFrame && devIsKbd);
                bool skipDev = (!forceThisDev && pending >= 2) || (qSize > 250);
                if (skipDev) anyDevSkipped = true;
                busyIt = devBusy.emplace(dev.pid, skipDev).first;
            }
            if (busyIt->second) {
                if (kbdFadeActive && devIsKbd) kbdDevSkipped = true;
                continue;
            }

            for (const auto& l : dev.lights) {
                if (l.flags & ALIENFX_FLAG_POWER) continue;
                DWORD lgh = MAKELONG(dev.pid, l.lightid);
                if (updatedLights.count(lgh)) continue;

                double nx = 0.0, ny = 0.0;
                GetDarfonKeyXY(static_cast<byte>(l.lightid), nx, ny);
                AlienFX_SDK::Afx_action frame{ 0 };
                frame.type = AlienFX_SDK::AlienFX_A_Color;
                if (hasDrops) {
                    double we = computeWaveEnergy(nx, ny, 0.5);
                    if (we > 0.002) {
                        frame = LerpColor(frame, waveCrest, we);
                    }
                }
                if (isFading && fadeT < 1.0) {
                    auto pIt = g_crossfade.prevColors.find(lgh);
                    AlienFX_SDK::Afx_action prev = (pIt != g_crossfade.prevColors.end()) ? pIt->second : AlienFX_SDK::Afx_action{ 0 };
                    frame = LerpColor(prev, frame, fadeT);
                }
                if (kbdFadeActive && devIsKbd) {
                    frame.r = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.r * kbdRgbScale)), 0, 255));
                    frame.g = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.g * kbdRgbScale)), 0, 255));
                    frame.b = static_cast<byte>(std::clamp(static_cast<int>(std::lround(frame.b * kbdRgbScale)), 0, 255));
                }
                auto lastIt = g_lastSentRgb.find(lgh);
                if (finalSettleFrame || g_forceFullSoftwareFrame ||
                    (kbdFadeActive && devIsKbd && (kbdFadeFinalFrame || g_kbdFade.forceNextFrame)) ||
                    lastIt == g_lastSentRgb.end() || !sameFrame(lastIt->second, frame)) {
                    g_lastSentRgb[lgh] = frame;
                    std::vector<AlienFX_SDK::Afx_action> acts{ frame };
                    fxhl->SetLight(lgh, &acts);
                    anyUpdated = true;
                }
            }
        }
    }
    s_hadActiveDrops = hasDrops;

    if (anyUpdated) {
        fxhl->QueryUpdate();
    }
    if (!anyDevSkipped && g_forceFullSoftwareFrame) {
        g_forceFullSoftwareFrame = false;
    }
    if (!kbdDevSkipped && kbdFadeActive) {
        g_kbdFade.forceNextFrame = false;
    }
    if (isFading && fadeT >= 1.0) {
        g_crossfade.active = false;
        g_crossfade.prevColors.clear();
    }
    if (kbdFadeOutFinishing && !kbdDevSkipped) {
        g_kbdFade.mode = KbdFadeMode::Off;
        g_kbdFade.currentLevel = 0.0;
        g_kbdFade.lastLegacyStepMs = 0;
        g_kbdFade.lastHwQuantStep.clear();
        g_kbdFade.lastHwStepMs.clear();
        fxhl->kbdIdleFading.store(false, std::memory_order_release);
        fxhl->SetKeyboardIdleOff(true);
    } else if (kbdFadeInFinishing && !kbdDevSkipped) {
        g_kbdFade.mode = KbdFadeMode::Awake;
        g_kbdFade.currentLevel = 1.0;
        g_kbdFade.lastLegacyStepMs = 0;
        g_kbdFade.lastHwQuantStep.clear();
        g_kbdFade.lastHwStepMs.clear();
        fxhl->kbdIdleFading.store(false, std::memory_order_release);
        fxhl->kbdIdleSleeping.store(false, std::memory_order_release);
        fxhl->RefreshKeyboardOnly(true);
    }
}
