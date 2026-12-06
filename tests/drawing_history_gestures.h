// Runs inside the frozen-Draw fixture on a private desktop.
SIZE undoMonitor{};
BOOL WINAPI UndoMonitorInfo(HMONITOR monitor, LPMONITORINFO info) {
    if (!GetMonitorInfoA(monitor,info)) return FALSE;
    info->rcMonitor = info->rcWork = {0,0,undoMonitor.cx,undoMonitor.cy};
    return TRUE;
}

void MoveDrawingMouse(POINT point, WPARAM buttons = 0) {
    testCursor=point;
    SendMessage(g_hWndMain,WM_MOUSEMOVE,buttons,MAKELPARAM(point.x,point.y));
}

enum class UndoTool { Pen, Box, Arrow, Line, Ellipse };
void MakeUndoGesture(UndoTool tool, POINT start, bool drag) {
    const POINT end{start.x+54,start.y+31};
    controlDown=tool==UndoTool::Box || tool==UndoTool::Arrow;
    shiftDown=tool==UndoTool::Line || tool==UndoTool::Arrow;
    tabDown=tool==UndoTool::Ellipse;
    const WPARAM mods=(controlDown ? MK_CONTROL : 0) | (shiftDown ? MK_SHIFT : 0);
    MoveDrawingMouse(start,mods);
    buttonDown=true;
    Require(SendMessage(g_hWndMain,WM_LBUTTONDOWN,mods|MK_LBUTTON,MAKELPARAM(start.x,start.y))!=0,"Start native gesture");
    if (drag) {
        MoveDrawingMouse({start.x+31,start.y+7},mods|MK_LBUTTON);
        testCursor=end; // Windows can deliver the final coordinates only on button-up.
    }
    buttonDown=false;
    SendMessage(g_hWndMain,WM_LBUTTONUP,mods,MAKELPARAM(testCursor.x,testCursor.y));
    controlDown=shiftDown=tabDown=false;
    MoveDrawingMouse({1400,900});
}

void PressUndo() {
    controlDown=true;
    SendMessage(g_hWndMain,WM_KEYDOWN,'Z',1);
    controlDown=false;
}

void PressRedo() {
    controlDown = true;
    SendMessage(g_hWndMain, WM_KEYDOWN, 'Y', 1);
    controlDown = false;
}

#include "drawing_history_effect_gestures.h"

void CheckHistoryGestures() {
    // Keep the parked pointer outside the sampled area. All ink, including the
    // full motion and tips of arrows, falls inside this rectangle.
    constexpr int width=900, height=610;
    constexpr UndoTool tools[]{UndoTool::Pen,UndoTool::Box,UndoTool::Arrow,UndoTool::Line,UndoTool::Ellipse};
    pGetMonitorInfo=UndoMonitorInfo;
    g_DrawPointer=FALSE;
    g_SnapToGrid=FALSE;
    for (SIZE screen : {SIZE{1920,1080},SIZE{2520,1680},SIZE{3840,2160}}) {
        SendMessage(g_hWndMain,recovery::ResetMessage,0,0);
        undoMonitor=screen;
        testCursor={320,240};
        Press(LIVE_HOTKEY,'2');
        auto view=View();
        RECT area{0,0,screen.cx/2,screen.cy/2};
        Require(view.monitor.right==screen.cx && view.monitor.bottom==screen.cy,"Use requested desktop size");
        Require(SendMessage(g_hWndLiveZoom,WM_USER_SET_ZOOM,EncodeZoomLevel(2),reinterpret_cast<LPARAM>(&area))!=0,"Set live view");
        Press(DRAW_HOTKEY,'3');
        MoveDrawingMouse({1400,900});
        HDC canvas=reinterpret_cast<HDC>(SendMessage(g_hWndMain,WM_TEST_QUERY_CANVAS,0,0));
        Require(canvas && (Mode() & 11)==11,"Enter frozen Draw");
        DrawingDib sample(canvas,{0,0,width,height});
        Require(sample.pixels()!=nullptr,"Create readback bitmap");
        const auto checksum=[&] {
            Require(BitBlt(sample.dc(),0,0,width,height,canvas,0,0,SRCCOPY) && GdiFlush(),"Read drawing pixels");
            auto* p=reinterpret_cast<const DWORD*>(sample.pixels());
            uint64_t hash=14695981039346656037ull;
            for (int i=0;i<width*height;++i) hash=(hash^(p[i]&0xffffffu))*1099511628211ull;
            return hash;
        };
        std::vector<uint64_t> states{checksum()};
        for (int i=0;i<48;++i) {
            POINT start{44+(i%8)*94,34+(i/8)*85};
            MakeUndoGesture(tools[i%5],start,true);
            const auto ink=checksum();
            Require(ink!=states.back(),"Every completed gesture adds visible ink");
            auto* pixels=reinterpret_cast<const DWORD*>(sample.pixels());
            bool advanced=false;
            for (int y=start.y-4;y<=start.y+36 && !advanced;++y)
                for (int x=start.x+46;x<=start.x+58;++x)
                    if ((pixels[y*width+x]&0xffffffu)!=0xffffffu) advanced=true;
            Require(advanced,"Button-up extends each tool beyond its last mouse-move sample");
            states.push_back(ink);
        }
        const auto retained=SendMessage(g_hWndMain,WM_TEST_QUERY_UNDO_BYTES,0,0);
        Require(retained>0 && retained<1024*1024,"48 small annotations use less than one MiB of undo storage");
        // The second stroke crosses previous ink. Its undo must recover all earlier colours.
        MakeUndoGesture(UndoTool::Line,{49,27},true);
        Require(checksum()!=states.back(),"Draw across the first annotation");
        PressUndo();
        Require(checksum()==states.back(),"Restore underlying ink at the intersection");
        MoveDrawingMouse({100,90});
        buttonDown=true;
        SendMessage(g_hWndMain,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(100,90));
        MoveDrawingMouse({170,127},MK_LBUTTON);
        SendMessage(g_hWndMain,WM_CANCELMODE,0,0);
        buttonDown=false;
        MoveDrawingMouse({1400,900});
        Require(Mode()==11 && checksum()==states.back(),"Cancelled freehand restores previous ink");
        for (const auto tool:tools) {
            MakeUndoGesture(tool,{103,99},false);
            Require(checksum()==states.back(),"Clicks without motion leave the canvas unchanged");
        }
        SendMessage(g_hWndMain,WM_KEYDOWN,'K',0);
        const auto blackFrame = checksum();
        Require(blackFrame != states.back() && GetPixel(canvas,screen.cx-20,screen.cy-20) == RGB(0,0,0),
                "Fill complete canvas");
        SendMessage(g_hWndMain,WM_KEYDOWN,'K',0); // Already black: no history entry.
        PressUndo();
        Require(checksum()==states.back() && GetPixel(canvas,screen.cx-20,screen.cy-20)==RGB(255,255,255),"Undo the fill in one step");
        for (size_t i = states.size() - 1; i > 0; --i) {
            PressUndo();
            Require(checksum() == states[i-1], "Each Ctrl+Z undoes one visible gesture in reverse order");
        }
        for (size_t i = 1; i < states.size(); ++i) {
            PressRedo();
            Require(checksum() == states[i], "Each Ctrl+Y restores one visible gesture in original order");
        }
        PressRedo();
        Require(checksum() == blackFrame && GetPixel(canvas,screen.cx-20,screen.cy-20) == RGB(0,0,0),
                "Redo restores the full fill, including areas outside previous annotations");
        PressUndo();
        Require(checksum() == states.back(), "Undo works again after redoing the background fill");
        SendMessage(g_hWndMain,WM_KEYDOWN,'E',0);
        PressUndo();
        Require(checksum() == states.front(), "Erase clears undo");
        PressRedo();
        Require(checksum() == states.front() && GetPixel(canvas,screen.cx-20,screen.cy-20) == RGB(255,255,255),
                "Erase restores the original frame and clears both directions of history");
        CheckDrawingHistoryEffects(canvas);
        std::cout << screen.cx << 'x' << screen.cy << ": 48 gestures retained " << retained
                  << " bytes; undo/redo of 48 gestures, effects, branches, fill and erase passed.\n";
    }
}
