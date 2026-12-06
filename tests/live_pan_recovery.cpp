#include "pch.h"
#include "recovery_map_fixture.h"
#include <iostream>
#include <string>
#include <chrono>

namespace {
POINT pointer{100,100};
BOOL WINAPI ReadTestPointer(POINT* position) { *position=pointer; return TRUE; }
BOOL WINAPI MoveTestPointer(int x,int y) { pointer={x,y}; return TRUE; }
}
// The children have a private desktop. No physical input or global hotkeys are needed.
#define GetCursorPos ReadTestPointer
#define SetCursorPos MoveTestPointer
#define RegisterHotKey(w,id,mods,key) (TRUE)
#define UnregisterHotKey(w,id) (TRUE)
#define SetForegroundWindow(w) (TRUE)
#include "../src/Zoomit.cpp"
#undef SetForegroundWindow
#undef UnregisterHotKey
#undef RegisterHotKey
#undef SetCursorPos
#undef GetCursorPos

namespace {
constexpr DWORD interrupted=41;
void Require(bool condition,const char* why) { if(!condition)throw std::runtime_error(why); }
LiveViewport View(HWND lens) {
    LiveViewport v{};
    Require(SendMessage(lens,WM_USER_GET_LIVE_VIEWPORT,0,reinterpret_cast<LPARAM>(&v))!=0,"read live viewport");
    return v;
}
bool IsOppositeCorner(const RECT& view,const RECT& monitor) {
    const RECT expected{monitor.right-(monitor.right-monitor.left)/2,monitor.bottom-(monitor.bottom-monitor.top)/2,
                        monitor.right,monitor.bottom};
    return EqualRect(&view,&expected)!=FALSE;
}
void SetUpWindows() {
    g_TestMode=true;g_ShowZoomIndicator=FALSE;g_AnimateLiveZoom=FALSE;
    g_fullScreenWorkaround=false;g_OsVersion=WIN10_VERSION;g_SliderZoomLevel=0;
    g_hInstance=GetModuleHandleW(nullptr);g_LiveZoomWheel.Shutdown();
    pSetLayeredWindowAttributes=SetLayeredWindowAttributes;
    pMagInitialize=MagInitialize;pMagSetWindowTransform=MagSetWindowTransform;
    pMagSetWindowSource=MagSetWindowSource;pMagSetWindowFilterList=MagSetWindowFilterList;
    pMagShowSystemCursor=[](BOOL)->BOOL{return TRUE;};
    Require(MagInitialize()!=FALSE,"initialize private magnifier");g_MagnificationReady=true;
    g_hWndMain=CreateWindowW(L"STATIC",L"",WS_POPUP,0,0,0,0,nullptr,nullptr,g_hInstance,nullptr);
    Require(g_hWndMain!=nullptr,"create message receiver");
    WNDCLASSW cls{};cls.hInstance=g_hInstance;cls.lpfnWndProc=LiveZoomWndProc;cls.lpszClassName=L"ZoomItCustomMagnifier";
    Require(RegisterClassW(&cls)!=0,"register private lens");
    g_PenWidth=g_RootPenWidth=2;
    Require(SetWindowLongPtrW(g_hWndMain,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(MainWndProc))!=0,"attach production window procedure");
}
void SetView(HWND lens,float zoom,const RECT& source) {
    Require(SendMessage(lens,WM_USER_SET_ZOOM,EncodeZoomLevel(zoom),reinterpret_cast<LPARAM>(&source))!=0,"set exact live view");
}
void Child(bool recover) {
    Require(recovery::client.Initialize(nullptr) && recovery::client.Supervised(),"attach to parent mappings");
    SetUpWindows();
    if(recover){
        SendMessage(g_hWndMain,recovery::RestoreMessage,0,0);
        Require(IsWindowVisible(g_hWndLiveZoom) && !recovery::client.Recovering(),"reopen lens through normal restoration");
        const auto applied=View(g_hWndLiveZoom);
        Require(applied.factor==2 && IsOppositeCorner(applied.source,applied.monitor),"reapply last pan and factor after restart");
        Require(pointer.x==applied.monitor.right-1 && pointer.y==applied.monitor.bottom-1 &&
                applied.pointer.x==pointer.x && applied.pointer.y==pointer.y,"restore the pointer anchor for the recovered view");
        return;
    }

    SendMessage(g_hWndMain,WM_HOTKEY,LIVE_HOTKEY,0);
    const HWND lens=g_hWndLiveZoom;
    Require(IsWindowVisible(lens) && IsWindow(g_hWndLiveZoomMag),"enter LiveZoom via hotkey");
    const RECT mon=View(lens).monitor;
    RECT start{mon.left,mon.top,mon.left+(mon.right-mon.left)/2,mon.top+(mon.bottom-mon.top)/2};
    SetView(lens,2,start);
    SendMessage(g_hWndMain,WM_USER_SESSION_TICK,0,0);
    const auto before=recovery::client.Statistics();
    Require(before.metadataCommits>0,"seed initial state");
    for(unsigned i=0;i<20;++i)SendMessage(lens,WM_USER_SESSION_TICK,0,0);
    Require(recovery::client.Statistics().metadataCommits==before.metadataCommits,"stationary frames must not publish");
    pointer={start.left+(start.right-start.left)/2,start.top+(start.bottom-start.top)/2};
    SendMessage(lens,WM_USER_SESSION_TICK,0,0);
    Require(recovery::client.Statistics().metadataCommits==before.metadataCommits,"pointer motion within the viewport must not publish");

    pointer={mon.right-1,mon.bottom-1};
    g_SelectionActive=true;
    SendMessage(lens,WM_USER_SESSION_TICK,0,0);
    g_SelectionActive=false;
    Require(recovery::client.Statistics().metadataCommits==before.metadataCommits,"selection must not overwrite live view");
    SendMessage(lens,WM_USER_SESSION_TICK,0,0);
    const auto last=View(lens);
    Require(!EqualRect(&start,&last.source) && IsOppositeCorner(last.source,mon),"last frame reached opposite corner");
    const auto end=recovery::client.Statistics();
    Require(end.metadataCommits==before.metadataCommits+1 && !end.canvasCopies && !end.hashedBytes,"one metadata-only pan");
    // Interrupt only this disposable writer, before any other frame, idle or shutdown message.
    Require(TerminateProcess(GetCurrentProcess(),interrupted)!=FALSE,"stop private writer");
}
void MeasureMetadata(MapFixture& maps) {
    recovery::Client client;
    Require(client.Initialize(maps.token),"attach benchmark client");
    recovery::State state{};state.mode=recovery::Mode::LiveZoom;state.liveActive=1;
    state.monitor={0,0,1920,1080};state.source={0,0,960,540};state.zoom=state.liveZoom=2;
    client.Commit(state);
    constexpr int frames=20000;
    const auto begin=std::chrono::steady_clock::now();
    for(int i=1;i<=frames;++i){
        const LONG x=i%961;const RECT source{x,0,x+960,540};
        client.CommitLiveViewport(state.monitor,source,{x+600,300},2);
    }
    const auto elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-begin).count();
    auto stats=client.Statistics();
    Require(stats.metadataCommits==frames+1 && !stats.canvasCopies && !stats.hashedBytes,"metadata benchmark coverage");
    std::cout<<frames<<" changed viewports, mean "<<elapsed/frames<<" microseconds per publication, no pixel copies.\n";
}
DWORD RunChild(const std::wstring& desktop,const wchar_t* token,bool recover) {
    wchar_t file[32768];
    const auto n=GetModuleFileNameW(nullptr,file,_countof(file));
    Require(n && n<_countof(file),"find test executable");
    std::wstring cmd=L"\""+std::wstring(file)+L"\" --worker --supervised "+token+(recover?L" --recover":L"");
    STARTUPINFOW startup{sizeof(startup)};startup.lpDesktop=const_cast<wchar_t*>(desktop.c_str());
    PROCESS_INFORMATION process{};
    Require(CreateProcessW(file,cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)!=FALSE,"start private child");
    CloseHandle(process.hThread);
    auto close=zoomit::OnExit([&]{CloseHandle(process.hProcess);});
    if(WaitForSingleObject(process.hProcess,8000)!=WAIT_OBJECT_0){
        TerminateProcess(process.hProcess,ERROR_TIMEOUT);WaitForSingleObject(process.hProcess,1000);
        throw std::runtime_error("private child timed out");
    }
    DWORD code{};Require(GetExitCodeProcess(process.hProcess,&code)!=FALSE,"read child result");
    return code;
}
}

int wmain(int argc,wchar_t** argv) {
    try {
        if(argc>1 && wcscmp(argv[1],L"--worker")==0){
            Child(argc>4 && wcscmp(argv[4],L"--recover")==0);
            return 0;
        }
        std::wstring name=L"ZoomItPanRecovery_"+std::to_wstring(GetCurrentProcessId());
        HDESK desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
        if(!desktop){std::cerr<<"private desktop unavailable\n";return 77;}
        auto close=zoomit::OnExit([&]{CloseDesktop(desktop);});
        MapFixture maps;
        Require(RunChild(name,maps.token,false)==interrupted,"writer must stop immediately after the final pan");
        recovery::State latest{};
        Require(recovery::Latest(*maps.shared,latest) && latest.mode==recovery::Mode::LiveZoom && latest.liveZoom==2 &&
            !latest.canvasSequence && IsOppositeCorner(latest.source,latest.monitor) &&
            latest.view.x==latest.monitor.right-1 && latest.view.y==latest.monitor.bottom-1,
            "parent must see final viewport after interruption");
        Require(RunChild(name,maps.token,true)==0,"restarted worker must recover and reapply final viewport");
        MeasureMetadata(maps);
        std::cout<<"Stationary and selection ticks wrote no state. One pan wrote metadata only; a fresh child recovered the last frame.\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
