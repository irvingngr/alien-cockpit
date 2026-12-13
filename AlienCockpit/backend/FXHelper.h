#pragma once
#include <atomic>
#include <queue>
#include <map>
#include "ConfigHandler.h"

struct LightEventData {
	short CPU = 0, RAM = 0, HDD = 0, GPU = 0, Temp = 0, Batt = 0, KBD = 0, NET = 0, PWR = 1, ACP = 255, BST = 255,
		PWM = 0, Fan = 0;
};

struct LightQueryElement {
	byte light;	  // lightID or forced state
	byte command; // 0 - color, 1 - update, 2 - set brightness, 3 - device clean, 4 - power button, 5 - light state clean, 6 - emergency white, 7 - probe LED
	byte actsize;
	AlienFX_SDK::Afx_action actions[9];
};

struct DeviceUpdateQuery {
	HANDLE haveNewElement = NULL,
		   updateThread = NULL;
	queue<LightQueryElement> lightQuery;
	map<byte, LightQueryElement> lstate;
	int pendingUpdates = 0;
	bool busy = false;
};

struct LightQueryData {
	WORD pid;
	void* src;
};

class FXHelper
{
	friend class CockpitBridge;
private:

	bool blinkStage = false, wasLFX = false;
	int oldtest = -1;

	void SetZoneLight(DWORD id, int x, int max, int scale, WORD flags, vector<AlienFX_SDK::Afx_action>* actions, double power = 0);
	void SetGaugeGrid(groupset* grp, zonemap* zone, int phase, AlienFX_SDK::Afx_action* fin);
	//void QueryCommand(WORD pid, LightQueryElement &lqe);
	void QueryAllDevs(LightQueryElement& lqe);
	void SetLight(DWORD lgh, vector<AlienFX_SDK::Afx_action>* actions);
	void QueryUpdate(byte force = 0);
	void SetZone(groupset* grp, vector<AlienFX_SDK::Afx_action>* actions, double power = 1.0);

public:
	HANDLE stopQuery;
	CustomMutex modifyQuery;
	map<WORD, DeviceUpdateQuery> devLightQuery;
	LightEventData eData, maxData;

	// light states
	bool stateScreen = true,
		stateDim = false,
		stateAction = true,
		finalPBState = true, 
		updateAllowed = true,
		deferV5Refresh = false;
	std::atomic<bool> softwareOverrideActive{ false };
	std::atomic<bool> kbdIdleOff{ false };
	std::atomic<bool> kbdIdleSleeping{ false };
	std::atomic<bool> kbdIdleFading{ false };
	int finalBrightness = -1;

	FXHelper();
	~FXHelper();
	static bool IsKeyboardDevice(const AlienFX_SDK::Afx_device& dev);
	static bool IsKeyboardLightName(const std::string& name);
	bool HasDedicatedKeyboardDevice() const;
	void SetKeyboardIdleOff(bool off);
	bool IsKeyboardIdleOff() const { return kbdIdleOff.load(std::memory_order_acquire); }
	bool IsKeyboardIdleActive() const {
		return kbdIdleOff.load(std::memory_order_acquire) || kbdIdleSleeping.load(std::memory_order_acquire);
	}
	bool IsKeyboardIdleFading() const { return kbdIdleFading.load(std::memory_order_acquire); }
	void PrepareKeyboardFadeIn();
	void RefreshKeyboardOnly(bool hardwareDevicesOnly = false);
	AlienFX_SDK::Afx_action BlendPower(double power, AlienFX_SDK::Afx_action* from, AlienFX_SDK::Afx_action* to);
	void Start();
	void Stop();
	void Refresh(bool force = false);
	void TestLight(AlienFX_SDK::Afx_device* dev, int id, bool force = false, bool wp=false);
	void ProbeLight(AlienFX_SDK::Afx_device* dev, int id, int* prevIdPtr = nullptr);
	void QueueProbeLight(WORD pid, int id);
	bool CheckEvent(LightEventData* eData, event* e);
	void RefreshZone(groupset* map, bool update = true);
	void RefreshCounters(bool fromRefresh = false);
	void RefreshAmbient(bool fromRefresh = false);
	void RefreshHaptics(bool fromRefresh = false);
	void RefreshGrid(bool fromRefresh = false);
	void SetState(bool force = false);
	void UpdateGlobalEffect(AlienFX_SDK::Afx_device* dev = NULL, bool reset = false);
	void QueryCommand(WORD pid, LightQueryElement& lqe);
	void ClearAndRefresh(bool force = false);
	void ChangeAccent(AlienFX_SDK::Afx_action* action);
	bool EmergencyWhiteAll();
	void ApplyMouseLowBatteryRed(bool active);
};
