/* Native Windows: threads of the game as fibers, the launcher's pipe, the window and its OpenGL contexts. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "plat.h"

void plat_init(void) {
    SetProcessDPIAware();                      /* real pixels */
    timeBeginPeriod(1);                        /* 1 ms sleeps */
    _setmode(2, _O_BINARY);                    /* file 2 carries the sound */
}
static void (*crash_report)(unsigned, unsigned long long);
static LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    static LONG once;
    if (InterlockedExchange(&once, 1)) Sleep(INFINITE);      /* another thread is already reporting */
    crash_report(e->ExceptionRecord->ExceptionCode, (uintptr_t)e->ExceptionRecord->ExceptionAddress - (uintptr_t)GetModuleHandleA(0));
    return EXCEPTION_CONTINUE_SEARCH;                        /* then Windows ends the program and notes it as usual */
}
void plat_on_crash(void (*report)(unsigned, unsigned long long)) {
    crash_report = report;
    SetUnhandledExceptionFilter(crashed);
}
void plat_sleep_us(int us) {
    static __thread HANDLE timer;
    if (!timer) timer = CreateWaitableTimerExA(0, 0, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -10LL * us;
    if (timer && SetWaitableTimer(timer, &due, 0, 0, 0, FALSE)) WaitForSingleObject(timer, INFINITE);
    else Sleep(1);
}

/* ---------------------------------------------------------------- fibers */
static void (*entry)(int);
static void CALLBACK fiber_start(void* arg) { entry((int)(intptr_t)arg); }
void* plat_fiber_main(void) {
    void* f = ConvertThreadToFiber(0);
    return f ? f : GetCurrentFiber();
}
void* plat_fiber_new(void (*fn)(int), int arg, size_t stack) {
    entry = fn;
    void* f = CreateFiberEx(1 << 16, stack, 0, fiber_start, (void*)(intptr_t)arg);
    if (!f) { puts("STOPPED: cannot create a fiber"); exit(1); }
    return f;
}
void plat_fiber_free(void* fiber) { DeleteFiber(fiber); }
void plat_fiber_switch(void* to) { SwitchToFiber(to); }

int plat_stdin(char* buf, int max) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD waiting = 0, got = 0;
    if (!PeekNamedPipe(h, 0, 0, 0, &waiting, 0) || !waiting) return 0;
    if (!ReadFile(h, buf, waiting < (DWORD)max ? waiting : (DWORD)max, &got, 0)) return 0;
    return (int)got;
}

/* ---------------------------------------------------------------- window and OpenGL */
static HWND window;
static HDC window_dc, render_dc, draw_dc;
static HGLRC render_context, present_context, draw_context;
static BOOL (WINAPI* swap_interval)(int);

static LRESULT CALLBACK events(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (h != window) return DefWindowProcA(h, msg, wp, lp);          /* the hidden drawing windows have nothing to say */
    if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) {
        unsigned long sym = 0;
        if (wp >= 'A' && wp <= 'Z') sym = wp - 'A' + 'a';
        else if (wp == VK_LEFT) sym = 0xff51;
        else if (wp == VK_UP) sym = 0xff52;
        else if (wp == VK_RIGHT) sym = 0xff53;
        else if (wp == VK_DOWN) sym = 0xff54;
        else if (wp == VK_RETURN) sym = 0xff0d;
        else if (wp == VK_ESCAPE) sym = 0xff1b;
        if (sym) plat_key(sym, msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
        if (msg == WM_KEYDOWN || msg == WM_KEYUP) return 0;
    } else if (msg == WM_KILLFOCUS)
        plat_focus_lost();
    else if (msg == WM_SIZE && wp != SIZE_MINIMIZED)
        plat_resized(LOWORD(lp), HIWORD(lp));
    else if (msg == WM_CLOSE) {
        fflush(stdout);
        _exit(0);
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void set_format(HDC dc) {
    PIXELFORMATDESCRIPTOR p = {sizeof p, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    p.cDepthBits = 24;
    if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &p), &p)) { puts("STOPPED: cannot set up OpenGL"); exit(1); }
}

void plat_window(int w, int h, int full, const char* title) {
    WNDCLASSA c = {0};
    c.style = CS_OWNDC;
    c.lpfnWndProc = events;
    c.hInstance = GetModuleHandleA(0);
    c.hCursor = full ? 0 : LoadCursorA(0, (LPCSTR)IDC_ARROW);
    c.hIcon = LoadIconA(0, (LPCSTR)IDI_APPLICATION);
    c.lpszClassName = "ga_recomp";
    RegisterClassA(&c);
    DWORD style = full ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, style, FALSE);
    int x = full ? 0 : (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2;
    int y = full ? 0 : (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
    window = CreateWindowExA(0, c.lpszClassName, title, style, x, y < 0 ? 0 : y, r.right - r.left, r.bottom - r.top, 0, 0,
                             c.hInstance, 0);
    HWND hidden = CreateWindowExA(0, c.lpszClassName, "ga_recomp drawing", WS_POPUP, 0, 0, 1, 1, 0, 0, c.hInstance, 0);
    HWND second = CreateWindowExA(0, c.lpszClassName, "ga_recomp drawing 2", WS_POPUP, 0, 0, 1, 1, 0, 0, c.hInstance, 0);
    if (!window || !hidden || !second) { puts("STOPPED: cannot open a window"); exit(1); }
    window_dc = GetDC(window);
    render_dc = GetDC(hidden);
    set_format(window_dc);
    set_format(render_dc);
    draw_dc = GetDC(second);
    set_format(draw_dc);
    render_context = wglCreateContext(render_dc);
    present_context = wglCreateContext(window_dc);
    draw_context = wglCreateContext(draw_dc);
    if (!render_context || !present_context || !wglShareLists(render_context, present_context) || !draw_context || !wglShareLists(render_context, draw_context) ||
        !wglMakeCurrent(render_dc, render_context)) { puts("STOPPED: cannot set up OpenGL"); exit(1); }
    for (int big = 0; big < 2; big++) {        /* taskbar, Alt+Tab and title bar: the straw hat jolly roger, from the program's folder */
        HANDLE icon = LoadImageA(0, "GA_Game.ico", IMAGE_ICON, GetSystemMetrics(big ? SM_CXICON : SM_CXSMICON),
                                 GetSystemMetrics(big ? SM_CYICON : SM_CYSMICON), LR_LOADFROMFILE);
        if (icon) SendMessageA(window, WM_SETICON, big ? ICON_BIG : ICON_SMALL, (LPARAM)icon);
    }
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
}

void plat_events(void) {
    MSG m;
    while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

void plat_present_current(void) {
    wglMakeCurrent(window_dc, present_context);
    swap_interval = (BOOL (WINAPI*)(int))(void*)wglGetProcAddress("wglSwapIntervalEXT");
}
void plat_drawing_current(void) { wglMakeCurrent(draw_dc, draw_context); }
void plat_swap(void) { SwapBuffers(window_dc); }
void plat_swap_interval(int n) { if (swap_interval) swap_interval(n); }
int plat_refresh_rate(void) {
    DEVMODEA m = {0};
    m.dmSize = sizeof m;
    return EnumDisplaySettingsA(0, ENUM_CURRENT_SETTINGS, &m) && m.dmDisplayFrequency > 1 ? (int)m.dmDisplayFrequency : 60;
}

void (*glXGetProcAddress(const unsigned char* name))(void) { return (void (*)(void))wglGetProcAddress((const char*)name); }
