#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/LoadingLayer.hpp>

#include <cctype>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef GEODE_IS_WINDOWS
#include <Windows.h>
#include <TlHelp32.h>
#endif

using namespace geode::prelude;

#ifdef GEODE_IS_WINDOWS

// ---------- Helpers ----------

struct RLPowerThrottlingState {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};

struct RLMemoryPriority {
    ULONG MemoryPriority;
};

using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
using NtSetInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG);
using TimePeriodFn = UINT(WINAPI*)(UINT);
using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

// Runs a command hidden and returns everything it printed
static std::string runCommand(std::string const& cmd) {
    std::string output;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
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

    BOOL ok = CreateProcessA(
        nullptr, buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi
    );
    CloseHandle(writePipe);

    if (ok) {
        char tmp[512];
        DWORD got = 0;
        while (ReadFile(readPipe, tmp, sizeof(tmp), &got, nullptr) && got > 0) {
            output.append(tmp, got);
        }
        WaitForSingleObject(pi.hProcess, 5000);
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

static bool readDword(char const* path, char const* name, DWORD& out) {
    HKEY key;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, path, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD size = sizeof(out);
    DWORD type = 0;
    LONG r = RegQueryValueExA(key, name, nullptr, &type,
                              reinterpret_cast<LPBYTE>(&out), &size);
    RegCloseKey(key);
    return r == ERROR_SUCCESS && type == REG_DWORD;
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
    if (!backup.saved) {
        backup.existed = readDword(path, name, backup.value);
        backup.saved = true;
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
        return "Set-ItemProperty -Path '" + psPath + "' -Name " + name +
               " -Value " + std::to_string(backup.value) + " -Type DWord\n";
    }
    return "Remove-ItemProperty -Path '" + psPath + "' -Name " + name +
           " -ErrorAction SilentlyContinue\n";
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
static bool s_toastChanged = false;
static DWORD s_originalToast = 1;
static std::vector<DWORD> s_loweredPids;   // CPU priority was lowered
static std::vector<DWORD> s_ioPids;        // disk priority was lowered
static std::vector<DWORD> s_memPids;       // memory priority was lowered
static bool s_watcherStarted = false;

static std::string restoreScriptPath() {
    char dir[MAX_PATH] = {};
    DWORD len = GetTempPathA(MAX_PATH, dir);
    if (len == 0 || len > MAX_PATH) return "";
    return std::string(dir) + "renderlite-restore-" +
           std::to_string(GetCurrentProcessId()) + ".ps1";
}

static void startWatcher(std::string const& scriptPath) {
    std::string cmd =
        "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden "
        "-Command \"Wait-Process -Id " + std::to_string(GetCurrentProcessId()) +
        " -ErrorAction SilentlyContinue; "
        "Invoke-Expression (Get-Content -Raw -LiteralPath '" + scriptPath + "'); "
        "Remove-Item -LiteralPath '" + scriptPath + "' -ErrorAction SilentlyContinue\"";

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
    if (s_toastChanged) {
        script +=
            "Set-ItemProperty -Path 'HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications' "
            "-Name ToastEnabled -Value " + std::to_string(s_originalToast) + " -Type DWord\n";
    }
    if (!s_loweredPids.empty()) {
        script += "foreach ($p in @(";
        for (size_t i = 0; i < s_loweredPids.size(); i++) {
            if (i > 0) script += ",";
            script += std::to_string(s_loweredPids[i]);
        }
        script += ")) { try { (Get-Process -Id $p -ErrorAction Stop).PriorityClass = 'Normal' } catch {} }\n";
    }
    script += regRestoreLine(s_dvrConfigBackup, "HKCU:\\System\\GameConfigStore", kDvrConfigName);
    script += regRestoreLine(s_dvrCaptureBackup,
                             "HKCU:\\Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
                             kDvrCaptureName);

    std::string path = restoreScriptPath();
    if (path.empty()) return;

    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << script;
    }

    if (!s_watcherStarted && !script.empty()) {
        startWatcher(path);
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

    HMODULE winmm = LoadLibraryA("winmm.dll");
    if (!winmm) return;

    auto begin = reinterpret_cast<TimePeriodFn>(
        reinterpret_cast<void*>(GetProcAddress(winmm, "timeBeginPeriod"))
    );
    auto end = reinterpret_cast<TimePeriodFn>(
        reinterpret_cast<void*>(GetProcAddress(winmm, "timeEndPeriod"))
    );
    if (!begin || !end) return;

    if (s_timerPeriod != 0) end(static_cast<UINT>(s_timerPeriod));
    if (wanted != 0) begin(static_cast<UINT>(wanted));
    s_timerPeriod = wanted;
}

// ---------- Power plan ----------

static void applyPowerPlan(std::string const& choice) {
    static const char* kBalanced = "381b4222-f694-41f0-9685-ff5bb260df2e";
    static const char* kHigh = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";
    static const char* kUltimateSource = "e9a42b02-d5df-448d-aa00-03f14749eb61";

    if (choice == "No change") {
        if (s_planChanged && !s_originalPlan.empty()) {
            runCommand("powercfg /setactive " + s_originalPlan);
            s_planChanged = false;
            updateRestoreScript();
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
    runCommand("powercfg /setactive " + guid);
    s_planChanged = true;
    updateRestoreScript();
}

// ---------- Background apps ----------

static bool isProtectedProcess(wchar_t const* name) {
    static wchar_t const* skip[] = {
        L"explorer.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe",
        L"services.exe", L"lsass.exe", L"svchost.exe", L"ctfmon.exe",
        L"sihost.exe", L"fontdrvhost.exe", L"audiodg.exe", L"taskmgr.exe",
        L"powershell.exe", L"cmd.exe", L"conhost.exe", L"obs64.exe",
        L"obs32.exe", L"discord.exe", L"steam.exe", L"steamwebhelper.exe",
        L"geometrydash.exe"
    };
    for (auto s : skip) {
        if (_wcsicmp(name, s) == 0) return true;
    }
    return false;
}

// Disk priority: 0 = very low, 1 = low, 2 = normal
static bool setIoPriority(HANDLE process, ULONG value) {
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) return false;
    auto fn = reinterpret_cast<NtSetInformationProcessFn>(
        reinterpret_cast<void*>(GetProcAddress(ntdll, "NtSetInformationProcess"))
    );
    if (!fn) return false;
    // 33 = ProcessIoPriority
    return fn(process, 33, &value, sizeof(value)) >= 0;
}

// Memory priority: 1 = very low, 2 = low, 3 = medium, 4 = below normal, 5 = normal
static bool setMemoryPriority(HANDLE process, ULONG value) {
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    if (!kernel) return false;
    auto fn = reinterpret_cast<SetProcessInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(kernel, "SetProcessInformation"))
    );
    if (!fn) return false;
    RLMemoryPriority info{value};
    // 0 = ProcessMemoryPriority
    return fn(process, 0, &info, sizeof(info)) != 0;
}

static void restoreBackgroundNow() {
    for (DWORD pid : s_loweredPids) {
        HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
        if (h) {
            SetPriorityClass(h, NORMAL_PRIORITY_CLASS);
            CloseHandle(h);
        }
    }
    for (DWORD pid : s_ioPids) {
        HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
        if (h) {
            setIoPriority(h, 2);
            CloseHandle(h);
        }
    }
    for (DWORD pid : s_memPids) {
        HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
        if (h) {
            setMemoryPriority(h, 5);
            CloseHandle(h);
        }
    }
    s_loweredPids.clear();
    s_ioPids.clear();
    s_memPids.clear();
}

// When the game closes normally, the lists above are put back right away
struct RLExitGuard {
    ~RLExitGuard() { restoreBackgroundNow(); }
};
static RLExitGuard s_exitGuard;

static void applyBackground(std::string const& mode, bool reset) {
    if (reset) restoreBackgroundNow();

    DWORD target = 0;
    if (mode == "Medium") target = BELOW_NORMAL_PRIORITY_CLASS;
    else if (mode == "Strongest") target = IDLE_PRIORITY_CLASS;

    if (target != 0) {
        auto mod = Mod::get();
        bool lowerIo = mod->getSettingValue<bool>("background-io");
        bool lowerMemory = mod->getSettingValue<bool>("background-memory");
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W entry{};
            entry.dwSize = sizeof(entry);
            DWORD self = GetCurrentProcessId();

            if (Process32FirstW(snap, &entry)) {
                do {
                    DWORD pid = entry.th32ProcessID;
                    if (pid <= 4 || pid == self) continue;
                    if (isProtectedProcess(entry.szExeFile)) continue;

                    HANDLE h = OpenProcess(
                        PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION,
                        FALSE, pid
                    );
                    if (!h) continue;

                    // Only touch programs that are at normal priority
                    if (GetPriorityClass(h) == NORMAL_PRIORITY_CLASS) {
                        if (SetPriorityClass(h, target)) {
                            s_loweredPids.push_back(pid);
                            if (lowerIo && setIoPriority(h, 1)) {
                                s_ioPids.push_back(pid);
                            }
                            if (lowerMemory && setMemoryPriority(h, 2)) {
                                s_memPids.push_back(pid);
                            }
                        }
                    }
                    CloseHandle(h);
                } while (Process32NextW(snap, &entry));
            }
            CloseHandle(snap);
        }
    }

    updateRestoreScript();
}

// ---------- Focus mode ----------

static DWORD readToast() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    HKEY key;
    if (RegOpenKeyExA(HKEY_CURRENT_USER,
                      "Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications",
                      0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegQueryValueExA(key, "ToastEnabled", nullptr, nullptr,
                         reinterpret_cast<LPBYTE>(&value), &size);
        RegCloseKey(key);
    }
    return value;
}

static void writeToast(DWORD value) {
    HKEY key;
    if (RegCreateKeyExA(HKEY_CURRENT_USER,
                        "Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExA(key, "ToastEnabled", 0, REG_DWORD,
                       reinterpret_cast<BYTE const*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

static void applyFocusMode(bool on) {
    if (on) {
        if (!s_toastChanged) {
            s_originalToast = readToast();
            s_toastChanged = true;
        }
        writeToast(0);
    } else if (s_toastChanged) {
        writeToast(s_originalToast);
        s_toastChanged = false;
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

// ---------- GPU preference ----------

static void applyGpuPreference(std::string const& choice) {
    if (choice == "No change") return;

    char exe[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exe, MAX_PATH)) return;

    HKEY key;
    if (RegCreateKeyExA(HKEY_CURRENT_USER,
                        "Software\\Microsoft\\DirectX\\UserGpuPreferences",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }

    if (choice == "High performance GPU") {
        char const* value = "GpuPreference=2;";
        RegSetValueExA(key, exe, 0, REG_SZ,
                       reinterpret_cast<BYTE const*>(value),
                       static_cast<DWORD>(std::strlen(value) + 1));
    } else if (choice == "Windows default") {
        RegDeleteValueA(key, exe);
    }
    RegCloseKey(key);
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

static std::mutex s_titleMutex;
static std::string s_titleMode = "Off";
static cocos2d::ccColor3B s_titleColor{32, 32, 32};
static HWND s_titleHwnd = nullptr;
static std::string s_titleApplied;
static COLORREF s_titleAppliedColor = CLR_INVALID;

static void applyTitleBar() {
    std::lock_guard<std::mutex> lock(s_titleMutex);

    // Do nothing until the setting has been changed away from Off
    if (s_titleMode == "Off" && s_titleApplied.empty()) return;

    FindWindowData data{GetCurrentProcessId(), nullptr, nullptr};
    EnumWindows(findGameWindow, reinterpret_cast<LPARAM>(&data));
    HWND target = data.result ? data.result : data.fallback;
    if (!target) return;

    // Keep the selected custom color in sync as well as the mode.
    COLORREF color = 0xFFFFFFFF;
    if (s_titleMode == "Pure black") {
        color = RGB(0, 0, 0);
    } else if (s_titleMode == "Custom") {
        color = RGB(s_titleColor.r, s_titleColor.g, s_titleColor.b);
    }
    if (target == s_titleHwnd && s_titleMode == s_titleApplied &&
        color == s_titleAppliedColor) return;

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

    // 35 = DWMWA_CAPTION_COLOR (Windows 11). Custom colors are supported on Windows 11.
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
    s_titleAppliedColor = color;
}

#endif // GEODE_IS_WINDOWS

// ---------- Anti-crash ----------

static bool s_antiCrash = false;
static int s_faults = 0;

static void reportFault(int count) {
    log::error("RenderLite anti-crash: caught an error in PlayLayer::update (in a row: {})", count);
}

class $modify(SafePlayLayer, PlayLayer) {
    void update(float dt) {
#ifdef GEODE_IS_WINDOWS
        // If it keeps failing 120 frames in a row, stop hiding it
        if (s_antiCrash && s_faults < 120) {
            bool faulted = false;
            __try {
                PlayLayer::update(dt);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                faulted = true;
            }
            if (faulted) {
                s_faults++;
                reportFault(s_faults);
            } else {
                s_faults = 0;
            }
            return;
        }
#endif
        PlayLayer::update(dt);
        s_faults = 0;
    }
};

// ---------- Fast loading ----------
// The loading screen does one step per frame, so a very short frame interval
// makes it load faster. The normal frame rate comes back at the main menu.

static double s_originalInterval = 0.0;

class $modify(FastLoadingLayer, LoadingLayer) {
    bool init(bool fromReload) {
#ifdef GEODE_IS_WINDOWS
        rememberMainThread();
#endif
        if (Mod::get()->getSettingValue<bool>("fast-loading")) {
            s_originalInterval = CCDirector::sharedDirector()->getAnimationInterval();
            CCApplication::sharedApplication()->setAnimationInterval(1.0 / 1000.0);
        }
        return LoadingLayer::init(fromReload);
    }
};

class $modify(RLMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        // Loading is done, so put the normal frame rate back
        if (s_originalInterval > 0.0) {
            CCApplication::sharedApplication()->setAnimationInterval(s_originalInterval);
            s_originalInterval = 0.0;
        }

#ifdef GEODE_IS_WINDOWS
        rememberMainThread();

        // Catch programs that were started after the game
        applyBackground(Mod::get()->getSettingValue<std::string>("background-priority"), false);
#endif
        return true;
    }
};

// ---------- Setup ----------

$on_mod(Loaded) {
    auto mod = Mod::get();

    s_antiCrash = mod->getSettingValue<bool>("anti-crash");
    listenForSettingChanges<bool>("anti-crash", [](bool value) {
        s_antiCrash = value;
    });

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
    s_titleColor = mod->getSettingValue<cocos2d::ccColor3B>("title-bar-color");
    listenForSettingChanges<cocos2d::ccColor3B>("title-bar-color", [](cocos2d::ccColor3B value) {
        {
            std::lock_guard<std::mutex> lock(s_titleMutex);
            s_titleColor = value;
        }
        applyTitleBar();
    });

    // Background thread that keeps the title bar color applied
    std::thread([] {
        while (true) {
            Sleep(2000);
            applyTitleBar();
        }
    }).detach();

    s_threadMode = mod->getSettingValue<std::string>("main-thread-priority");

    applyPriority(mod->getSettingValue<std::string>("priority-level"));
    applyPriorityBoost(mod->getSettingValue<bool>("priority-boost"));
    applyThrottling(mod->getSettingValue<std::string>("throttling-mode"));
    applyTimer(mod->getSettingValue<std::string>("timer-resolution"));
    applyPowerPlan(mod->getSettingValue<std::string>("power-plan"));
    applyBackground(mod->getSettingValue<std::string>("background-priority"), true);
    applyFocusMode(mod->getSettingValue<bool>("focus-mode"));
    applyGameDvr(mod->getSettingValue<bool>("disable-game-dvr"));
    applyGpuPreference(mod->getSettingValue<std::string>("gpu-preference"));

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
    listenForSettingChanges<std::string>("background-priority", [](std::string value) {
        applyBackground(value, true);
    });
    listenForSettingChanges<bool>("background-io", [](bool) {
        applyBackground(Mod::get()->getSettingValue<std::string>("background-priority"), true);
    });
    listenForSettingChanges<bool>("background-memory", [](bool) {
        applyBackground(Mod::get()->getSettingValue<std::string>("background-priority"), true);
    });
    listenForSettingChanges<bool>("focus-mode", [](bool value) {
        applyFocusMode(value);
    });
    listenForSettingChanges<bool>("disable-game-dvr", [](bool value) {
        applyGameDvr(value);
    });
    listenForSettingChanges<std::string>("gpu-preference", [](std::string value) {
        applyGpuPreference(value);
    });
#endif
}
