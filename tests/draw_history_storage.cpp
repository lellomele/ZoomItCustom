#include "DrawHistory.h"
#include <iostream>
#include <stdexcept>

namespace {
using History=zoomit::DrawHistory;
using Result=History::Result;
void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
struct Canvas {
    int width,height;
    HDC dc{};
    HBITMAP image{};
    HGDIOBJ original{};
    DWORD* pixels{};
    Canvas(int w,int h):width(w),height(h) {
        BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};
        dc=CreateCompatibleDC(nullptr);void* data{};
        if(dc)image=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
        if(image)original=SelectObject(dc,image);
        pixels=static_cast<DWORD*>(data);
        if(!pixels || !original || original==HGDI_ERROR){
            if(image)DeleteObject(image);
            if(dc)DeleteDC(dc);
            throw std::runtime_error("create private DIB");
        }
        std::fill(pixels,pixels+static_cast<size_t>(width)*height,0);
    }
    Canvas(const Canvas&)=delete;
    Canvas& operator=(const Canvas&)=delete;
    ~Canvas(){SelectObject(dc,original);DeleteObject(image);DeleteDC(dc);}
    RECT Bounds()const{return {0,0,width,height};}
    void Fill(DWORD value){
        Require(GdiFlush()!=FALSE,"flush GDI before CPU write");
        std::fill(pixels,pixels+static_cast<size_t>(width)*height,value);
    }
    void ExpectAll(DWORD rgb)const {
        Require(GdiFlush()!=FALSE,"flush GDI before pixel check");
        for(size_t i=0;i<static_cast<size_t>(width)*height;++i)
            Require((pixels[i]&0xffffff)==rgb,"every restored pixel matches");
    }
};
void Start(History& history,Canvas& c,RECT box) {
    Require(history.Begin(c.dc,c.width,c.height) && history.Touch(box),"start transaction");
}
void FullStep(History& history,Canvas& c,DWORD value) {
    Start(history,c,c.Bounds());c.Fill(value);Require(history.Finish()==Result::Changed,"commit full operation");
}
void BudgetAndFifo() {
    Canvas c(2048,2048);History history;
    for(DWORD i=1;i<=9;++i){
        FullStep(history,c,i);
        Require(history.Bytes()<=History::Budget,"normal budget includes indices and pixel data");
        if(i==4)Require(history.Count()==4,"retain legacy depth at exact 4 x 16 MiB boundary");
    }
    const auto kept=history.Count(),bytes=history.Bytes();
    Require(kept>=4 && kept<9 && history.RedoCount()==0,"oldest entries evicted by byte budget");
    Start(history,c,c.Bounds());Require(history.Finish()==Result::Unchanged,"identical full frame consumes no history");
    Start(history,c,{1,1,10,10});c.pixels[c.width+1]=1234;
    Require(history.Cancel()==Result::Changed,"cancel tentative edit");
    Require(history.Count()==kept && history.Bytes()==bytes,"no eviction on cancel or empty commit");
    for(size_t i=0;i<kept;++i){
        Require(history.Undo(c.dc)==Result::Changed,"undo retained entries");
        c.ExpectAll(static_cast<DWORD>(8-i));
        Require(history.Bytes()==bytes && history.Count()==kept-i-1 && history.RedoCount()==i+1,
                "Undo transfers the existing allocation to Redo");
    }
    Require(history.Undo(c.dc)==Result::Unchanged && history.Bytes()==bytes,"empty Undo preserves Redo");
    for(size_t i=1;i<=kept;++i){
        Require(history.Redo(c.dc)==Result::Changed,"redo retained entries");
        c.ExpectAll(static_cast<DWORD>(9-kept+i));
        Require(history.Bytes()==bytes && history.Count()==i && history.RedoCount()==kept-i,
                "Redo and Undo share the original byte budget");
    }
    Require(history.Redo(c.dc)==Result::Unchanged,"Redo stops at the last state");

    // Fork at the first retained action. The freed future must make space for the new branch.
    while(history.Count()>1) Require(history.Undo(c.dc)==Result::Changed,"rewind before branch");
    FullStep(history,c,40);
    Require(history.Count()==2 && !history.RedoCount() && history.Bytes()<bytes,
            "new visible action releases all displaced redo entries");
    Require(history.Undo(c.dc)==Result::Changed,"undo branch");
    c.ExpectAll(static_cast<DWORD>(10-kept));
    history.Clear();
    Require(!history.Bytes() && !history.Count() && !history.RedoCount(),"clear frees both directions");
}
void Failures() {
    using zoomit::runtime::Api;
    Canvas c(320,130);History history;
    const auto edit=[&](DWORD ink){
        Start(history,c,{4,4,270,5});
        for(int x:{4,140,263})c.pixels[4*c.width+x]=ink;
    };
    const auto checkInk=[&](DWORD ink){
        Require(GdiFlush()!=FALSE,"flush recovery check");
        for(int y=0;y<c.height;++y){
            for(int x=0;x<c.width;++x){
                const bool marked=y==4 && (x==4 || x==140 || x==263);
                Require((c.pixels[y*c.width+x]&0xffffff)==(marked ? ink : 0),"atomic stroke pixels");
            }
        }
    };
    edit(0xffffff);
    zoomit::runtime::FailAt(Api::Capture,2); // fail reading the second tile in Finish
    Require(history.Finish()==Result::Failed && history.Active() && !history.Count(),"failed commit remains cancellable");
    zoomit::runtime::Clear();
    Require(history.Cancel()==Result::Changed,"rollback failed commit");checkInk(0);
    edit(0xffffff);Require(history.Finish()==Result::Changed,"create retryable history");
    const auto bytes=history.Bytes();
    for (auto api : {Api::Capture,Api::Graphics,Api::Flush}) {
        // Capture the second tile, write the second tile, or fail flushing after all writes.
        const unsigned occurrence=api==Api::Flush ? 1 : 2;
        for (bool forward : {false,true}) {
            const auto travel=[&]{return forward ? history.Redo(c.dc) : history.Undo(c.dc);};
            const size_t undoBefore=history.Count(),redoBefore=history.RedoCount();
            zoomit::runtime::FailAt(api,occurrence);
            Require(travel()==Result::Failed && zoomit::runtime::Calls(api)>=occurrence,"hit the intended history fault");
            Require(history.Count()==undoBefore && history.RedoCount()==redoBefore && history.Bytes()==bytes,
                    "failed history movement keeps both stacks and accounting");
            checkInk(forward ? 0 : 0xffffff);
            zoomit::runtime::Clear();
            Require(travel()==Result::Changed,"retry complete movement");
            checkInk(forward ? 0xffffff : 0);
        }
    }
    Require(history.Undo(c.dc)==Result::Changed,"rewind before failed branch");
    edit(0);
    Require(history.Finish()==Result::Unchanged,"a no-op retains the old future");
    edit(0x4455);
    Require(history.Undo(c.dc)==Result::Failed && history.Redo(c.dc)==Result::Failed,
            "neither direction is available during a gesture");
    Require(history.Cancel()==Result::Changed,"cancelled edit retains the old future");
    edit(0x8899);
    zoomit::runtime::FailAt(Api::Capture,2);
    Require(history.Finish()==Result::Failed && history.Active(),"failed branch is reversible");
    zoomit::runtime::Clear();
    Require(history.Cancel()==Result::Changed,"release failed branch");
    Require(!history.Count() && history.RedoCount()==1 && history.Bytes()==bytes,"old future survives all three gestures");
    checkInk(0);
    Require(history.Redo(c.dc)==Result::Changed,"redo still works after abandoned branch");
    checkInk(0xffffff);
    zoomit::runtime::FailAt(Api::Flush,1); // all three writes succeeded
    zoomit::runtime::FailAt(Api::Graphics,4); // first rollback write fails
    Require(history.Undo(c.dc)==Result::CanvasLost,"distinguish failed recovery of the canvas");
    zoomit::runtime::Clear();
}
void LargeCanvas() {
    Canvas c(6144,3840);History history; // 90 MiB BGRX; 67.5 MiB visible RGB
    Start(history,c,c.Bounds());Require(history.Finish()==Result::Unchanged && !history.Bytes(),"large unchanged canvas");
    Start(history,c,c.Bounds());c.pixels[9]=123;
    Require(history.Finish()==Result::Changed && history.Bytes()<1024,"sparse change within large touched area");
    FullStep(history,c,0xffffff);
    Require(history.Count()==1 && history.Bytes()>History::Budget,"retain one complete oversized operation");
    const auto bytes=history.Bytes();
    Start(history,c,c.Bounds());Require(history.Finish()==Result::Unchanged,"empty action preserves oversized entry");
    Require(history.Undo(c.dc)==Result::Changed && !history.Count() && history.RedoCount()==1 &&
            history.Bytes()==bytes,"single oversized action stays complete as Redo");
    Require((c.pixels[9]&0xffffff)==123,"restore original ink");
    Require(history.Redo(c.dc)==Result::Changed && history.Count()==1 && !history.RedoCount() &&
            history.Bytes()==bytes,"return single oversized action to Undo");
    c.ExpectAll(0xffffff);
    Require(history.Undo(c.dc)==Result::Changed,"undo oversized action before branching");
    c.pixels[9]=0;c.ExpectAll(0);c.pixels[9]=123;
    Start(history,c,{0,0,20,1});c.pixels[9]=456;
    Require(history.Finish()==Result::Changed && history.Count()==1 && !history.RedoCount() &&
            history.Bytes()<1024,"sparse new branch releases oversized redo");
}
}
int main(){
    try {BudgetAndFifo();Failures();LargeCanvas();}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    std::cout<<"Shared Undo/Redo budget and order, retryable GDI failures, branch lifetime and "
                "6144x3840 single-entry exception passed.\n";
    return 0;
}
