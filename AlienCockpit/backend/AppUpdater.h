#pragma once
#include <cstdint>
#include <functional>
#include <string>

// Single source of truth for Alien Cockpit version
#define ALIENCOCKPIT_VERSION "1.0.21"

struct UpdateCheckResult {
    bool ok = false;
    bool updateAvailable = false;
    std::string currentVersion = ALIENCOCKPIT_VERSION;
    std::string latestVersion;
    std::string downloadUrl;
    std::string releaseUrl;
    std::string assetName;
    std::uint64_t assetSize = 0;
    std::string releaseNotes;
    std::string error;
};

class AppUpdater {
public:
    using NotifyCallback = std::function<void(const std::string& jsonMessage)>;
    using ExitCallback = std::function<void()>;

    // Remove any leftover .old/.new artifacts next to the executable after a previous update
    static void CleanupResidualFiles();

    // Semantic version comparison: returns < 0 if a < b, 0 if equal, > 0 if a > b
    static int CompareVersions(const std::string& a, const std::string& b);

    // Synchronous GitHub latest release check (called from worker thread)
    static UpdateCheckResult CheckForUpdatesSync();

    // Asynchronous 1-click check: emits {"type":"updateStatus", ...} JSON messages via onNotify
    static void CheckForUpdatesAsync(NotifyCallback onNotify, bool silentIfUpToDate = false);

    // Asynchronous 1-click download, verify, swap executable in-place, and trigger app exit/restart
    static void DownloadAndApplyAsync(
        const std::string& downloadUrl,
        std::uint64_t expectedSize,
        const std::string& targetVersion,
        NotifyCallback onNotify,
        ExitCallback onReadyToExit);

    static bool IsBusy();
};
