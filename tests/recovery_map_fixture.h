#pragma once
#include "../src/Recovery.h"
#include <objbase.h>
#include <stdexcept>

struct MapFixture {
    static void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
    HANDLE map{},canvas{};recovery::Shared* shared{};BYTE* pixels{};HANDLE fault{},ack{};wchar_t token[40]{};
    MapFixture(){try{
        GUID guid{};Require(SUCCEEDED(CoCreateGuid(&guid)),"GUID");wchar_t text[40];StringFromGUID2(guid,text,40);
        memcpy(token,text+1,36*sizeof(wchar_t));token[36]=0;wchar_t name[160];
        recovery::ObjectName(name,160,token,L"control");map=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(recovery::Shared),name);
        shared=static_cast<recovery::Shared*>(MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(recovery::Shared)));
        recovery::ObjectName(name,160,token,L"canvas");canvas=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE|SEC_RESERVE,0,recovery::CanvasCapacity*2,name);
        pixels=static_cast<BYTE*>(MapViewOfFile(canvas,FILE_MAP_ALL_ACCESS,0,0,recovery::CanvasCapacity*2));
        recovery::ObjectName(name,160,token,L"fault");fault=CreateEventW(nullptr,TRUE,FALSE,name);
        recovery::ObjectName(name,160,token,L"ack");ack=CreateEventW(nullptr,TRUE,FALSE,name);
        Require(shared&&pixels&&fault&&ack,"Shared mappings and events");
        *shared={};shared->magic=recovery::ProtocolMagic;shared->version=recovery::ProtocolVersion;shared->supervisor=GetCurrentProcessId();
    }
    catch(...){Cleanup();throw;}}
    void Cleanup(){if(shared)UnmapViewOfFile(shared);if(pixels)UnmapViewOfFile(pixels);for(HANDLE h:{map,canvas,fault,ack})if(h)CloseHandle(h);shared=nullptr;pixels=nullptr;map=canvas=fault=ack=nullptr;}
    ~MapFixture(){Cleanup();}
};
