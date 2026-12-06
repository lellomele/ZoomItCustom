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
    Require(kept>=4 && kept<9,"oldest entries evicted by byte budget");
    Start(history,c,c.Bounds());Require(history.Finish()==Result::Unchanged,"identical full frame consumes no history");
    Start(history,c,{1,1,10,10});c.pixels[c.width+1]=1234;
    Require(history.Cancel()==Result::Changed,"cancel tentative edit");
    Require(history.Count()==kept && history.Bytes()==bytes,"no eviction on cancel or empty commit");
    for(size_t i=0;i<kept;++i){
        Require(history.Undo(c.dc)==Result::Changed,"undo retained entries");
        c.ExpectAll(static_cast<DWORD>(8-i));
    }
    Require(history.Undo(c.dc)==Result::Unchanged && history.Bytes()==0,"empty undo is inert");
}
void Failures() {
    using zoomit::runtime::Api;
    Canvas c(320,130);History history;
    const auto edit=[&]{
        Start(history,c,{4,4,270,5});
        for(int x:{4,140,263})c.pixels[4*c.width+x]=0xffffff;
    };
    const auto checkInk=[&](DWORD ink){
        Require(GdiFlush()!=FALSE,"flush recovery check");
        for(int x:{4,140,263})Require((c.pixels[4*c.width+x]&0xffffff)==ink,"atomic stroke pixels");
    };
    edit();
    zoomit::runtime::FailAt(Api::Capture,2); // fail reading the second tile in Finish
    Require(history.Finish()==Result::Failed && history.Active() && !history.Count(),"failed commit remains cancellable");
    zoomit::runtime::Clear();
    Require(history.Cancel()==Result::Changed,"rollback failed commit");checkInk(0);
    edit();Require(history.Finish()==Result::Changed,"create retryable history");
    zoomit::runtime::FailAt(Api::Graphics,2); // one tile already written by Undo
    Require(history.Undo(c.dc)==Result::Failed && history.Count()==1,"retain entry on mid-undo failure");
    checkInk(0xffffff);zoomit::runtime::Clear();
    Require(history.Undo(c.dc)==Result::Changed && history.Bytes()==0,"retry complete undo");checkInk(0);
    edit();Require(history.Finish()==Result::Changed,"create terminal failure fixture");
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
    Start(history,c,c.Bounds());Require(history.Finish()==Result::Unchanged,"empty action preserves oversized entry");
    Require(history.Undo(c.dc)==Result::Changed && !history.Count(),"oversized action remains undoable");
    Require((c.pixels[9]&0xffffff)==123,"restore original ink");c.pixels[9]=0;c.ExpectAll(0);
}
}
int main(){
    try {BudgetAndFifo();Failures();LargeCanvas();}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    std::cout<<"Byte budget and FIFO order, reversible GDI failures and 6144x3840 single-entry exception passed.\n";
    return 0;
}
