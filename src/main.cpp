#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/LoadingLayer.hpp>

#include <atomic>
#include <cctype>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <stop_token>
#include <vector>

#ifdef GEODE_IS_WINDOWS
#include <Windows.h>
#include <shellapi.h>
#endif

using namespace geode::prelude;

#ifdef GEODE_IS_WINDOWS

// ---------- Helpers ----------

struct RLPowerThrottlingState {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};

using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
using TimePeriodFn = UINT(WINAPI*)(UINT);
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

// Runs a command hidden and returns everything it printed
static std::string runCommand(std::string const& cmd, DWORD* exitCode = nullptr) {
    std::string output;
    if (exitCode) *exitCode = ERROR_PROCESS_ABORTED;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return output;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<char> buf(cmd.begin(), cmd.end());
    buf.push_back('\0');
    BOOL ok = CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (ok) {
        char tmp[512];
        DWORD started = GetTickCount();
        bool timedOut = false;
        for (;;) {
            DWORD available = 0;
            if (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available) {
                DWORD amount = (available < sizeof(tmp)) ? available : sizeof(tmp);
                DWORD got = 0;
                if (ReadFile(readPipe, tmp, amount, &got, nullptr) && got) output.append(tmp, got);
            }
            DWORD wait = WaitForSingleObject(pi.hProcess, 10);
            if (wait == WAIT_OBJECT_0) break;
            if (wait == WAIT_FAILED || GetTickCount() - started > 15000) {
                timedOut = true;
                TerminateProcess(pi.hProcess, ERROR_TIMEOUT);
                WaitForSingleObject(pi.hProcess, INFINITE);
                break;
            }
        }
        for (;;) {
            DWORD available = 0;
            if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) || !available) break;
            DWORD amount = (available < sizeof(tmp)) ? available : sizeof(tmp);
            DWORD got = 0;
            if (!ReadFile(readPipe, tmp, amount, &got, nullptr) || !got) break;
            output.append(tmp, got);
        }
        DWORD code = ERROR_PROCESS_ABORTED;
        if (GetExitCodeProcess(pi.hProcess, &code) && exitCode)
            *exitCode = timedOut ? ERROR_TIMEOUT : code;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(readPipe);
    return output;
}

// Finds the first GUID (xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx) in a text
static std::string findGuid(std::string const& text) {
    for (size_t i = 0; i + 36 <= text.size(); i++) {
        if (text[i + 8] != '-' || text[i + 13] != '-' ||
            text[i + 18] != '-' || text[i + 23] != '-') continue;
        bool good = true;
        for (size_t k = 0; k < 36; k++) {
            if (k == 8 || k == 13 || k == 18 || k == 23) continue;
            if (!std::isxdigit(static_cast<unsigned char>(text[i + k]))) {
                good = false;
                break;
            }
        }
        if (good) return text.substr(i, 36);
    }
    return "";
}

// ---------- Registry helpers (with a backup of the old values) ----------

struct RegBackup {
    bool saved = false;
    bool existed = false;
    DWORD value = 0;
};

static std::string powershellQuote(std::string const& value) {
    std::string quoted = "'";
    for (char c : value) {
        quoted += c;
        if (c == 39) quoted += static_cast<char>(39);
    }
    quoted += "'";
    return quoted;
}

static bool captureDwordBackup(RegBackup& backup, char const* path, char const* name) {
    if (backup.saved) return true;

    HKEY key;
    LONG opened = RegOpenKeyExA(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key);
    if (opened == ERROR_FILE_NOT_FOUND) {
        backup.saved = true;
        backup.existed = false;
        return true;
    }
    if (opened != ERROR_SUCCESS) return false;

    DWORD type = 0;
    DWORD size = sizeof(backup.value);
    LONG queried = RegQueryValueExA(
        key, name, nullptr, &type,
        reinterpret_cast<LPBYTE>(&backup.value), &size
    );
    RegCloseKey(key);

    if (queried == ERROR_FILE_NOT_FOUND) {
        backup.saved = true;
        backup.existed = false;
        return true;
    }
    if (queried != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(DWORD)) {
        return false;
    }

    backup.saved = true;
    backup.existed = true;
    return true;
}

static void writeDword(char const* path, char const* name, DWORD value) {
    HKEY key;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExA(key, name, 0, REG_DWORD,
                       reinterpret_cast<BYTE const*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

static void deleteValue(char const* path, char const* name) {
    HKEY key;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, path, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueA(key, name);
        RegCloseKey(key);
    }
}

static void backupAndSet(RegBackup& backup, char const* path, char const* name, DWORD value) {
    if (!captureDwordBackup(backup, path, name)) {
        log::warn("RenderLite: could not safely back up registry value {}", name);
        return;
    }
    writeDword(path, name, value);
}

static void restoreReg(RegBackup& backup, char const* path, char const* name) {
    if (!backup.saved) return;
    if (backup.existed) writeDword(path, name, backup.value);
    else deleteValue(path, name);
    backup.saved = false;
}

// PowerShell line that puts a registry value back
static std::string regRestoreLine(RegBackup const& backup, std::string const& psPath, char const* name) {
    if (!backup.saved) return "";
    if (backup.existed) {
        return "Set-ItemProperty -LiteralPath " + powershellQuote(psPath) +
               " -Name " + powershellQuote(name) +
               " -Value " + std::to_string(backup.value) + "\n";
    }
    return "Remove-ItemProperty -LiteralPath " + powershellQuote(psPath) +
           " -Name " + powershellQuote(name) +
           " -ErrorAction SilentlyContinue\n";
}


struct RegStringBackup {
    bool saved = false;
    bool existed = false;
    std::string value;
};
static RegStringBackup s_fullscreenBackup;
static char const* kFullscreenPath =
    "Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";
static char const* kGpuPreferencePath =
    "Software\\Microsoft\\DirectX\\UserGpuPreferences";

static void writeStringValue(char const* path, char const* name, std::string const& value) {
    HKEY key;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExA(key, name, 0, REG_SZ,
                       reinterpret_cast<BYTE const*>(value.c_str()),
                       static_cast<DWORD>(value.size() + 1));
        RegCloseKey(key);
    }
}

static bool captureStringBackup(RegStringBackup& backup, char const* path, char const* name) {
    if (backup.saved) return true;

    HKEY key;
    LONG opened = RegOpenKeyExA(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key);
    if (opened == ERROR_FILE_NOT_FOUND) {
        backup.saved = true;
        backup.existed = false;
        return true;
    }
    if (opened != ERROR_SUCCESS) return false;

    DWORD type = 0;
    DWORD size = 0;
    LONG queried = RegQueryValueExA(key, name, nullptr, &type, nullptr, &size);
    if (queried == ERROR_FILE_NOT_FOUND) {
        RegCloseKey(key);
        backup.saved = true;
        backup.existed = false;
        return true;
    }
    if (queried != ERROR_SUCCESS || type != REG_SZ || size == 0) {
        RegCloseKey(key);
        return false;
    }

    std::vector<char> buffer(size + 1, '\0');
    queried = RegQueryValueExA(
        key, name, nullptr, &type,
        reinterpret_cast<LPBYTE>(buffer.data()), &size
    );
    RegCloseKey(key);
    if (queried != ERROR_SUCCESS || type != REG_SZ) return false;

    backup.value.assign(buffer.data());
    backup.saved = true;
    backup.existed = true;
    return true;
}

static void restoreStringBackup(RegStringBackup& backup, char const* path, char const* name) {
    if (!backup.saved) return;
    if (backup.existed) writeStringValue(path, name, backup.value);
    else deleteValue(path, name);
    backup.saved = false;
}

static std::string regStringRestoreLine(
    RegStringBackup const& backup, std::string const& psPath, std::string const& name
) {
    if (!backup.saved) return "";
    if (backup.existed) {
        return "Set-ItemProperty -LiteralPath " + powershellQuote(psPath) +
               " -Name " + powershellQuote(name) +
               " -Value " + powershellQuote(backup.value) + "\n";
    }
    return "Remove-ItemProperty -LiteralPath " + powershellQuote(psPath) +
           " -Name " + powershellQuote(name) +
           " -ErrorAction SilentlyContinue\n";
}

static void backupAndSetFullscreen(char const* exe) {
    if (!captureStringBackup(s_fullscreenBackup, kFullscreenPath, exe)) {
        log::warn("RenderLite: could not safely back up the fullscreen optimization setting");
        return;
    }
    std::string value = s_fullscreenBackup.existed ? s_fullscreenBackup.value : "";
    if (value.find("DISABLEDXMAXIMIZEDWINDOWEDMODE") == std::string::npos) {
        if (!value.empty()) value += " ";
        value += "~ DISABLEDXMAXIMIZEDWINDOWEDMODE";
    }
    writeStringValue(kFullscreenPath, exe, value);
}

static void restoreFullscreen(char const* exe) {
    restoreStringBackup(s_fullscreenBackup, kFullscreenPath, exe);
}

static char const* kDvrConfigPath = "System\\GameConfigStore";
static char const* kDvrConfigName = "GameDVR_Enabled";
static char const* kDvrCapturePath = "Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR";
static char const* kDvrCaptureName = "AppCaptureEnabled";

static RegBackup s_dvrConfigBackup;
static RegBackup s_dvrCaptureBackup;

// ---------- Restore on exit ----------
// A tiny hidden PowerShell process waits for the game to close (even after
// a crash) and then runs a small script that puts your settings back.
// The script is kept in the Windows temp folder.

static std::string s_originalPlan;
static bool s_planChanged = false;
static RegBackup s_toastBackup;
static bool s_watcherStarted = false;

static std::string restoreScriptPath() {
    char dir[MAX_PATH] = {};
    DWORD len = GetTempPathA(MAX_PATH, dir);
    if (len == 0 || len > MAX_PATH) return "";
    return std::string(dir) + "renderlite-restore-" +
           std::to_string(GetCurrentProcessId()) + ".ps1";
}

static void startWatcher(std::string const& scriptPath) {
    std::string quotedPath = powershellQuote(scriptPath);
    std::string cmd =
        "powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden "
        "-Command \"Wait-Process -Id " + std::to_string(GetCurrentProcessId()) +
        " -ErrorAction SilentlyContinue; "
        "& " + quotedPath + "; "
        "Remove-Item -LiteralPath " + quotedPath + " -ErrorAction SilentlyContinue\"";

    DWORD flagList[2] = {
        CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB,
        CREATE_NO_WINDOW
    };

    for (DWORD flags : flagList) {
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<char> buf(cmd.begin(), cmd.end());
        buf.push_back('\0');

        if (CreateProcessA(nullptr, buf.data(), nullptr, nullptr, FALSE,
                           flags, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            s_watcherStarted = true;
            return;
        }
    }
}
static void updateRestoreScript() {
    std::string script;

    if (s_planChanged && !s_originalPlan.empty()) {
        script += "powercfg /setactive " + s_originalPlan + "\n";
    }
    script += regRestoreLine(
        s_toastBackup,
        "HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications",
        "ToastEnabled"
    );
    script += regRestoreLine(s_dvrConfigBackup, "HKCU:\\System\\GameConfigStore", kDvrConfigName);
    script += regRestoreLine(s_dvrCaptureBackup,
                             "HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                             kDvrCaptureName);

    char exePath[MAX_PATH] = {};
    if (GetModuleFileNameA(nullptr, exePath, MAX_PATH)) {
        script += regStringRestoreLine(
            s_fullscreenBackup,
            "HKCU:\\Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers",
            exePath
        );
    }

    std::string path = restoreScriptPath();
    if (path.empty()) return;

    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) {
            log::warn("RenderLite: could not write the automatic restore script");
            return;
        }
        file << script;
        file.close();
        if (!file) {
            log::warn("RenderLite: could not finish writing the automatic restore script");
            return;
        }
    }

    if (!s_watcherStarted && !script.empty()) {
        startWatcher(path);
        if (!s_watcherStarted) {
            log::warn("RenderLite: could not start the automatic restore watcher");
        }
    }
}

// ---------- CPU priority, main thread, priority boost, throttling, timer ----------

static void applyPriority(std::string const& level) {
    DWORD cls = NORMAL_PRIORITY_CLASS;
    if (level == "High") cls = HIGH_PRIORITY_CLASS;
    else if (level == "Above normal") cls = ABOVE_NORMAL_PRIORITY_CLASS;
    SetPriorityClass(GetCurrentProcess(), cls);
}

// The main thread is found from the game's own menu and loading screens
static DWORD s_mainThreadId = 0;
static std::string s_threadMode = "Highest";

static void applyMainThread() {
    if (s_mainThreadId == 0) return;

    HANDLE h = OpenThread(THREAD_SET_INFORMATION, FALSE, s_mainThreadId);
    if (!h) return;

    int priority = THREAD_PRIORITY_NORMAL;
    if (s_threadMode == "Highest") priority = THREAD_PRIORITY_HIGHEST;
    else if (s_threadMode == "Above normal") priority = THREAD_PRIORITY_ABOVE_NORMAL;

    SetThreadPriority(h, priority);
    CloseHandle(h);
}

static void rememberMainThread() {
    s_mainThreadId = GetCurrentThreadId();
    applyMainThread();
}

static void applyPriorityBoost(bool disableBoost) {
    SetProcessPriorityBoost(GetCurrentProcess(), disableBoost ? TRUE : FALSE);
}

static void applyThrottling(std::string const& mode) {
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    if (!kernel) return;

    auto fn = reinterpret_cast<SetProcessInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(kernel, "SetProcessInformation"))
    );
    // Older Windows versions do not have this function, so do nothing there
    if (!fn) return;

    RLPowerThrottlingState state{};
    state.Version = 1;
    state.StateMask = 0x0;

    bool both = false;
    if (mode == "CPU and timer throttling off") {
        state.ControlMask = 0x1 | 0x4; // execution speed + timer resolution
        both = true;
    } else if (mode == "CPU throttling off") {
        state.ControlMask = 0x1;
    } else {
        state.ControlMask = 0x0; // let Windows decide
    }

    // 4 = ProcessPowerThrottling
    BOOL ok = fn(GetCurrentProcess(), 4, &state, sizeof(state));
    if (!ok && both) {
        // Older Windows does not know the timer flag, so try without it
        state.ControlMask = 0x1;
        fn(GetCurrentProcess(), 4, &state, sizeof(state));
    }
}

static int s_timerPeriod = 0;
static void applyTimer(std::string const& choice) {
    int wanted = 0;
    if (choice == "1 ms") wanted = 1;
    else if (choice == "2 ms") wanted = 2;
    if (wanted == s_timerPeriod) return;
    static HMODULE winmm = LoadLibraryA("winmm.dll");
    if (!winmm) return;
    static auto begin = reinterpret_cast<TimePeriodFn>(
        reinterpret_cast<void*>(GetProcAddress(winmm, "timeBeginPeriod")));
    static auto end = reinterpret_cast<TimePeriodFn>(
        reinterpret_cast<void*>(GetProcAddress(winmm, "timeEndPeriod")));
    if (!begin || !end) return;
    if (s_timerPeriod != 0) {
        if (end(static_cast<UINT>(s_timerPeriod)) != 0) {
            log::warn("RenderLite: could not release the previous timer resolution");
            return;
        }
        s_timerPeriod = 0;
    }
    if (wanted != 0) {
        if (begin(static_cast<UINT>(wanted)) == 0) s_timerPeriod = wanted;
        else log::warn("RenderLite: could not set the requested timer resolution");
    }
}

// ---------- Power plan ----------

static void applyPowerPlan(std::string const& choice) {
    static const char* kBalanced = "381b4222-f694-41f0-9685-ff5bb260df2e";
    static const char* kHigh = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";
    static const char* kUltimateSource = "e9a42b02-d5df-448d-aa00-03f14749eb61";

    if (choice == "No change") {
        if (s_planChanged && !s_originalPlan.empty()) {
            DWORD restoreCode = ERROR_PROCESS_ABORTED;
            runCommand("powercfg /setactive " + s_originalPlan, &restoreCode);
            if (restoreCode == 0) {
                s_planChanged = false;
                updateRestoreScript();
            } else {
                log::warn("RenderLite: could not restore the original power plan");
            }
        }
        return;
    }

    if (s_originalPlan.empty()) {
        s_originalPlan = findGuid(runCommand("powercfg /getactivescheme"));
    }
    if (s_originalPlan.empty()) {
        log::warn("RenderLite: could not read the current power plan");
        return;
    }

    std::string guid;
    if (choice == "Balanced") {
        guid = kBalanced;
    } else if (choice == "High performance") {
        guid = kHigh;
    } else if (choice == "Ultimate performance") {
        auto mod = Mod::get();
        std::string list = runCommand("powercfg /list");
        guid = mod->getSavedValue<std::string>("ultimate-guid", "");
        if (guid.empty() || list.find(guid) == std::string::npos) {
            guid = findGuid(runCommand(std::string("powercfg -duplicatescheme ") + kUltimateSource));
            if (!guid.empty()) {
                mod->setSavedValue<std::string>("ultimate-guid", guid);
            }
        }
        // Some PCs do not have Ultimate performance, so use High performance
        if (guid.empty()) guid = kHigh;
    }

    if (guid.empty()) return;
    DWORD applyCode = ERROR_PROCESS_ABORTED;
    runCommand("powercfg /setactive " + guid, &applyCode);
    if (applyCode != 0) {
        log::warn("RenderLite: could not activate the selected power plan");
        return;
    }
    s_planChanged = true;
    updateRestoreScript();
}

// ---------- Focus mode ----------

static void applyFocusMode(bool on) {
    static char const* kToastPath =
        "Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications";
    if (on) {
        backupAndSet(s_toastBackup, kToastPath, "ToastEnabled", 0);
    } else {
        restoreReg(s_toastBackup, kToastPath, "ToastEnabled");
    }
    updateRestoreScript();
}

// ---------- Game DVR ----------

static void applyGameDvr(bool off) {
    if (off) {
        backupAndSet(s_dvrConfigBackup, kDvrConfigPath, kDvrConfigName, 0);
        backupAndSet(s_dvrCaptureBackup, kDvrCapturePath, kDvrCaptureName, 0);
    } else {
        restoreReg(s_dvrConfigBackup, kDvrConfigPath, kDvrConfigName);
        restoreReg(s_dvrCaptureBackup, kDvrCapturePath, kDvrCaptureName);
    }
    updateRestoreScript();
}


static void applyFullscreenOptimization(std::string const& choice) {
    char exe[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return;
    if (choice == "Disable fullscreen optimizations") backupAndSetFullscreen(exe);
    else if (choice == "Windows default") restoreFullscreen(exe);
    updateRestoreScript();
}

// ---------- GPU preference ----------

static void applyGpuPreference(std::string const& choice) {
    if (choice == "No change") return;
    char exe[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return;
    auto mod = Mod::get();
    bool backupCaptured = mod->getSavedValue<bool>("gpu-preference-backup-captured", false);
    if (choice == "High performance GPU") {
        if (!backupCaptured) {
            RegStringBackup backup;
            if (!captureStringBackup(backup, kGpuPreferencePath, exe)) {
                log::warn("RenderLite: could not safely back up the original GPU preference");
                return;
            }
            mod->setSavedValue<bool>("gpu-preference-backup-captured", true);
            mod->setSavedValue<bool>("gpu-preference-backup-existed", backup.existed);
            mod->setSavedValue<std::string>("gpu-preference-backup-value", backup.value);
        }
        writeStringValue(kGpuPreferencePath, exe, "GpuPreference=2;");
    } else if (choice == "Windows default") {
        if (backupCaptured) {
            bool existed = mod->getSavedValue<bool>("gpu-preference-backup-existed", false);
            std::string original = mod->getSavedValue<std::string>("gpu-preference-backup-value", "");
            if (existed) writeStringValue(kGpuPreferencePath, exe, original);
            else deleteValue(kGpuPreferencePath, exe);
            mod->setSavedValue<bool>("gpu-preference-backup-captured", false);
            mod->setSavedValue<bool>("gpu-preference-backup-existed", false);
            mod->setSavedValue<std::string>("gpu-preference-backup-value", "");
        } else {
            deleteValue(kGpuPreferencePath, exe);
        }
    }
}

// ---------- Hardware-Accelerated GPU Scheduling (HAGS) ----------
// HAGS is a machine-wide Windows setting. It is intentionally persistent
// and is not reverted when Geometry Dash closes.
static char const* kHagsPath = "SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers";
static char const* kHagsValueName = "HwSchMode";

static bool readHagsBackup(bool& existed, DWORD& value) {
    HKEY key = nullptr;
    LONG opened = RegOpenKeyExA(
        HKEY_LOCAL_MACHINE, kHagsPath, 0,
        KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key
    );
    if (opened == ERROR_FILE_NOT_FOUND) {
        existed = false;
        value = 0;
        return true;
    }
    if (opened != ERROR_SUCCESS) return false;

    DWORD type = 0;
    DWORD size = sizeof(value);
    LONG queried = RegQueryValueExA(
        key, kHagsValueName, nullptr, &type,
        reinterpret_cast<LPBYTE>(&value), &size
    );
    RegCloseKey(key);

    if (queried == ERROR_FILE_NOT_FOUND) {
        existed = false;
        value = 0;
        return true;
    }
    if (queried != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(DWORD))
        return false;

    existed = true;
    return true;
}

static bool runElevatedRegistryCommand(std::string const& arguments) {
    SHELLEXECUTEINFOA info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = "runas";
    info.lpFile = "reg.exe";
    info.lpParameters = arguments.c_str();
    info.nShow = SW_HIDE;

    if (!ShellExecuteExA(&info)) {
        log::warn("RenderLite: administrator permission was not granted for HAGS");
        return false;
    }

    DWORD exitCode = ERROR_PROCESS_ABORTED;
    WaitForSingleObject(info.hProcess, INFINITE);
    bool gotExitCode = GetExitCodeProcess(info.hProcess, &exitCode);
    CloseHandle(info.hProcess);
    return gotExitCode && exitCode == 0;
}

static void applyHags(std::string const& choice) {
    if (choice == "No change") return;

    auto mod = Mod::get();
    bool backupCaptured = mod->getSavedValue<bool>("hags-backup-captured", false);
    bool backupExisted = mod->getSavedValue<bool>("hags-backup-existed", false);
    DWORD backupValue = static_cast<DWORD>(mod->getSavedValue<int>("hags-backup-value", 0));

    if (choice == "Enabled" || choice == "Disabled") {
        if (!backupCaptured && !readHagsBackup(backupExisted, backupValue)) {
            log::warn("RenderLite: could not read the original HAGS registry value");
            return;
        }

        DWORD wanted = (choice == "Enabled") ? 2 : 1;
        std::string args = std::string("add \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\" /v HwSchMode /t REG_DWORD /d ")
            + std::to_string(wanted) + " /f";
        if (!runElevatedRegistryCommand(args)) {
            log::warn("RenderLite: could not change Hardware-Accelerated GPU Scheduling");
            return;
        }

        if (!backupCaptured) {
            mod->setSavedValue<bool>("hags-backup-captured", true);
            mod->setSavedValue<bool>("hags-backup-existed", backupExisted);
            mod->setSavedValue<int>("hags-backup-value", static_cast<int>(backupValue));
        }
    } else if (choice == "Restore previous value") {
        if (!backupCaptured) {
            log::warn("RenderLite: no previous HAGS value has been saved yet");
            return;
        }

        std::string args;
        if (backupExisted) {
            args = std::string("add \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\" /v HwSchMode /t REG_DWORD /d ")
                + std::to_string(backupValue) + " /f";
        } else {
            args = "delete \"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\" /v HwSchMode /f";
        }

        if (!runElevatedRegistryCommand(args)) {
            log::warn("RenderLite: could not restore the previous HAGS value");
            return;
        }

        mod->setSavedValue<bool>("hags-backup-captured", false);
        mod->setSavedValue<bool>("hags-backup-existed", false);
        mod->setSavedValue<int>("hags-backup-value", 0);
    }
}

static void applyTitleBar();

static std::atomic<bool> s_taskbarHideEnabled{false};

static void setTaskbarVisible(bool visible) {
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) {
        log::warn("RenderLite: Windows taskbar window was not found");
        return;
    }
    ShowWindow(taskbar, visible ? SW_SHOW : SW_HIDE);
}

static void applyTaskbarVisibility(bool hide) {
    s_taskbarHideEnabled.store(hide);
    // Turning the option off must always restore the taskbar immediately.
    setTaskbarVisible(!hide);
}

// While Hide Windows taskbar is enabled, the Windows key temporarily reveals
// the taskbar. It is hidden again two seconds after the most recent key press.
static void startTaskbarWatcher() {
    static std::jthread taskbarThread;
    taskbarThread = std::jthread([](std::stop_token stopToken) {
        bool wasWindowsKeyDown = false;
        ULONGLONG hideAt = 0;

        while (!stopToken.stop_requested()) {
            bool enabled = s_taskbarHideEnabled.load();
            bool windowsKeyDown =
                (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;

            if (!enabled) {
                hideAt = 0;
            } else {
                if (windowsKeyDown && !wasWindowsKeyDown) {
                    setTaskbarVisible(true);
                    hideAt = GetTickCount64() + 2000;
                }

                if (hideAt != 0 && GetTickCount64() >= hideAt) {
                    setTaskbarVisible(false);
                    hideAt = 0;
                }
            }

            wasWindowsKeyDown = windowsKeyDown;
            Sleep(20);
        }
    });
}

static std::mutex s_titleMutex;
static std::string s_titleMode = "Off";
static HWND s_titleHwnd = nullptr;
static std::string s_titleApplied;

// ---------- Restore previous settings ----------

static void restorePreviousSettings() {
    auto mod = Mod::get();

    // Return temporary process settings to neutral values.
    mod->setSettingValue<std::string>("priority-level", "Normal");
    mod->setSettingValue<std::string>("main-thread-priority", "Normal");
    mod->setSettingValue<std::string>("throttling-mode", "Windows default");
    mod->setSettingValue<std::string>("timer-resolution", "Windows default");
    mod->setSettingValue<bool>("priority-boost", false);

    // Restore temporary Windows settings and make their UI values neutral.
    mod->setSettingValue<std::string>("power-plan", "No change");
    mod->setSettingValue<std::string>("gpu-preference", "No change");
    mod->setSettingValue<std::string>("hardware-accelerated-gpu-scheduling", "No change");
    mod->setSettingValue<bool>("focus-mode", false);
    mod->setSettingValue<bool>("hide-windows-taskbar", false);
    mod->setSettingValue<bool>("disable-game-dvr", false);
    mod->setSettingValue<std::string>("fullscreen-optimization", "Windows default");
    mod->setSettingValue<std::string>("title-bar", "Off");

    // GPU preference and HAGS are persistent Windows settings with saved backups.
    if (mod->getSavedValue<bool>("gpu-preference-backup-captured", false)) {
        applyGpuPreference("Windows default");
    }
    if (mod->getSavedValue<bool>("hags-backup-captured", false)) {
        applyHags("Restore previous value");
    }

    // Ensure the active game process uses neutral values even if a setting
    // change did not dispatch its listener.
    applyPriority("Normal");
    s_threadMode = "Normal";
    applyMainThread();
    applyPriorityBoost(false);
    applyThrottling("Windows default");
    applyTimer("Windows default");
    applyPowerPlan("No change");
    applyFocusMode(false);
    applyTaskbarVisibility(false);
    applyGameDvr(false);
    applyFullscreenOptimization("Windows default");

    {
        std::lock_guard<std::mutex> lock(s_titleMutex);
        s_titleMode = "Off";
    }
    applyTitleBar();
    updateRestoreScript();
    log::info("RenderLite: previous Windows and process settings restored");
}

// ---------- Dark window title bar ----------
// A small background thread checks the window every two seconds. This keeps
// the color applied when you switch between fullscreen and windowed mode.

struct FindWindowData {
    DWORD pid;
    HWND result;    // a window with a title bar
    HWND fallback;  // any other game window (for example borderless)
};

static BOOL CALLBACK findGameWindow(HWND hwnd, LPARAM lParam) {
    auto data = reinterpret_cast<FindWindowData*>(lParam);

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != data->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

    LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    if ((style & WS_CAPTION) == WS_CAPTION) {
        data->result = hwnd;
        return FALSE;
    }
    if (!data->fallback) data->fallback = hwnd;
    return TRUE;
}

static void applyTitleBar() {
    std::lock_guard<std::mutex> lock(s_titleMutex);

    // Do nothing until the setting has been changed away from Off
    if (s_titleMode == "Off" && s_titleApplied.empty()) return;

    FindWindowData data{GetCurrentProcessId(), nullptr, nullptr};
    EnumWindows(findGameWindow, reinterpret_cast<LPARAM>(&data));
    HWND target = data.result ? data.result : data.fallback;
    if (!target) return;

    // Already done for this window and this setting
    if (target == s_titleHwnd && s_titleMode == s_titleApplied) return;

    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (!dwm) return;
    auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
        reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute"))
    );
    if (!fn) return;

    BOOL dark = (s_titleMode == "Off") ? FALSE : TRUE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (newer Windows 10 and 11), 19 on older builds
    if (FAILED(fn(target, 20, &dark, sizeof(dark)))) {
        fn(target, 19, &dark, sizeof(dark));
    }

    // 35 = DWMWA_CAPTION_COLOR (Windows 11). 0xFFFFFFFF = back to the default color
    COLORREF color = (s_titleMode == "Pure black") ? 0x00000000 : 0xFFFFFFFF;
    fn(target, 35, &color, sizeof(color));

    // Ask Windows to redraw the title bar (asynchronous, because this can run
    // on the background thread)
    SetWindowPos(target, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                 SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
    RedrawWindow(target, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);

    // Switching the window between its inactive and active look makes the
    // new color show without having to switch to another window
    bool isActive = (GetForegroundWindow() == target);
    PostMessageW(target, WM_NCACTIVATE, isActive ? FALSE : TRUE, 0);
    PostMessageW(target, WM_NCACTIVATE, isActive ? TRUE : FALSE, 0);

    s_titleHwnd = target;
    s_titleApplied = s_titleMode;
}

#endif // GEODE_IS_WINDOWS

// ---------- Setup ----------

$on_mod(Loaded) {
    auto mod = Mod::get();

#ifdef GEODE_IS_WINDOWS
    {
        std::lock_guard<std::mutex> lock(s_titleMutex);
        s_titleMode = mod->getSettingValue<std::string>("title-bar");
    }
    listenForSettingChanges<std::string>("title-bar", [](std::string value) {
        {
            std::lock_guard<std::mutex> lock(s_titleMutex);
            s_titleMode = value;
        }
        applyTitleBar();
    });

    // The joinable thread stops automatically when the mod library unloads.
    static std::jthread titleBarThread;
    titleBarThread = std::jthread([](std::stop_token stopToken) {
        while (!stopToken.stop_requested()) {
            Sleep(2000);
            if (!stopToken.stop_requested()) applyTitleBar();
        }
    });

    s_threadMode = mod->getSettingValue<std::string>("main-thread-priority");

    applyPriority(mod->getSettingValue<std::string>("priority-level"));
    applyPriorityBoost(mod->getSettingValue<bool>("priority-boost"));
    applyThrottling(mod->getSettingValue<std::string>("throttling-mode"));
    applyTimer(mod->getSettingValue<std::string>("timer-resolution"));
    applyPowerPlan(mod->getSettingValue<std::string>("power-plan"));
    applyFocusMode(mod->getSettingValue<bool>("focus-mode"));
    applyTaskbarVisibility(mod->getSettingValue<bool>("hide-windows-taskbar"));
    applyGameDvr(mod->getSettingValue<bool>("disable-game-dvr"));
    applyGpuPreference(mod->getSettingValue<std::string>("gpu-preference"));
    applyFullscreenOptimization(mod->getSettingValue<std::string>("fullscreen-optimization"));

    listenForSettingChanges<std::string>("priority-level", [](std::string value) {
        applyPriority(value);
    });
    listenForSettingChanges<std::string>("main-thread-priority", [](std::string value) {
        s_threadMode = value;
        applyMainThread();
    });
    listenForSettingChanges<bool>("priority-boost", [](bool value) {
        applyPriorityBoost(value);
    });
    listenForSettingChanges<std::string>("throttling-mode", [](std::string value) {
        applyThrottling(value);
    });
    listenForSettingChanges<std::string>("timer-resolution", [](std::string value) {
        applyTimer(value);
    });
    listenForSettingChanges<std::string>("power-plan", [](std::string value) {
        applyPowerPlan(value);
    });
    listenForSettingChanges<bool>("focus-mode", [](bool value) {
        applyFocusMode(value);
    });
    listenForSettingChanges<bool>("hide-windows-taskbar", [](bool value) {
        applyTaskbarVisibility(value);
    });
    startTaskbarWatcher();
    listenForSettingChanges<bool>("disable-game-dvr", [](bool value) {
        applyGameDvr(value);
    });
    listenForSettingChanges<std::string>("gpu-preference", [](std::string value) {
        applyGpuPreference(value);
    });

    listenForSettingChanges<std::string>("hardware-accelerated-gpu-scheduling", [](std::string value) {
        applyHags(value);
    });
    listenForSettingChanges<std::string>("fullscreen-optimization", [](std::string value) {
        applyFullscreenOptimization(value);
    });
    listenForSettingChanges<bool>("restore-previous-settings", [](bool value) {
        if (value) {
            restorePreviousSettings();
            Mod::get()->setSettingValue<bool>("restore-previous-settings", false);
        }
    });
#endif
}
