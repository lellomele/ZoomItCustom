#pragma once

// All test ink, including the antialiased edges of the arrow and effects,
// fits inside this region. A stroke crosses the tile boundary at x=640.
void CheckDrawingHistoryEffects(HDC canvas) {
    constexpr int left = 575, top = 485, width = 160, height = 128;
    const POINT start{630,531}, inkPoint{646,535}, whitePoint{680,535};
    MoveDrawingMouse({1400,900});
    DrawingDib sample(canvas, {left,top,width,height});
    Require(sample.pixels() != nullptr, "Create effect comparison bitmap");
    const auto pixels = [&] {
        Require(BitBlt(sample.dc(), 0, 0, width, height, canvas, left, top, SRCCOPY) && GdiFlush(),
                "Read the entire effect region");
        const auto* source = reinterpret_cast<const DWORD*>(sample.pixels());
        std::vector<DWORD> rgb(source, source + width*height);
        for (auto& pixel : rgb) pixel &= 0xffffffu; // GDI's fourth byte is undefined.
        return rgb;
    };
    const auto selectPen = [](int key, bool highlight = false) {
        shiftDown = highlight;
        SendMessage(g_hWndMain, WM_KEYDOWN, key, 1);
        shiftDown = false;
    };

    std::vector<std::vector<DWORD>> states{pixels()};
    selectPen('Y');
    Require((g_PenColor & 0xffffffu) == COLOR_YELLOW && !PEN_COLOR_HIGHLIGHT(g_PenColor),
            "Plain Y still selects solid yellow");
    selectPen('R');
    const DWORD red = g_PenColor;
    PressRedo();
    Require(g_PenColor == red && pixels() == states.front(), "Empty Ctrl+Y preserves pixels and pen");

    MakeUndoGesture(UndoTool::Pen, start, true);
    states.push_back(pixels());
    Require(GetPixel(canvas,inkPoint.x,inkPoint.y) == COLOR_RED, "Red freehand has visible ink");
    selectPen('B');
    MakeUndoGesture(UndoTool::Line, start, true);
    states.push_back(pixels());
    Require(GetPixel(canvas,start.x+1,start.y+1) == COLOR_BLUE, "Blue line crosses red ink");

    selectPen('X');
    MakeUndoGesture(UndoTool::Pen, start, true);
    states.push_back(pixels());

    selectPen('G', true);
    Require(PEN_COLOR_HIGHLIGHT(g_PenColor), "Select freehand highlighter");
    MakeUndoGesture(UndoTool::Pen, {start.x,start.y+5}, true);
    states.push_back(pixels());

    selectPen('Y', true);
    Require(GetPixel(canvas,whitePoint.x,whitePoint.y) == RGB(255,255,255), "Highlight starts on white");
    MakeUndoGesture(UndoTool::Box, start, true);
    states.push_back(pixels());
    const COLORREF inside = GetPixel(canvas,whitePoint.x,whitePoint.y);
    Require(GetRValue(inside) == 255 && GetGValue(inside) == 255 &&
            GetBValue(inside) > 0 && GetBValue(inside) < 255, "Yellow rectangle blends the interior");
    for (size_t i = 1; i < states.size(); ++i)
        Require(states[i] != states[i-1], "Every gesture changes at least one visible pixel");

    for (size_t i = states.size() - 1; i > 0; --i) {
        PressUndo();
        Require(pixels() == states[i-1], "Undo exactly restores every pixel of each overlapping gesture");
    }

    selectPen('B');
    const DWORD blue = g_PenColor;
    MakeUndoGesture(UndoTool::Box, start, false);
    g_SelectionActive = true;
    PressRedo();
    g_SelectionActive = false;
    Require(pixels() == states.front(), "A pending redo cannot alter the image during selection");
    // Test Ctrl+Y while a new stroke is in progress, then cancel that stroke.
    MoveDrawingMouse(start);
    buttonDown = true;
    SendMessage(g_hWndMain, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start.x,start.y));
    MoveDrawingMouse({650,550}, MK_LBUTTON);
    const auto unfinished = pixels();
    PressRedo();
    Require((Mode() & 4) && g_PenColor == blue && pixels() == unfinished,
            "Ctrl+Y during a stroke preserves the pen and the in-progress image");
    SendMessage(g_hWndMain, WM_CANCELMODE, 0, 0);
    buttonDown = false;
    MoveDrawingMouse({1400,900});
    Require(pixels() == states.front(), "Cancelled gesture returns to the preceding frame");

    for (size_t i = 1; i < states.size(); ++i) {
        PressRedo();
        Require(g_PenColor == blue && pixels() == states[i],
                "Redo restores exact overlapping effects after a pen change, empty click and cancelled stroke");
    }
    PressRedo();
    Require(g_PenColor == blue && pixels() == states.back(), "Extra redo is inert at the newest image");

    PressUndo();
    MakeUndoGesture(UndoTool::Arrow, {620,525}, true);
    const auto branch = pixels();
    Require(branch != states.back() && branch != states[states.size()-2], "A new visible gesture starts a branch");
    PressRedo();
    Require(pixels() == branch, "A new visible gesture discards the old future");
    PressUndo();
    Require(pixels() == states[states.size()-2], "Undo the alternate gesture");
    SendMessage(g_hWndMain, WM_RBUTTONDOWN, 0, MAKELPARAM(1400,900));
    Require(Mode() == 25, "Suspend Draw over LiveZoom");
    PressRedo();
    Require(Mode() == 25 && g_PenColor == blue && pixels() == branch,
            "Redo while suspended preserves the ring, the pen and the exact branch");
    selectPen('R'); // Keep the initial pen deterministic for the next desktop size.
}
