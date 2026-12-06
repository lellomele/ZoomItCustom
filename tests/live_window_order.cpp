#include "pch.h"
#include <iostream>
#include <stdexcept>

namespace {
bool counting{};
unsigned stackWrites{}, childRefreshes{};
HWND child{};

BOOL WINAPI FixedCursor(POINT* position) { *position = {120, 120}; return TRUE; }
BOOL WINAPI CountPosition(HWND window, HWND after, int x, int y, int width, int height, UINT flags) {
    if (counting && after == HWND_TOPMOST) ++stackWrites;
    return SetWindowPos(window, after, x, y, width, height, flags);
}
BOOL WINAPI CountRefresh(HWND window, const RECT* area, BOOL erase) {
    if (counting && window && window == child) ++childRefreshes;
    return window && InvalidateRect(window, area, erase);
}
}

// Use the production window procedure and native magnifier. All input is synthetic.
#define GetCursorPos FixedCursor
#define SetCursorPos(x,y) (TRUE)
#define RegisterHotKey(w,id,mods,key) (TRUE)
#define UnregisterHotKey(w,id) (TRUE)
#define SetForegroundWindow(w) (TRUE)
#define SetWindowPos CountPosition
#define InvalidateRect CountRefresh
#include "../src/Zoomit.cpp"
#undef InvalidateRect
#undef SetWindowPos
#undef SetForegroundWindow
#undef UnregisterHotKey
#undef RegisterHotKey
#undef SetCursorPos
#undef GetCursorPos

namespace {
void Require(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}
HWND VisibleAbove(HWND window) {
    HWND above = GetWindow(window, GW_HWNDPREV);
    for (unsigned inspected = 0; above && !IsWindowVisible(above); ++inspected) {
        Require(inspected < 64, "unexpected window stack on private desktop");
        above = GetWindow(above, GW_HWNDPREV);
    }
    return above;
}
void CheckFrame(HWND host, HWND label, unsigned expectedWrites) {
    stackWrites = childRefreshes = 0;
    counting = true;
    SendMessage(host, WM_USER_SESSION_TICK, 0, 0);
    counting = false;
    Require(stackWrites == expectedWrites, "unexpected number of topmost writes");
    Require(childRefreshes == 1, "stationary frames must still invalidate the native magnifier");
    Require(VisibleAbove(host) == label && (!label || !VisibleAbove(label)), "incorrect visible order");
}
void Run() {
    g_TestMode = true;
    g_ShowZoomIndicator = FALSE; // The fixture explicitly shows the persistent floor label.
    g_AnimateLiveZoom = FALSE;
    g_fullScreenWorkaround = false;
    g_OsVersion = WIN10_VERSION;
    g_SliderZoomLevel = 0;
    g_hInstance = GetModuleHandleW(nullptr);
    pSetLayeredWindowAttributes = SetLayeredWindowAttributes;
    pMagInitialize = MagInitialize;
    pMagSetWindowTransform = MagSetWindowTransform;
    pMagSetWindowSource = MagSetWindowSource;
    pMagSetWindowFilterList = MagSetWindowFilterList;
    pMagShowSystemCursor = [](BOOL) -> BOOL { return TRUE; };
    Require(MagInitialize() != FALSE, "initialize native magnifier");
    g_MagnificationReady = true;
    auto closeMagnifier = zoomit::OnExit([] { MagUninitialize(); });
    WNDCLASSW type{};
    type.hInstance = g_hInstance;
    type.lpfnWndProc = LiveZoomWndProc;
    type.lpszClassName = L"ZoomItTestLiveWindowOrder";
    Require(RegisterClassW(&type) != 0, "register native host");
    HWND host = g_hWndLiveZoom = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW,
        type.lpszClassName, L"", WS_POPUP | WS_CLIPSIBLINGS, 0, 0, 0, 0, nullptr, nullptr, g_hInstance, nullptr);
    auto closeWindows = zoomit::OnExit([&] { if (host) DestroyWindow(host); g_ZoomIndicator.Destroy(); });
    child = g_hWndLiveZoomMag;
    Require(host && IsWindow(child), "create native host and child");
    for (float factor : {1.0f, 2.0f}) {
        LiveViewport view{};
        Require(SendMessage(host, WM_USER_GET_LIVE_VIEWPORT, 0, reinterpret_cast<LPARAM>(&view)) != 0,
                "read native viewport");
        RECT source = view.monitor;
        source.right = source.left + static_cast<LONG>((source.right - source.left) / factor);
        source.bottom = source.top + static_cast<LONG>((source.bottom - source.top) / factor);
        Require(SendMessage(host, WM_USER_SET_ZOOM, EncodeZoomLevel(factor), reinterpret_cast<LPARAM>(&source)) != 0,
                "set exact zoom");
        HWND label{};
        if (factor == 1) {
            Require(g_ZoomIndicator.Ensure() == 0 && g_ZoomIndicator.Show(factor, view.monitor, 96, true) == 0,
                    "present persistent label");
            label = g_ZoomIndicator.Window();
        } else {
            g_ZoomIndicator.Hide();
        }
        for (unsigned i = 0; i < 10; ++i) CheckFrame(host, label, 0);

        HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 10, 10, 30, 30,
                                     nullptr, nullptr, g_hInstance, nullptr);
        Require(popup != nullptr, "create competing popup");
        auto closePopup = zoomit::OnExit([&] { DestroyWindow(popup); });
        Require(SetWindowPos(popup, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE, "raise popup");
        Require(VisibleAbove(label ? label : host) == popup, "popup must start above the lens and label");
        CheckFrame(host, label, label ? 2 : 1);
        CheckFrame(host, label, 0);

        if (factor == 2) {
            std::vector<HWND> hidden;
            auto closeHidden = zoomit::OnExit([&] { for (HWND window : hidden) DestroyWindow(window); });
            for (unsigned index = 0; index < 12; ++index) {
                HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
                                              0, 0, 5, 5, nullptr, nullptr, g_hInstance, nullptr);
                Require(window != nullptr, "create hidden competitor");
                hidden.push_back(window);
                Require(SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)
                            != FALSE && !IsWindowVisible(window), "raise hidden competitor");
                Require(!VisibleAbove(host), "hidden competitor obscured the lens");
                if (index == 0) {
                    bool found{};
                    unsigned depth{};
                    for (HWND previous = GetWindow(host, GW_HWNDPREV); previous && depth++ < 64;
                         previous = GetWindow(previous, GW_HWNDPREV)) {
                        if (previous == window) found = true;
                    }
                    Require(found, "hidden competitor must precede the lens");
                    CheckFrame(host, nullptr, 0);
                }
            }
            // More than eight invisible predecessors exhaust the bounded lookup.
            // A conservative promotion must still refresh the child and restore
            // the inexpensive path on the following frame.
            CheckFrame(host, nullptr, 1);
            CheckFrame(host, nullptr, 0);
        }
    }
}
DWORD WINAPI OnPrivateDesktop(void* desktop) {
    if (!SetThreadDesktop(static_cast<HDESK>(desktop))) return 77;
    try { Run(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
}
int main() {
    const std::wstring name = L"ZoomItOrderTest_" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop) return 77;
    auto closeDesktop = zoomit::OnExit([&] { CloseDesktop(desktop); });
    HANDLE worker = CreateThread(nullptr, 0, OnPrivateDesktop, desktop, 0, nullptr);
    if (!worker) return 1;
    auto closeWorker = zoomit::OnExit([&] { CloseHandle(worker); });
    DWORD status = 1;
    return WaitForSingleObject(worker, INFINITE) == WAIT_OBJECT_0 && GetExitCodeThread(worker, &status)
        ? static_cast<int>(status) : 1;
}
