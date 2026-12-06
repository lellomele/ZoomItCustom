#pragma once

// Compare the regional reader against the 1.2.4 renderer fed by independent,
// full pre-gesture images of the area under test. The 2048² canvas gives the
// old 64 MiB snapshot deque a capacity of four. The sample crosses four tiles.
inline void RunHighlightHistoryRegression() {
    using Canvas = drawing_test::Canvas;
    using Result = zoomit::DrawHistory::Result;
    constexpr int side = 2048, x = 102, y = 108;
    static_assert(Canvas::Width == 64 && Canvas::Height == 64);
    zoomit::GraphicsSession nativeCanvas;
    require(nativeCanvas.Allocate({0,0,side,side},5,RGB(255,255,0)), "Prepare highlighter history canvas");
    const HDC canvas = nativeCanvas.canvas, saved = nativeCanvas.saved;
    Canvas expected, sample;
    expected.Gradient(true);
    auto copy = [](HDC dest,int dx,int dy,HDC src,int sx,int sy) {
        require(BitBlt(dest,dx,dy,64,64,src,sx,sy,SRCCOPY) != FALSE, "Copy comparison region");
    };
    copy(canvas,x,y,expected.Dc(),0,0);
    copy(saved,x,y,expected.Dc(),0,0);
    std::vector<std::shared_ptr<Canvas>> steps;
    struct Reference {
        std::shared_ptr<Canvas> before;
        bool changed;
    };
    using ReferenceQueue = std::deque<Reference>;
    ReferenceQueue legacy;
    struct UndoneState {
        std::shared_ptr<Canvas> after;
        ReferenceQueue markerHistory;
    };
    std::vector<UndoneState> future;
    zoomit::DrawHistory history;
    const auto oldColor = g_PenColor;
    auto restore = zoomit::OnExit([&] { g_PenColor = oldColor; });
    g_PenColor = 0x8000ffff;
    Gdiplus::Pen marker(Gdiplus::Color(255,0,0,0),5);
    unsigned operations{};

    auto begin = [&] {
        auto prior = std::make_shared<Canvas>();
        copy(prior->Dc(),0,0,expected.Dc(),0,0);
        steps.push_back(prior);
        ++operations;
        if (legacy.size() == 4) legacy.pop_front();
        legacy.push_back({prior,true});
        require(history.Begin(canvas,side,side), "Start highlighter history gesture");
    };
    auto compare = [&] {
        copy(sample.Dc(),0,0,canvas,x,y);
        const auto actual = sample.Snapshot(), wanted = expected.Snapshot();
        for (size_t i=0; i<actual.size(); ++i) {
            if (((actual[i]^wanted[i]) & 0x00ffffff) == 0) continue;
            std::cerr << "Highlighter gesture " << operations << ", undo depth " << steps.size()
                      << ", pixel (" << i%64 << ',' << i/64 << "), actual/expected RGB "
                      << std::hex << (actual[i]&0xffffff) << '/' << (wanted[i]&0xffffff) << std::dec << '\n';
            require(false, "Regional highlighter differs from 1.2.4 reference");
        }
    };
    auto compareReference = [&] {
        Canvas actualReference, expectedReference;
        require(history.CopyHighlightReference(actualReference.Dc(),{x,y,x+64,y+64},canvas,saved),
                "Read marker reference after history movement");
        if (legacy.empty())
            copy(expectedReference.Dc(),0,0,saved,x,y);
        else
            copy(expectedReference.Dc(),0,0,legacy.front().before->Dc(),0,0);
        const auto actual = actualReference.Snapshot(), wanted = expectedReference.Snapshot();
        for (size_t i=0; i<actual.size(); ++i) {
            if (((actual[i]^wanted[i]) & 0x00ffffff) == 0) continue;
            std::cerr << "Reference after gesture " << operations << ", undo/redo " << history.Count()
                      << '/' << history.RedoCount() << ", logical entries " << legacy.size()
                      << ", pixel " << i%64 << ',' << i/64 << ", actual/expected RGB "
                      << std::hex << (actual[i]&0xffffff) << '/' << (wanted[i]&0xffffff) << std::dec << '\n';
            require(false, "Restored highlighter reference matches snapshot");
        }
    };
    auto fill = [&](RECT local,COLORREF color) {
        begin();
        RECT absolute = local;
        OffsetRect(&absolute,x,y);
        require(history.Touch(absolute), "Capture rectangle before writing");
        HBRUSH brush = CreateSolidBrush(color);
        require(brush != nullptr,"Prepare colored annotation");
        auto release = zoomit::OnExit([&] { DeleteObject(brush); });
        require(FillRect(canvas,&absolute,brush) && FillRect(expected.Dc(),&local,brush), "Paint prior annotation");
        require(history.Finish() == Result::Changed, "Commit colored gesture");
        future.clear();
    };
    auto mark = [&](bool changed=true) {
        begin();
        for (LONG offset : {0L,5L}) {
            const POINT a{5,9+offset}, b{58,44+offset};
            const Gdiplus::Rect local{2,6+offset,60,43};
            const Gdiplus::Rect absolute{x+local.X,y+local.Y,local.Width,local.Height};
            require(history.Touch({absolute.X,absolute.Y,absolute.GetRight(),absolute.GetBottom()}),
                    "Capture highlighter crossing tile edges");
            require(DrawMaskedLine(expected.Dc(),legacy.front().before->Dc(),local,a,b,&marker,false) &&
                    DrawMaskedLine(canvas,saved,absolute,{x+a.x,y+a.y},{x+b.x,y+b.y},&marker,false,&history),
                    "Render both highlighter references");
            compare();
        }
        require(history.Finish() == (changed ? Result::Changed : Result::Unchanged), "Commit highlighted gesture");
        if (changed) {
            future.clear();
        } else {
            steps.pop_back();
            legacy.back().changed = false;
        }
    };
    auto undo = [&] {
        auto after = std::make_shared<Canvas>();
        copy(after->Dc(),0,0,expected.Dc(),0,0);
        require(!steps.empty() && history.Undo(canvas) == Result::Changed, "Undo comparison gesture");
        future.push_back({after,legacy});
        copy(expected.Dc(),0,0,steps.back()->Dc(),0,0);
        steps.pop_back();
        while (!legacy.empty() && !legacy.back().changed) legacy.pop_back();
        if (!legacy.empty()) legacy.pop_back();
        compare();
        compareReference();
    };
    auto redo = [&] {
        require(!future.empty() && history.Redo(canvas) == Result::Changed, "Redo comparison gesture");
        auto before = std::make_shared<Canvas>();
        copy(before->Dc(),0,0,expected.Dc(),0,0);
        steps.push_back(before);
        copy(expected.Dc(),0,0,future.back().after->Dc(),0,0);
        legacy = future.back().markerHistory;
        future.pop_back();
        compare();
        compareReference();
    };
    fill({0,0,64,34}, RGB(0,0,0));                    // This dark reference survives the first legacy eviction.
    mark();                                           // Before eviction, sample the original desktop.
    fill({2,3,44,55}, RGB(201,15,90));
    fill({16,0,63,64}, RGB(233,236,255));
    mark();                                           // At capacity, 1.2.4 sampled the frame after the first gesture.
    undo();
    undo();
    begin();
    require(history.Finish()==Result::Unchanged && history.RedoCount()==2, "Empty click keeps both future gestures");
    steps.pop_back();
    legacy.back().changed = false;
    redo();
    redo();
    undo();
    undo();
    mark();                                           // A branch must not resurrect the evicted original desktop.
    require(future.empty() && !history.RedoCount(),"New marker drops previous branch");
    while (!steps.empty()) undo();                    // The new Undo can go farther than the virtual effect history.
    mark();

    // At this resolution the old budget held exactly four full images. Metadata
    // in the regional history must not discard their color reference prematurely.
    history.Clear();
    steps.clear();
    legacy.clear();
    future.clear();
    expected.Gradient(true);
    require(PatBlt(canvas,0,0,side,side,WHITENESS), "Initialize dense reference case");
    copy(canvas,x,y,expected.Dc(),0,0);
    for (DWORD operation : {BLACKNESS,WHITENESS,BLACKNESS,WHITENESS}) {
        begin();
        require(history.Touch({0,0,side,side}) && PatBlt(canvas,0,0,side,side,operation) &&
                PatBlt(expected.Dc(),0,0,64,64,operation), "Paint an entire dense gesture");
        require(history.Finish() == Result::Changed, "Retain a dense gesture");
        future.clear();
    }
    undo();
    redo();
    undo();
    mark();

    // Repeated K on an already black canvas used to advance the marker's
    // reference, even though no pixel changed. It must not consume real Undo.
    history.Clear();
    steps.clear();
    legacy.clear();
    future.clear();
    expected.Gradient(true);
    copy(canvas,x,y,expected.Dc(),0,0);
    fill({0,0,64,64},RGB(0,0,0));
    for (unsigned repeat=0; repeat<5; ++repeat) {
        begin();
        require(history.Touch({x,y,x+64,y+64}) && PatBlt(canvas,x,y,64,64,BLACKNESS),
                "Repeat unchanged black fill");
        require(history.Finish() == Result::Unchanged && history.Count() == 1, "Empty gestures consume no real Undo");
        steps.pop_back();
        legacy.back().changed = false;
    }
    mark(false);
    require(history.Count() == 1, "Same-color highlight consumes no real Undo");
    undo();
    redo();
    mark(false);
    require(history.Count()==1 && history.RedoCount()==0,
            "Redo restores the marker reference advanced by the original empty fills");
}
