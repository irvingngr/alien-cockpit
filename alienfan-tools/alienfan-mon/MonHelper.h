#pragma once
#include <mutex>
#include <utility>
#include "alienfan-SDK.h"
#include "ConfigFan.h"
#include "ThreadHelper.h"

class MonHelper {
private:
	ThreadHelper* monThread = NULL;
	short oldPower = 0;
	bool stopped = true;
	void Run();
	void Finish();
	void ToggleMode();
	GUID* sch_guid, perfset;
public:
	mutable std::recursive_mutex dataMutex;
	AlienFan_SDK::Control* acpi;
	bool inControl = true;
	map<byte,WORD> lastBoost, fanRpm;
	map<byte,byte> fanSleep;
	map<WORD, short> senValues, maxTemps;
	map<byte,map<WORD, byte>> senBoosts;
	int extCpuTempC = -1, extGpuTempC = -1, extDiskTempC = -1;
	bool extCpuIsDirectMsr = false;
	ULONGLONG extTempUpdatedMs = 0;
	WORD powerMode = 0;
	WORD fansize = 0, powerSize = 0, sensorSize = 0;
	bool modified = true;
	bool fullSpeedManual = false;

	MonHelper();
	~MonHelper();
	WORD GetCpuSensorSid() const;
	WORD GetGpuSensorSid() const;
	void UpdateExternalTemps(int cpuTempC, bool cpuIsDirectMsr, int gpuTempC, int diskTempC);
	short GetEffectiveSensorTemp(WORD sid) const;
	void Start();
	void Stop();
	void SetCurrentMode(int newMode = -1);
	void SetFullSpeed();
	byte GetFanPercent(byte fanID);
	int GetPowerMode();
	void SetPowerMode(byte newMode);
	int GetFanRPM(int fanID);
	WORD GetSensorData(bool forced = false);
	void GetTelemetrySnapshot(map<WORD, short>& outSen, map<WORD, short>& outMax, vector<pair<byte, pair<WORD, byte>>>& outFans);
	void ResetBoost();
	void SetOC(bool force = false);
	void SetCpuModes();
	void SetCpuThrottleMax(DWORD acPct, DWORD dcPct);
	void ReadCpuSettings(DWORD& acBoost, DWORD& dcBoost, DWORD& acMaxPct, DWORD& dcMaxPct);
	int FindPowerIndexByCodes(const vector<byte>& preferredCodes) const;
	byte GetCurrentBiosCode() const;
	static string GetBiosPowerModeName(byte code);
};

