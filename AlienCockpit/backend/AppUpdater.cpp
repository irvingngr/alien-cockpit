#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "AppUpdater.h"
#include "SimpleJson.h"

#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")

namespace {

constexpr const wchar_t* kUserAgent = L"AlienCockpit-Updater/1.0";
constexpr const wchar_t* kGitHubApiHost = L"api.github.com";
constexpr const wchar_t* kGitHubLatestReleasePath = L"/repos/irvingngr/alien-cockpit/releases/latest";
constexpr const char* kFallbackReleasesUrl = "https://github.com/irvingngr/alien-cockpit/releases/latest";

std::atomic<bool> g_updaterBusy{ false };

std::wstring Utf8ToWideLocal(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string WideToUtf8Local(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::wstring GetCurrentExePathW() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    return std::wstring(buf, n);
}

std::wstring EscapePsSingleQuoted(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t ch : s) {
        if (ch == L'\'') out += L"''";
        else out += ch;
    }
    return out;
}

bool IsAllowedGitHubHost(const std::wstring& hostW) {
    std::string h = ToLowerAscii(WideToUtf8Local(hostW));
    if (h == "github.com" || h == "api.github.com" || h == "objects.githubusercontent.com" ||
        h == "release-assets.githubusercontent.com") {
        return true;
    }
    const std::string suffix = ".githubusercontent.com";
    if (h.size() > suffix.size() &&
        h.compare(h.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return true;
    }
    return false;
}

HINTERNET OpenWinHttpSession() {
    HINTERNET hSession = WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        hSession = WinHttpOpen(
            kUserAgent,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (hSession) {
        WinHttpSetTimeouts(hSession, 10000, 15000, 15000, 30000);
        DWORD tlsFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        DWORD tls13Flags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls13Flags, sizeof(tls13Flags))) {
            WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsFlags, sizeof(tlsFlags));
        }
#else
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsFlags, sizeof(tlsFlags));
#endif
    }
    return hSession;
}

std::string CleanVersionTag(const std::string& raw) {
    std::string s = raw;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(s.begin());
    return s;
}

std::vector<int> ParseVersionParts(const std::string& raw) {
    std::string clean = CleanVersionTag(raw);
    std::vector<int> parts;
    std::string token;
    for (char c : clean) {
        if (c == '.') {
            parts.push_back(token.empty() ? 0 : std::atoi(token.c_str()));
            token.clear();
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            token.push_back(c);
        } else {
            break;
        }
    }
    if (!token.empty()) {
        parts.push_back(std::atoi(token.c_str()));
    }
    while (parts.size() < 3) parts.push_back(0);
    return parts;
}

std::string BuildStatusJson(
    const std::string& state,
    const std::string& message = "",
    const UpdateCheckResult* info = nullptr,
    int progressPct = -1,
    std::uint64_t downloadedBytes = 0,
    std::uint64_t totalBytes = 0) {

    SimpleJson::Value root = SimpleJson::Value::Object();
    root["type"] = "updateStatus";
    root["state"] = state;
    root["currentVersion"] = ALIENCOCKPIT_VERSION;
    if (!message.empty()) root["message"] = message;
    if (progressPct >= 0) {
        root["progress"] = progressPct;
        root["downloadedBytes"] = static_cast<double>(downloadedBytes);
        root["totalBytes"] = static_cast<double>(totalBytes);
    }
    if (info) {
        root["updateAvailable"] = info->updateAvailable;
        root["latestVersion"] = info->latestVersion;
        root["downloadUrl"] = info->downloadUrl;
        root["releaseUrl"] = info->releaseUrl.empty() ? std::string(kFallbackReleasesUrl) : info->releaseUrl;
        root["assetName"] = info->assetName;
        root["assetSize"] = static_cast<double>(info->assetSize);
        root["releaseNotes"] = info->releaseNotes;
    }
    return root.dump();
}

bool DownloadFileHttps(
    const std::string& urlUtf8,
    const std::wstring& destPath,
    std::uint64_t expectedSize,
    const std::function<void(std::uint64_t, std::uint64_t, int)>& onProgress,
    std::string& outError) {

    std::wstring urlW = Utf8ToWideLocal(urlUtf8);
    if (urlW.empty()) {
        outError = "Invalid download URL.";
        return false;
    }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(sizeof(hostBuf) / sizeof(hostBuf[0]));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(sizeof(pathBuf) / sizeof(pathBuf[0]));

    if (!WinHttpCrackUrl(urlW.c_str(), static_cast<DWORD>(urlW.size()), 0, &uc)) {
        outError = "Could not parse GitHub download URL.";
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) {
        outError = "Update download blocked: HTTPS is required.";
        return false;
    }
    std::wstring hostW(uc.lpszHostName, uc.dwHostNameLength);
    if (!IsAllowedGitHubHost(hostW)) {
        outError = "Update download blocked: untrusted host.";
        return false;
    }
    std::wstring pathW(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0 && uc.lpszExtraInfo) {
        pathW.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }

    HINTERNET hSession = OpenWinHttpSession();
    if (!hSession) {
        outError = "Failed to initialize WinHTTP session.";
        return false;
    }

    HINTERNET hConnect = WinHttpConnect(hSession, hostW.c_str(), uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outError = "Could not connect to GitHub.";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        pathW.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outError = "Failed to create HTTP request.";
        return false;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    bool ok = false;
    if (WinHttpSendRequest(hRequest, L"Accept: application/octet-stream\r\n", static_cast<DWORD>(-1L),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode != 200) {
            outError = "GitHub returned HTTP " + std::to_string(statusCode) + ".";
        } else {
            std::uint64_t totalBytes = expectedSize;
            wchar_t clBuf[64]{};
            DWORD clSize = sizeof(clBuf);
            if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH,
                    WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clSize, WINHTTP_NO_HEADER_INDEX)) {
                std::uint64_t parsedLen = _wcstoui64(clBuf, nullptr, 10);
                if (parsedLen > 0) totalBytes = parsedLen;
            }

            HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile == INVALID_HANDLE_VALUE) {
                outError = "Could not create temporary update file.";
            } else {
                std::vector<BYTE> chunk(32768);
                std::uint64_t downloaded = 0;
                bool headerValid = false;
                bool ioError = false;
                ULONGLONG lastNotify = 0;

                while (true) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                        ioError = true;
                        break;
                    }
                    if (avail == 0) break;

                    DWORD toRead = (avail > chunk.size()) ? static_cast<DWORD>(chunk.size()) : avail;
                    DWORD bytesRead = 0;
                    if (!WinHttpReadData(hRequest, chunk.data(), toRead, &bytesRead)) {
                        ioError = true;
                        break;
                    }
                    if (bytesRead == 0) break;

                    if (downloaded == 0) {
                        headerValid = (bytesRead >= 2 && chunk[0] == 'M' && chunk[1] == 'Z');
                        if (!headerValid) {
                            outError = "Downloaded file is not a valid Windows executable.";
                            ioError = true;
                            break;
                        }
                    }

                    DWORD written = 0;
                    if (!WriteFile(hFile, chunk.data(), bytesRead, &written, nullptr) || written != bytesRead) {
                        outError = "Disk write error while saving update.";
                        ioError = true;
                        break;
                    }

                    downloaded += bytesRead;
                    ULONGLONG now = GetTickCount64();
                    if (onProgress && (now - lastNotify >= 120 || (totalBytes > 0 && downloaded >= totalBytes))) {
                        lastNotify = now;
                        int pct = (totalBytes > 0)
                            ? static_cast<int>(std::min<std::uint64_t>(100ULL, (downloaded * 100ULL) / totalBytes))
                            : 50;
                        onProgress(downloaded, totalBytes, pct);
                    }
                }

                FlushFileBuffers(hFile);
                CloseHandle(hFile);

                if (!ioError) {
                    if (!headerValid || downloaded < 262144ULL) {
                        outError = "Downloaded executable is incomplete or invalid.";
                    } else if (expectedSize > 0 && downloaded != expectedSize) {
                        outError = "Downloaded file size mismatch.";
                    } else {
                        if (onProgress) onProgress(downloaded, totalBytes > 0 ? totalBytes : downloaded, 100);
                        ok = true;
                    }
                }
                if (!ok) {
                    DeleteFileW(destPath.c_str());
                }
            }
        }
    } else {
        outError = "Network error while downloading update from GitHub.";
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

bool SpawnUpdaterScript(
    const std::wstring& exePath,
    const std::wstring& newExePath,
    bool needsElevation,
    std::string& outError) {

    wchar_t tempDir[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tempDir);
    if (n == 0 || n >= MAX_PATH) {
        outError = "Could not locate Windows TEMP directory.";
        return false;
    }

    DWORD pid = GetCurrentProcessId();
    std::wstring scriptPath = std::wstring(tempDir) + L"AlienCockpit_ApplyUpdate_" + std::to_wstring(pid) + L".ps1";

    std::wostringstream ps;
    ps << L"$targetPid = " << pid << L"\r\n";
    ps << L"$exePath = '" << EscapePsSingleQuoted(exePath) << L"'\r\n";
    ps << L"$newPath = '" << EscapePsSingleQuoted(newExePath) << L"'\r\n";
    ps << L"$oldPath = $exePath + '.old'\r\n";
    ps << L"try { Wait-Process -Id $targetPid -Timeout 15 -ErrorAction SilentlyContinue } catch {}\r\n";
    ps << L"Start-Sleep -Milliseconds 350\r\n";
    ps << L"$replaced = $false\r\n";
    ps << L"for ($i = 0; $i -lt 45; $i++) {\r\n";
    ps << L"  try {\r\n";
    ps << L"    if (Test-Path -LiteralPath $oldPath) { Remove-Item -LiteralPath $oldPath -Force -ErrorAction SilentlyContinue }\r\n";
    ps << L"    if (Test-Path -LiteralPath $exePath) { Move-Item -LiteralPath $exePath -Destination $oldPath -Force -ErrorAction Stop }\r\n";
    ps << L"    Move-Item -LiteralPath $newPath -Destination $exePath -Force -ErrorAction Stop\r\n";
    ps << L"    $replaced = $true\r\n";
    ps << L"    break\r\n";
    ps << L"  } catch {\r\n";
    ps << L"    if ((-not (Test-Path -LiteralPath $exePath)) -and (Test-Path -LiteralPath $oldPath)) {\r\n";
    ps << L"      try { Move-Item -LiteralPath $oldPath -Destination $exePath -Force -ErrorAction SilentlyContinue } catch {}\r\n";
    ps << L"    }\r\n";
    ps << L"    Start-Sleep -Milliseconds 250\r\n";
    ps << L"  }\r\n";
    ps << L"}\r\n";
    ps << L"if ($replaced) {\r\n";
    ps << L"  try { Remove-Item -LiteralPath $oldPath -Force -ErrorAction SilentlyContinue } catch {}\r\n";
    ps << L"  $workDir = [System.IO.Path]::GetDirectoryName($exePath)\r\n";
    ps << L"  try {\r\n";
    ps << L"    if ($workDir) {\r\n";
    ps << L"      Start-Process -FilePath $exePath -ArgumentList '--relaunch' -WorkingDirectory $workDir -WindowStyle Normal\r\n";
    ps << L"    } else {\r\n";
    ps << L"      Start-Process -FilePath $exePath -ArgumentList '--relaunch' -WindowStyle Normal\r\n";
    ps << L"    }\r\n";
    ps << L"  } catch {\r\n";
    ps << L"    try { Start-Process -FilePath $exePath } catch {}\r\n";
    ps << L"  }\r\n";
    ps << L"} else {\r\n";
    ps << L"  if ((-not (Test-Path -LiteralPath $exePath)) -and (Test-Path -LiteralPath $oldPath)) {\r\n";
    ps << L"    try { Move-Item -LiteralPath $oldPath -Destination $exePath -Force -ErrorAction SilentlyContinue } catch {}\r\n";
    ps << L"  }\r\n";
    ps << L"}\r\n";
    ps << L"try { Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue } catch {}\r\n";

    std::string scriptUtf8 = WideToUtf8Local(ps.str());
    HANDLE hScript = CreateFileW(scriptPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hScript == INVALID_HANDLE_VALUE) {
        outError = "Could not create update helper script.";
        return false;
    }
    // Write UTF-8 BOM so Windows PowerShell 5.1 reads non-ASCII user paths reliably
    const BYTE bom[3] = { 0xEF, 0xBB, 0xBF };
    DWORD written = 0;
    WriteFile(hScript, bom, 3, &written, nullptr);
    WriteFile(hScript, scriptUtf8.data(), static_cast<DWORD>(scriptUtf8.size()), &written, nullptr);
    CloseHandle(hScript);

    std::wstring args = L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + scriptPath + L"\"";

    if (needsElevation) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"runas";
        sei.lpFile = L"powershell.exe";
        sei.lpParameters = args.c_str();
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei)) {
            DeleteFileW(scriptPath.c_str());
            outError = "Administrator permission was cancelled or denied.";
            return false;
        }
        return true;
    }

    std::wstring cmdLine = L"powershell.exe " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        DeleteFileW(scriptPath.c_str());
        outError = "Could not start update helper process.";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace

void AppUpdater::CleanupResidualFiles() {
    std::wstring exePath = GetCurrentExePathW();
    if (exePath.empty()) return;
    DeleteFileW((exePath + L".old").c_str());
    DeleteFileW((exePath + L".new").c_str());
}

int AppUpdater::CompareVersions(const std::string& a, const std::string& b) {
    auto va = ParseVersionParts(a);
    auto vb = ParseVersionParts(b);
    size_t n = std::max(va.size(), vb.size());
    va.resize(n, 0);
    vb.resize(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (va[i] < vb[i]) return -1;
        if (va[i] > vb[i]) return 1;
    }
    return 0;
}

bool AppUpdater::IsBusy() {
    return g_updaterBusy.load(std::memory_order_acquire);
}

UpdateCheckResult AppUpdater::CheckForUpdatesSync() {
    UpdateCheckResult res;
    res.currentVersion = ALIENCOCKPIT_VERSION;
    res.releaseUrl = kFallbackReleasesUrl;

    HINTERNET hSession = OpenWinHttpSession();
    if (!hSession) {
        res.error = "Failed to initialize network session.";
        return res;
    }

    HINTERNET hConnect = WinHttpConnect(hSession, kGitHubApiHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        res.error = "Could not connect to GitHub API.";
        return res;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        kGitHubLatestReleasePath,
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.error = "Failed to create GitHub API request.";
        return res;
    }

    std::string body;
    DWORD statusCode = 0;
    if (WinHttpSendRequest(hRequest, L"Accept: application/vnd.github+json\r\n", static_cast<DWORD>(-1L),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {

        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        std::vector<char> buf(16384);
        while (true) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            DWORD toRead = (avail > buf.size()) ? static_cast<DWORD>(buf.size()) : avail;
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, buf.data(), toRead, &read) || read == 0) break;
            body.append(buf.data(), read);
            if (body.size() > 512 * 1024) break;
        }
    } else {
        res.error = "Unable to reach GitHub. Check your internet connection.";
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (!res.error.empty()) return res;
    if (statusCode != 200 || body.empty()) {
        res.error = "GitHub API returned HTTP " + std::to_string(statusCode) + ".";
        return res;
    }

    SimpleJson::Value json = SimpleJson::parse(body);
    std::string tag = json.get("tag_name").asString();
    if (tag.empty()) {
        res.error = "Could not parse latest GitHub release metadata.";
        return res;
    }

    res.latestVersion = CleanVersionTag(tag);
    std::string htmlUrl = json.get("html_url").asString();
    if (!htmlUrl.empty()) res.releaseUrl = htmlUrl;

    std::string notes = json.get("body").asString();
    if (notes.size() > 420) notes = notes.substr(0, 420) + "...";
    res.releaseNotes = notes;

    const SimpleJson::Value& assets = json.get("assets");
    if (assets.type == SimpleJson::Type::Array) {
        for (const auto& a : assets.arrVal) {
            std::string name = a.get("name").asString();
            std::string low = ToLowerAscii(name);
            std::string dl = a.get("browser_download_url").asString();
            std::uint64_t sz = static_cast<std::uint64_t>(std::max(0.0, a.get("size").asDouble()));
            if (low == "aliencockpit.exe" && !dl.empty()) {
                res.assetName = name;
                res.downloadUrl = dl;
                res.assetSize = sz;
                break;
            }
            if (res.downloadUrl.empty() && low.size() > 4 &&
                low.compare(low.size() - 4, 4, ".exe") == 0 && !dl.empty()) {
                res.assetName = name;
                res.downloadUrl = dl;
                res.assetSize = sz;
            }
        }
    }

    res.updateAvailable = (CompareVersions(res.currentVersion, res.latestVersion) < 0);
    res.ok = true;
    return res;
}

void AppUpdater::CheckForUpdatesAsync(NotifyCallback onNotify, bool silentIfUpToDate) {
    bool expected = false;
    if (!g_updaterBusy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    if (onNotify && !silentIfUpToDate) {
        onNotify(BuildStatusJson("checking", "Checking GitHub for updates..."));
    }

    std::thread([onNotify = std::move(onNotify), silentIfUpToDate]() {
        UpdateCheckResult res = CheckForUpdatesSync();
        g_updaterBusy.store(false, std::memory_order_release);

        if (!onNotify) return;
        if (!res.ok) {
            if (!silentIfUpToDate) {
                onNotify(BuildStatusJson("error", res.error, &res));
            }
            return;
        }
        if (res.updateAvailable) {
            onNotify(BuildStatusJson("available", "New version v" + res.latestVersion + " available!", &res));
        } else if (!silentIfUpToDate) {
            onNotify(BuildStatusJson("upToDate", "You are on the latest version (v" + res.currentVersion + ").", &res));
        }
    }).detach();
}

void AppUpdater::DownloadAndApplyAsync(
    const std::string& downloadUrl,
    std::uint64_t expectedSize,
    const std::string& targetVersion,
    NotifyCallback onNotify,
    ExitCallback onReadyToExit) {

    bool expected = false;
    if (!g_updaterBusy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    std::thread([downloadUrl, expectedSize, targetVersion,
                 onNotify = std::move(onNotify),
                 onReadyToExit = std::move(onReadyToExit)]() {

        auto fail = [&](const std::string& errMsg) {
            g_updaterBusy.store(false, std::memory_order_release);
            if (onNotify) {
                onNotify(BuildStatusJson("error", errMsg));
            }
        };

        std::string resolvedUrl = downloadUrl;
        std::uint64_t resolvedSize = expectedSize;
        std::string resolvedVer = targetVersion;

        if (resolvedUrl.empty()) {
            if (onNotify) onNotify(BuildStatusJson("checking", "Fetching latest release from GitHub..."));
            UpdateCheckResult check = CheckForUpdatesSync();
            if (!check.ok) {
                fail(check.error);
                return;
            }
            if (!check.updateAvailable) {
                g_updaterBusy.store(false, std::memory_order_release);
                if (onNotify) onNotify(BuildStatusJson("upToDate", "Already on the latest version (v" + check.currentVersion + ").", &check));
                return;
            }
            if (check.downloadUrl.empty()) {
                fail("Latest release does not include a standalone AlienCockpit.exe asset.");
                return;
            }
            resolvedUrl = check.downloadUrl;
            resolvedSize = check.assetSize;
            resolvedVer = check.latestVersion;
        }

        std::wstring exePath = GetCurrentExePathW();
        if (exePath.empty()) {
            fail("Could not determine current executable path.");
            return;
        }

        // Prefer staging next to the running exe for atomic same-volume move; fall back to TEMP + elevation if read-only dir
        std::wstring stagePath = exePath + L".new";
        bool needsElevation = false;
        {
            HANDLE hProbe = CreateFileW(stagePath.c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hProbe == INVALID_HANDLE_VALUE) {
                wchar_t tempDir[MAX_PATH]{};
                if (GetTempPathW(MAX_PATH, tempDir) == 0) {
                    fail("No write permission in executable folder or TEMP.");
                    return;
                }
                stagePath = std::wstring(tempDir) + L"AlienCockpit_Update_" + std::to_wstring(GetCurrentProcessId()) + L".exe";
                needsElevation = true;
            } else {
                CloseHandle(hProbe);
                DeleteFileW(stagePath.c_str());
            }
        }

        if (onNotify) {
            std::string verLabel = resolvedVer.empty() ? "update" : ("v" + CleanVersionTag(resolvedVer));
            onNotify(BuildStatusJson("downloading", "Downloading " + verLabel + "...", nullptr, 0, 0, resolvedSize));
        }

        std::string dlErr;
        bool dlOk = DownloadFileHttps(
            resolvedUrl,
            stagePath,
            resolvedSize,
            [&](std::uint64_t done, std::uint64_t total, int pct) {
                if (onNotify) {
                    std::string verLabel = resolvedVer.empty() ? "update" : ("v" + CleanVersionTag(resolvedVer));
                    onNotify(BuildStatusJson("downloading", "Downloading " + verLabel + " (" + std::to_string(pct) + "%)...", nullptr, pct, done, total));
                }
            },
            dlErr);

        if (!dlOk) {
            fail(dlErr.empty() ? "Failed to download update." : dlErr);
            return;
        }

        if (onNotify) {
            onNotify(BuildStatusJson("applying", "Installing update & restarting Alien Cockpit...", nullptr, 100, resolvedSize, resolvedSize));
        }

        std::string spawnErr;
        if (!SpawnUpdaterScript(exePath, stagePath, needsElevation, spawnErr)) {
            DeleteFileW(stagePath.c_str());
            fail(spawnErr);
            return;
        }

        // Release busy flag is unnecessary as process is exiting, trigger clean shutdown
        if (onReadyToExit) {
            onReadyToExit();
        }
    }).detach();
}
