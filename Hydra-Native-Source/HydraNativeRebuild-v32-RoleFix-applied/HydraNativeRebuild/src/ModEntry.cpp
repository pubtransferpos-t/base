#include "HydraRuntime.hpp"
#include "HydraFeatures.hpp"
#include "HydraMenu.hpp"
#include <windows.h>
#include <string>
#include <iterator>
#include <cwchar>

namespace {
using namespace hydra;
constexpr UINT_PTR kTimerId = 0x48594452; // HYDR - keep unique among mods
constexpr UINT kTimerMs = 100;
constexpr int kWaitAttempts = 1200;

HWND g_gameWindow{};
WNDPROC g_previousProc{};
UINT g_startMessage{};
Il2CppRuntime g_runtime;
MethodPointerHooks g_methodHooks;
FeatureState g_state;
FeatureHooks g_features;
NativeMenu g_menu;
bool g_runtimeReady{};
bool g_hooksAttempted{};
bool g_menuStarted{};

BOOL CALLBACK FindGameWindow(HWND window, LPARAM output) {
    DWORD processId = 0; GetWindowThreadProcessId(window, &processId);
    wchar_t className[64]{};
    if (processId == GetCurrentProcessId() && IsWindowVisible(window) &&
        GetClassNameW(window, className, static_cast<int>(std::size(className))) &&
        lstrcmpW(className, L"UnityWndClass") == 0) {
        *reinterpret_cast<HWND*>(output) = window; return FALSE;
    }
    return TRUE;
}

bool RunningInAmongUs() {
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!length || length >= std::size(path)) return false;
    const wchar_t* slash = wcsrchr(path, L'\\');
    return slash && CompareStringOrdinal(slash + 1, -1, L"Among Us.exe", -1, TRUE) == CSTR_EQUAL;
}

void TickOnGameThread() {
    if (!g_runtimeReady) {
        HMODULE game = GetModuleHandleW(L"GameAssembly.dll");
        if (!game) return;
        std::string error;
        if (!g_runtime.Attach(game, error)) { Log("IL2CPP export resolution failed: " + error); return; }
        if (!g_runtime.EnsureCurrentThreadAttached(error)) { Log("IL2CPP thread attach failed: " + error); return; }
        g_state.InitializeDefaults();
        const auto config = GamePath(L"HydraNative.ini");
        g_state.Load(config);
        std::string botInfoError;
        if (g_state.LoadBotInfo(GamePath(L"botinfo.txt"), botInfoError)) {
            Log("Bot watchlist loaded: " + std::to_string(g_state.BotInfoCount()) + " entries" +
                (botInfoError.empty() ? std::string{} : " (" + botInfoError + ")"));
        } else {
            Log("Bot watchlist unavailable: " + botInfoError);
        }
        g_runtimeReady = true;
        Log("IL2CPP initialized on Unity's window thread; configuration and bot watchlist loaded.");
    }

    if (g_hooksAttempted) g_features.Tick();

    if (!g_hooksAttempted) {
        std::string error;
        if (g_features.Install(g_runtime, g_methodHooks, g_state, error)) {
            Log("Native feature hooks initialized.");
        } else {
            Log("Feature hook initialization reported: " + error);
        }
        g_hooksAttempted = true;
    }

    if (!g_menuStarted) {
        std::string error;
        if (g_menu.Start(g_gameWindow, g_state, GamePath(L"HydraNative.ini"), error)) {
            g_menuStarted = true;
            Log("Native menu started (F9).");
        } else {
            Log("Native menu failed: " + error);
        }
    }
}

LRESULT CALLBACK GameWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == g_startMessage) {
        if (!SetTimer(window, kTimerId, kTimerMs, nullptr)) Log("Failed to start game-thread timer");
        return 0;
    }
    if (message == WM_TIMER && wParam == kTimerId) { TickOnGameThread(); return 0; }
    return CallWindowProcW(g_previousProc, window, message, wParam, lParam);
}

bool AttachWindow(HWND window) {
    g_startMessage = RegisterWindowMessageW(L"HydraNativeModStart");
    if (!g_startMessage) { Log("RegisterWindowMessageW failed"); return false; }
    const std::wstring mutexName = L"Local\\ModLoaderWindow" + std::to_wstring(GetCurrentProcessId());
    HANDLE mutex = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (!mutex) { Log("Could not create shared ModLoader window mutex"); return false; }
    const DWORD wait = WaitForSingleObject(mutex, 5000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) { CloseHandle(mutex); Log("Shared mutex timeout"); return false; }
    SetLastError(0);
    const LONG_PTR current = GetWindowLongPtrW(window, GWLP_WNDPROC);
    const DWORD readError = GetLastError();
    bool attached = false;
    if (current != 0 || readError == 0) {
        g_previousProc = reinterpret_cast<WNDPROC>(current);
        if (g_previousProc) {
            SetLastError(0);
            const LONG_PTR previous = SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&GameWindowProc));
            attached = previous != 0 || GetLastError() == 0;
        }
    }
    ReleaseMutex(mutex); CloseHandle(mutex);
    if (!attached) { Log("Could not chain UnityWndClass window procedure"); return false; }
    g_gameWindow = window;
    if (!PostMessageW(window, g_startMessage, 0, 0)) { Log("Could not post main-thread init message"); return false; }
    Log("Chained Unity window procedure using the ModLoader 2.0 shared mutex");
    return true;
}

void Run() {
    RotateLogIfLarge();
    Log("Hydra Native 2.3 initialization started");
    if (!RunningInAmongUs()) { Log("Refusing to load outside Among Us.exe"); return; }
    HWND window = nullptr; HMODULE game = nullptr;
    for (int i = 0; i < kWaitAttempts && !window; ++i) {
        Sleep(100);
        game = GetModuleHandleW(L"GameAssembly.dll");
        EnumWindows(&FindGameWindow, reinterpret_cast<LPARAM>(&window));
    }
    if (!window) { Log(game ? "UnityWndClass not found" : "GameAssembly.dll not loaded"); return; }
    AttachWindow(window);
}
}

extern "C" __declspec(dllexport) void ModStart() {
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&Run), &pinned)) {
        hydra::Log("Could not pin HydraNative.dll"); return;
    }
    Run();
}

BOOL APIENTRY DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
