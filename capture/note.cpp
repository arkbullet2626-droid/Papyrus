
#include <windows.h>
#include <shellscalingapi.h>
#include <cstdio>
static BOOL noAff(HWND,DWORD){return TRUE;}
#define SetWindowDisplayAffinity noAff
#include "../engine/src/notify.h"
static void save(const wchar_t* f){RECT r;GetClientRect(note::s_wnd,&r);int w=r.right,h=r.bottom;BITMAPINFO b{};b.bmiHeader={40,w,-h,1,32};void*p;HDC d=CreateCompatibleDC(0);HBITMAP m=CreateDIBSection(d,&b,0,&p,0,0);SelectObject(d,m);PrintWindow(note::s_wnd,d,3);GdiFlush();FILE*o=_wfopen(f,L"wb");fwrite(&w,4,1,o);fwrite(&h,4,1,o);fwrite(p,4,w*h,o);fclose(o);}
static void go(const wchar_t* t,const wchar_t* d,bool e,const wchar_t* f){note::show(MonitorFromPoint({0,0},1),t,d,e);DWORD z=GetTickCount();MSG m;while(GetTickCount()-z<700)while(PeekMessageW(&m,0,0,0,1)){TranslateMessage(&m);DispatchMessageW(&m);}save(f);}
int main(){SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);go(L"Clip saved",L"0:30  \u00b7  1440p 120 fps  \u00b7  187 MB",false,L"capture\\out\\popup-clip-saved.raw");return 0;}
