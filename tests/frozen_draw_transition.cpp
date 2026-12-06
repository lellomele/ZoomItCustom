#include "pch.h"
#include <iostream>
#include <stdexcept>

namespace {
POINT testCursor{320,260};
bool denyCursor{}, controlDown{}, shiftDown{}, tabDown{}, buttonDown{}, historyGesturesOnly{};
unsigned syntheticFrames{};
HCURSOR lastCursorRequest{};

HCURSOR WINAPI ObserveCursor(HCURSOR cursor) {
    lastCursorRequest=cursor;
    return SetCursor(cursor);
}

BOOL WINAPI ReadPointer(POINT* position) {
    if (std::exchange(denyCursor, false)) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    *position = testCursor;
    return TRUE;
}
BOOL WINAPI MovePointer(int x, int y) { testCursor = {x,y}; return TRUE; }
SHORT WINAPI KeyState(int key) {
    const bool down = (key==VK_CONTROL && controlDown) || (key==VK_SHIFT && shiftDown) ||
                      (key==VK_TAB && tabDown) || (key==VK_LBUTTON && buttonDown);
    return down ? SHORT(0x8000) : 0;
}
BOOL WINAPI CapturePrivateFrame(HDC dst, int x, int y, int width, int height,
                                HDC src, int sourceX, int sourceY, DWORD operation) {
    if (GetObjectType(src) == OBJ_DC && (operation & CAPTUREBLT)) {
        ++syntheticFrames;
        return PatBlt(dst, x, y, width, height, WHITENESS);
    }
    return BitBlt(dst, x, y, width, height, src, sourceX, sourceY, operation);
}
}

// Keep native windows, GDI, pen rendering and Magnification. Capture a white frame
// and confine pointer, system settings and key ownership to this private fixture.
#define GetCursorPos ReadPointer
#define SetCursorPos MovePointer
#define SetCursor ObserveCursor
#define GetKeyState KeyState
#define GetAsyncKeyState KeyState
#define RegisterHotKey(w,id,mods,key) (TRUE)
#define UnregisterHotKey(w,id) (TRUE)
#define SetForegroundWindow(w) (TRUE)
#define ClipCursor(r) (TRUE)
#define SystemParametersInfoW(...) (FALSE)
#define MessageBoxW(...) (IDOK)
#define BitBlt CapturePrivateFrame
#include "../src/Zoomit.cpp"
#undef BitBlt
#undef MessageBoxW
#undef SystemParametersInfoW
#undef ClipCursor
#undef SetForegroundWindow
#undef UnregisterHotKey
#undef RegisterHotKey
#undef GetAsyncKeyState
#undef GetKeyState
#undef SetCursorPos
#undef SetCursor
#undef GetCursorPos

namespace {
enum class RestoreFault { None, CursorUnavailable, RejectRequest };
RestoreFault fault{};
unsigned observedFaults{};
LRESULT CALLBACK ObserveLive(HWND window, UINT message, WPARAM word, LPARAM param) {
    if (message == WM_USER_SET_ZOOM && fault != RestoreFault::None) {
        ++observedFaults;
        const auto once = std::exchange(fault, RestoreFault::None);
        if (once == RestoreFault::RejectRequest) return FALSE;
        denyCursor = true;
    }
    return LiveZoomWndProc(window, message, word, param);
}
void Require(bool condition, const char* text) {
    if (!condition) throw std::runtime_error(text);
}
void CheckMonitorOrigins() {
    for (POINT origin : {POINT{0,0}, POINT{-1920,0}, POINT{1920,0}, POINT{0,-1080}}) {
        const RECT monitor{origin.x,origin.y,origin.x+1920,origin.y+1080};
        const RECT source{origin.x+200,origin.y+100,origin.x+1160,origin.y+640};
        POINT live = CapturedDrawPoint({origin.x+680,origin.y+370}, monitor, &source);
        POINT desktop = CapturedDrawPoint({origin.x+960,origin.y+540}, monitor, nullptr);
        Require(live.x == 960 && live.y == 540 && desktop.x == 960 && desktop.y == 540,
                "Draw entry must use canvas-local coordinates on every monitor");
        POINT edge = CapturedDrawPoint({monitor.right-1,monitor.bottom-1},monitor,&source);
        Require(edge.x == 1919 && edge.y == 1079,"Pointer outside the live viewport must land on the canvas");
    }
}
LiveViewport View() {
    LiveViewport view{};
    Require(IsWindowVisible(g_hWndLiveZoom) &&
            SendMessage(g_hWndLiveZoom,WM_USER_GET_LIVE_VIEWPORT,0,reinterpret_cast<LPARAM>(&view)),
            "Expected an active live viewport");
    return view;
}
LRESULT Mode() { return SendMessage(g_hWndMain, WM_TEST_QUERY_MODE, 0, 0); }
void Press(WPARAM command, int key) {
    SendMessage(g_hWndMain,WM_HOTKEY,command,MAKELPARAM(MOD_CONTROL,key));
}
void ExitDraw() {
    SendMessage(g_hWndMain,WM_KEYDOWN,VK_ESCAPE,0);
    const ULONGLONG deadline=GetTickCount64()+1000;
    while ((Mode() & 1) && GetTickCount64()<deadline) {
        MSG msg{};
        while (PeekMessage(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessage(&msg); }
        Sleep(1);
    }
}
BOOL WINAPI LeftMonitorInfo(HMONITOR monitor, LPMONITORINFO info) {
    if (!GetMonitorInfoA(monitor,info)) return FALSE;
    info->rcMonitor = info->rcWork = {-1920,0,0,1080};
    return TRUE;
}
void CheckSecondaryEntry() {
    SendMessage(g_hWndMain,recovery::ResetMessage,0,0);
    auto oldMonitor=pGetMonitorInfo;
    auto reset=zoomit::OnExit([&]{pGetMonitorInfo=oldMonitor;});
    pGetMonitorInfo=LeftMonitorInfo;
    testCursor={-960,540};
    Press(LIVE_HOTKEY,'2');
    SendMessage(g_hWndLiveZoom,WM_USER_FINISH_LIVE_ZOOM_ANIMATION,0,0);
    auto live=View();
    const RECT leftMonitor{-1920,0,0,1080}, source{-1440,270,-480,810};
    Require(EqualRect(&live.monitor,&leftMonitor),"Native LiveZoom must use the simulated left monitor");
    Require(SendMessage(g_hWndLiveZoom,WM_USER_SET_ZOOM,EncodeZoomLevel(2.0f),
                        reinterpret_cast<LPARAM>(&source))!=0,"Center LiveZoom's viewport on the left monitor");
    Press(DRAW_HOTKEY,'3');
    auto canvas=reinterpret_cast<HDC>(SendMessage(g_hWndMain,WM_TEST_QUERY_CANVAS,0,0));
    Require(Mode()==11 && canvas && testCursor.x==-960 && testCursor.y==540,
            "Frozen Draw must place the desktop pointer on the left monitor");
    // Sample the very first pen rendering. No mouse-move message is sent after the shortcut.
    Require(GetPixel(canvas,960,540)==COLOR_RED && GetPixel(canvas,900,540)==RGB(255,255,255),
            "Initial pointer on the left monitor must be painted at its canvas-local center");
}
void CheckTransitions() {
    using zoomit::runtime::Api;
    Press(LIVE_HOTKEY,'2');
    SendMessage(g_hWndLiveZoom, WM_USER_FINISH_LIVE_ZOOM_ANIMATION, 0, 0);
    auto before = View();
    const float factor = 3.25f;
    RECT source = before.monitor;
    source.right = source.left + LONG((before.monitor.right-before.monitor.left)/factor);
    source.bottom = source.top + LONG((before.monitor.bottom-before.monitor.top)/factor);
    Require(SendMessage(g_hWndLiveZoom, WM_USER_SET_ZOOM, EncodeZoomLevel(factor),
                        reinterpret_cast<LPARAM>(&source)) != 0, "Establish exact initial zoom");

    zoomit::runtime::FailAt(Api::Graphics, zoomit::GraphicsSession::PreparationChecks+1);
    Press(DRAW_HOTKEY,'3');
    Require(zoomit::runtime::Calls(Api::Graphics)==zoomit::GraphicsSession::PreparationChecks+1,
            "Reach pen selection after canvas capture");
    zoomit::runtime::Clear();
    auto preserved=View();
    Require(!Mode() && !IsWindowVisible(g_hWndMain) && !SendMessage(g_hWndMain,WM_TEST_QUERY_CANVAS,0,0) &&
            preserved.factor==factor && EqualRect(&preserved.source,&source),
            "Failed pen preparation must leave the preceding LiveZoom intact");

    Press(DRAW_HOTKEY,'3');
    Require(Mode()==11 && !IsWindowVisible(g_hWndLiveZoom) && g_RootPenWidth==5 && g_PenWidth==16,
            "Frozen Draw must use the scaled pen at fractional magnification");
    Require(lastCursorRequest==nullptr,"Stationary Draw must hide the native cursor after releasing the magnifier");
    SendMessage(g_hWndMain,WM_USER_RESTORE_SYSTEM_POINTER,0,0);
    Require(lastCursorRequest==nullptr,"A delayed live cursor restore must not replace the active drawing pen");
    Require(!zoomit::runtime::Calls(Api::Capture) && syntheticFrames==2,
            "Draw must capture the frame once per attempt and allocate no initial Undo");
    auto canvas=reinterpret_cast<HDC>(SendMessage(g_hWndMain,WM_TEST_QUERY_CANVAS,0,0));
    Require(canvas!=nullptr,"Frozen canvas");
    const LPARAM start=MAKELPARAM(100,100), finish=MAKELPARAM(200,100);
    SendMessage(g_hWndMain,WM_MOUSEMOVE,0,start);
    SendMessage(g_hWndMain,WM_LBUTTONDOWN,MK_LBUTTON,start);
    zoomit::runtime::FailAt(Api::Capture,1);
    SendMessage(g_hWndMain,WM_LBUTTONUP,0,finish);
    Require(Mode()==11 && GetPixel(canvas,150,100)==RGB(255,255,255),
            "Failure at the first ink capture must discard the unfinished gesture");
    zoomit::runtime::Clear();
    SendMessage(g_hWndMain,WM_MOUSEMOVE,0,start);
    SendMessage(g_hWndMain,WM_LBUTTONDOWN,MK_LBUTTON,start);
    SendMessage(g_hWndMain,WM_LBUTTONUP,0,finish);
    const auto ink=GetPixel(canvas,150,100);
    Require(ink!=CLR_INVALID && ink!=RGB(255,255,255) && zoomit::runtime::Calls(Api::Capture)>0,
            "First real stroke records recoverable pixels");
    SendMessage(g_hWndMain,WM_RBUTTONDOWN,0,finish);
    const auto ring=reinterpret_cast<HCURSOR>(SendMessage(g_hWndMain,WM_TEST_QUERY_SUSPENDED_CURSOR,0,0));
    Require(Mode()==25 && ring && lastCursorRequest==ring &&
            GetPixel(canvas,150,100)==ink,"Right click suspends with a cursor and preserves the ink");
    SendMessage(g_hWndMain,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(300,200));
    Require(lastCursorRequest==nullptr,"Resuming the pen must hide the suspended ring");
    SendMessage(g_hWndMain,WM_LBUTTONUP,0,MAKELPARAM(400,200));
    Require(GetPixel(canvas,350,200)==ink,"Resume must draw with the original pen");
    controlDown=true;
    SendMessage(g_hWndMain,WM_KEYDOWN,'Z',0);
    Require(GetPixel(canvas,350,200)==RGB(255,255,255) && GetPixel(canvas,150,100)==ink,
            "First Undo restores only the second stroke");
    SendMessage(g_hWndMain,WM_KEYDOWN,'Z',0);
    controlDown=false;
    Require(GetPixel(canvas,150,100)==RGB(255,255,255),"Second Undo restores the frozen frame");

    fault=RestoreFault::CursorUnavailable;
    ExitDraw();
    auto restored=View();
    Require(observedFaults==1 && !denyCursor && !Mode() && restored.factor==factor &&
            EqualRect(&restored.source,&source),"Temporary cursor loss must preserve the exact live view");
    Require(!g_SystemCursorWanted && (GetWindowLongPtrW(g_hWndLiveZoomMag,GWL_STYLE)&MS_SHOWMAGNIFIEDCURSOR),
            "Esc from frozen Draw must restore the magnified cursor");
    Press(DRAW_HOTKEY,'3');
    fault=RestoreFault::RejectRequest;
    ExitDraw();
    Require(observedFaults==2 && !Mode() && !IsWindowVisible(g_hWndLiveZoom) &&
            !SendMessage(g_hWndMain,WM_TEST_QUERY_CANVAS,0,0),"Unrecoverable restoration must release the entire session");
    Press(LIVE_HOTKEY,'2');
    View();
}
void CheckDesktopDrawingCursor() {
    SendMessage(g_hWndMain,recovery::ResetMessage,0,0);
    HCURSOR arrow=LoadCursorW(nullptr,IDC_ARROW);
    ObserveCursor(arrow);
    Press(DRAW_HOTKEY,'3');
    Require(Mode()==3 && lastCursorRequest==nullptr,"Desktop Draw must hide the stationary native arrow");
    SendMessage(g_hWndMain,WM_RBUTTONDOWN,0,MAKELPARAM(120,120));
    auto ring=reinterpret_cast<HCURSOR>(SendMessage(g_hWndMain,WM_TEST_QUERY_SUSPENDED_CURSOR,0,0));
    Require(ring && lastCursorRequest==ring,"Suspended desktop Draw must explicitly select its ring");
    ExitDraw();
    Require(!Mode() && lastCursorRequest==arrow && g_SystemCursorWanted,
            "Leaving desktop Draw must restore the native arrow");
}
void CheckPenContactExit() {
    SendMessage(g_hWndMain, recovery::ResetMessage, 0, 0);
    testCursor = {160, 160};
    Press(LIVE_HOTKEY, '2');
    auto live = View();
    Press(DRAW_HOTKEY, '3');
    constexpr UINT penId = 51;
    const LPARAM point = MAKELPARAM(live.monitor.left + 100, live.monitor.top + 100);
    SendMessage(g_hWndMain, WM_POINTERDOWN, MAKEWPARAM(penId, POINTER_MESSAGE_FLAG_INCONTACT), point);
    Require(g_PenDown && (Mode() & 4), "Pen must begin a real Draw stroke before Esc");
    ExitDraw();
    SendMessage(g_hWndMain, WM_POINTERUP, penId, point);
    const auto after = Mode();
    if (g_PenDown || after != 0)
        std::cerr << "after late pen-up: penDown=" << int(g_PenDown) << ", modeFlags=" << after << '\n';
    Require(!g_PenDown && !after && View().factor == live.factor,
            "Esc with the pen down must release the contact and trace before returning to LiveZoom");
    // A delayed pen release must not consume mouse input in the next Draw session.
    Press(DRAW_HOTKEY, '3');
    SendMessage(g_hWndMain, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(100, 100));
    Require((Mode() & 4) != 0, "Mouse must be able to start the next stroke after an interrupted pen contact");
    SendMessage(g_hWndMain, WM_LBUTTONUP, 0, MAKELPARAM(150, 100));
    ExitDraw();
}
#include "drawing_history_gestures.h"
DWORD WINAPI Worker(LPVOID desktop) {
    if (!SetThreadDesktop(static_cast<HDESK>(desktop))) return 77;
    if (!MagInitialize()) return 77;
    try {
        auto releaseMag=zoomit::OnExit([]{ MagUninitialize(); });
        g_TestMode=true; g_ShowTrayIcon=false; g_ShowZoomIndicator=FALSE;
        g_LiveZoomWheel.Shutdown(); // Directly dispatch messages without installing a global input hook.
        g_hInstance=GetModuleHandleW(nullptr); g_OptionsShown=true; g_PenWidth=g_RootPenWidth=5; g_PenColor=0xff0000ff;
        pMagInitialize=MagInitialize; pMagSetWindowTransform=MagSetWindowTransform; pMagSetWindowFilterList=MagSetWindowFilterList;
        pMagSetWindowSource=MagSetWindowSource; pMagShowSystemCursor=[](BOOL)->BOOL{return TRUE;};
        pSetLayeredWindowAttributes=SetLayeredWindowAttributes; pGetMonitorInfo=GetMonitorInfoA; pMonitorFromPoint=MonitorFromPoint;
        g_OsVersion=WIN10_VERSION; g_fullScreenWorkaround=false; g_SliderZoomLevel=0;
        g_AnimateLiveZoom=FALSE; g_AnimateZoom=FALSE; g_MagnificationReady=true;
        WNDCLASSW cls{}; cls.hInstance=g_hInstance; cls.lpfnWndProc=ObserveLive; cls.lpszClassName=L"ZoomItCustomMagnifier";
        Require(RegisterClassW(&cls)!=0,"Live test class");
        cls.lpfnWndProc=DefWindowProcW; cls.lpszClassName=L"FrozenDrawTransitionTests";
        Require(RegisterClassW(&cls)!=0,"Main test class");
        g_hWndMain=CreateWindowExW(WS_EX_TOOLWINDOW,cls.lpszClassName,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,g_hInstance,nullptr);
        Require(g_hWndMain!=nullptr,"Test main window");
        // Install after WM_CREATE so that tests do not read user settings.
        SetWindowLongPtrW(g_hWndMain,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(MainWndProc));
        auto releaseWindow=zoomit::OnExit([]{ DestroyWindow(g_hWndMain); });
        if (historyGesturesOnly) { CheckHistoryGestures(); return 0; }
        CheckMonitorOrigins();
        CheckTransitions();
        CheckDesktopDrawingCursor();
        CheckSecondaryEntry();
        CheckPenContactExit();
        std::cout << "Frozen Draw transition, monitor coordinates, cursor fallback, undo and ink verified.\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
}

int main(int argc, char** argv) {
    historyGesturesOnly = argc==2 && std::strcmp(argv[1],"--undo-gestures")==0;
    const auto name=L"ZoomItFrozenDrawTest_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64());
    const auto directory=std::filesystem::temp_directory_path()/name;
    if (!std::filesystem::create_directory(directory)) return 1;
    auto remove=zoomit::OnExit([&]{std::error_code error; std::filesystem::remove_all(directory,error);});
    if (!SetEnvironmentVariableW(L"ZOOMIT_TEST_LOG_DIRECTORY",directory.c_str())) return 1;
    HDESK desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if (!desktop) return 77;
    auto releaseDesktop=zoomit::OnExit([&]{CloseDesktop(desktop);});
    HANDLE worker=CreateThread(nullptr,0,Worker,desktop,0,nullptr);
    if (!worker) return 1;
    auto releaseWorker=zoomit::OnExit([&]{CloseHandle(worker);});
    DWORD code=1;
    if (WaitForSingleObject(worker,INFINITE)==WAIT_OBJECT_0) GetExitCodeThread(worker,&code);
    return static_cast<int>(code);
}
