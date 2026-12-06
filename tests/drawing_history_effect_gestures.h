#pragma once

// The fixture parks the pointer outside the hashed region. These gestures sit
// below the other annotations and cross a 128-pixel tile boundary at x=640.
template<class Checksum>
void CheckDrawingHistoryEffects(HDC canvas, const Checksum& checksum) {
    const POINT start{630,531}, inkPoint{646,535}, whitePoint{680,535};
    MoveDrawingMouse({1400,900});
    const auto baseline = checksum();
    SendMessage(g_hWndMain,WM_KEYDOWN,'R',1);
    MakeUndoGesture(UndoTool::Pen,start,true);
    const auto annotated = checksum();
    const COLORREF ink = GetPixel(canvas,inkPoint.x,inkPoint.y);
    Require(annotated != baseline && ink == COLOR_RED &&
            GetPixel(canvas,whitePoint.x,whitePoint.y) == RGB(255,255,255),
            "Prepare a colored annotation on white for native effect gestures");

    SendMessage(g_hWndMain,WM_KEYDOWN,'X',1);
    MakeUndoGesture(UndoTool::Pen,start,true);
    Require(checksum() != annotated && GetPixel(canvas,inkPoint.x,inkPoint.y) != ink,
            "Freehand blur must change the previously colored annotation");
    PressUndo();
    Require(checksum() == annotated, "Undo freehand blur must restore all preceding ink");

    shiftDown = true;
    SendMessage(g_hWndMain,WM_KEYDOWN,'Y',1);
    shiftDown = false;
    MakeUndoGesture(UndoTool::Box,start,true);
    const COLORREF inside = GetPixel(canvas,whitePoint.x,whitePoint.y);
    Require(checksum() != annotated && GetRValue(inside)==255 && GetGValue(inside)==255 &&
            GetBValue(inside)>0 && GetBValue(inside)<255,
            "Filled yellow highlight must blend the white interior of the rectangle");
    PressUndo();
    Require(checksum() == annotated, "Undo filled highlight must restore both white and annotated pixels");
    PressUndo();
    Require(checksum() == baseline, "Undo must still remove the underlying colored gesture");
    SendMessage(g_hWndMain,WM_KEYDOWN,'R',1);
}
