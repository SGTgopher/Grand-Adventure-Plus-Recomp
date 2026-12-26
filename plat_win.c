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

/* ---------------------------------------------------------------- sound */
#include "sound_store.h"
#define PIECE 320
#define OUT_PIECES 5
static HWAVEOUT out;
static HANDLE out_done, out_ready;
static int out_silent;

static int out_open(void) {
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 32000, 128000, 4, 16, 0};
    return waveOutOpen(&out, WAVE_MAPPER, &f, (DWORD_PTR)out_done, 0, CALLBACK_EVENT) == MMSYSERR_NOERROR;
}
static DWORD WINAPI sound_thread(void* unused) {
    static short data[OUT_PIECES][PIECE][2];
    static WAVEHDR head[OUT_PIECES];
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    out_done = CreateEventA(0, FALSE, FALSE, 0);
    int ok = out_open();
    SetEvent(out_ready);
    if (!ok) { out = 0; return 0; }
    for (int i = 0; i < OUT_PIECES; i++) head[i].dwFlags = WHDR_DONE;
    for (;;) {
        for (int i = 0; i < OUT_PIECES; i++) {
            WAVEHDR* h = &head[i];
            if (!(h->dwFlags & WHDR_DONE)) continue;
            if (h->lpData) waveOutUnprepareHeader(out, h, sizeof *h);
            store_take(data[i][0], PIECE, out_silent);
            *h = (WAVEHDR){(LPSTR)data[i], sizeof data[i]};
            if (waveOutPrepareHeader(out, h, sizeof *h) || waveOutWrite(out, h, sizeof *h)) {      /* the device went away: ask for the present one */
                printf("[sound] the sound output is gone; looking for another\n");
                waveOutReset(out);
                for (int k = 0; k < OUT_PIECES; k++) if (head[k].lpData) waveOutUnprepareHeader(out, &head[k], sizeof *h), head[k] = (WAVEHDR){.dwFlags = WHDR_DONE};
                waveOutClose(out);
                while (!out_open()) Sleep(1000);
                break;
            }
        }
        WaitForSingleObject(out_done, 20);
    }
    return 0;
}
int plat_sound_open(int silent) {
    out_silent = silent;
    out_ready = CreateEventA(0, TRUE, FALSE, 0);
    CloseHandle(CreateThread(0, 0, sound_thread, 0, 0, 0));
    WaitForSingleObject(out_ready, 5000);
    return out != 0;
}
void plat_sound(const short* lr, int n) { store_put(lr, n); }
void plat_urgent(void) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }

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
/* The window has a thread of its own: an open menu, or a window being dragged, keeps its thread busy, and the game goes on.
   Its menu bar lies in the window; in full screen a bar of its own comes up while the mouse is at the top edge (or the game is paused). */
static HWND window, bar;
static HMENU menu;
static HDC window_dc, render_dc, draw_dc;
static HGLRC render_context, present_context, draw_context;
static BOOL (WINAPI* swap_interval)(int);
static int is_full, menu_open, bar_on, full_w, full_h;
static DWORD moved_at;                                       /* full screen: the pointer shows for a moment after it moved */
static POINT pointer;

enum { M_PAUSE = 1, M_STEP, M_SHOT, M_FOLDER, M_RESTART, M_CLOSE, M_FULL, M_CONTROLS, M_ABOUT, M_VALUE = 100 };
/* the choices: which setting (SET_.., plat.h) becomes which value */
static struct { int set, value; } choice[128];
static int choices;
static void item(HMENU m, int id, const char* text) { AppendMenuA(m, MF_STRING, id, text); }
static void pick(HMENU m, int set, int value, const char* text) {
    choice[choices].set = set, choice[choices].value = value;
    AppendMenuA(m, MF_STRING, M_VALUE + choices++, text);
}
static HMENU sub(HMENU m, const char* text) { HMENU s = CreatePopupMenu(); AppendMenuA(m, MF_POPUP, (UINT_PTR)s, text); return s; }
static void line(HMENU m) { AppendMenuA(m, MF_SEPARATOR, 0, 0); }

static void make_menu(void) {
    HMENU m, s;
    char t[40];
    menu = CreateMenu();
    m = sub(menu, "&Game");
    item(m, M_PAUSE, "&Pause\tF5"); item(m, M_STEP, "&Next frame\tF6"); line(m);
    item(m, M_SHOT, "Take a &screenshot\tF12"); item(m, M_FOLDER, "Open the screenshots &folder"); line(m);
    item(m, M_RESTART, "&Restart the game..."); item(m, M_CLOSE, "&Close the game\tEsc");
    m = sub(menu, "&Display");
    item(m, M_FULL, "&Full screen\tAlt+Enter"); line(m);
    s = sub(m, "&Shape"); pick(s, SET_SHAPE, 0, "4:3"); pick(s, SET_SHAPE, 1, "16:9"); pick(s, SET_SHAPE, 2, "21:9"); pick(s, SET_SHAPE, 3, "Widescreen");
    s = sub(m, "&Window size");
    static const int sizes[][2] = {{640, 480}, {1280, 960}, {1920, 1440}, {1280, 720}, {1920, 1080}, {2560, 1440}, {1720, 720}, {2560, 1080}, {3440, 1440}};
    for (int i = 0; i < 9; i++) {
        if (i && i % 3 == 0) line(s);
        snprintf(t, sizeof t, "%d x %d   (%s)", sizes[i][0], sizes[i][1], i < 3 ? "4:3" : i < 6 ? "16:9" : "21:9");
        pick(s, SET_SIZE, sizes[i][0] << 16 | sizes[i][1], t);
    }
    line(m);
    s = sub(m, "Frame &counter");
    static const char* corners[] = {"Off", "Top left", "Top right", "Bottom left", "Bottom right"};
    for (int i = 0; i < 5; i++) pick(s, SET_COUNTER, i, corners[i]);
    m = sub(menu, "G&raphics");
    s = sub(m, "&Resolution"); pick(s, SET_SCALE, 0, "Native (matches the window)"); line(s);
    for (int i = 1; i < 7; i++) { snprintf(t, sizeof t, "%dx   (%d x %d)", i, 512 * i, 448 * i); pick(s, SET_SCALE, i, t); }
    s = sub(m, "&Edge smoothing"); pick(s, SET_AA, 0, "Off"); pick(s, SET_AA, 2, "2x"); pick(s, SET_AA, 4, "4x"); pick(s, SET_AA, 8, "8x");
    s = sub(m, "&Frame rate"); pick(s, SET_RATE, 30, "30"); pick(s, SET_RATE, 60, "60   (the game's own)"); line(s);
    static const int rates[] = {75, 90, 100, 120, 144, 165, 240};
    int most = plat_refresh_rate();
    for (int native = 0; native < 2; native++) {
        HMENU r = sub(s, native ? "&Native cap, in fights (experimental)" : "&Interpolated cap");
        for (int i = 0; i < 7; i++) {
            snprintf(t, sizeof t, rates[i] > most ? "%d   (this monitor shows %d)" : "%d", rates[i], most);
            pick(r, SET_RATE, rates[i] | (native ? RATE_NATIVE : 0), t);
        }
        pick(r, SET_RATE, native ? RATE_NATIVE : 0, "Match the monitor");
    }
    s = sub(m, "&Textures"); pick(s, SET_LOOK, 0, "Original"); pick(s, SET_LOOK, 1, "Anime Colors"); pick(s, SET_LOOK, 2, "Anime Colors, sharp");
    m = sub(menu, "&Sound");
    pick(m, SET_VOLUME, 0, "Off"); line(m);
    for (int i = 25; i <= 100; i += 25) { snprintf(t, sizeof t, "%d %%", i); pick(m, SET_VOLUME, i, t); }
    m = sub(menu, "&Help");
    item(m, M_CONTROLS, "&Controls..."); item(m, M_ABOUT, "&What needs a restart...");
}

/* the marks, just before a menu opens */
static void mark_menu(void) {
    CheckMenuItem(menu, M_PAUSE, menu_get(SET_PAUSED) ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(menu, M_FULL, is_full ? MF_CHECKED : MF_UNCHECKED);
    for (int i = 0; i < choices; i++) {
        int off = !menu_can(choice[i].set, choice[i].value);
        MENUITEMINFOA info = {sizeof info};
        info.fMask = MIIM_STATE | MIIM_FTYPE;
        info.fType = MFT_RADIOCHECK;
        info.fState = (menu_get(choice[i].set) == choice[i].value ? MFS_CHECKED : 0) | (off ? MFS_GRAYED : 0);
        SetMenuItemInfoA(menu, M_VALUE + i, FALSE, &info);
    }
}

static void show_bar(int on) {
    if (on == bar_on) return;
    bar_on = on;
    /* A window exactly as large as the screen is shown by the card directly, and nothing can lie over it: one row more, below the edge */
    if (is_full) SetWindowPos(window, 0, 0, 0, full_w, full_h + on, SWP_NOZORDER | SWP_NOACTIVATE);
    if (on) { DrawMenuBar(bar); SetWindowPos(bar, HWND_TOPMOST, 0, 0, full_w, GetSystemMetrics(SM_CYMENU), SWP_NOACTIVATE | SWP_SHOWWINDOW); SetCursor(LoadCursorA(0, (LPCSTR)IDC_ARROW)); }
    else ShowWindow(bar, SW_HIDE);
}

static void set_window(int w, int h, int full) {
    DWORD style = full ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    RECT r = {0, 0, w, h};
    show_bar(0);
    is_full = full;
    if (full) full_w = w, full_h = h;
    if (IsZoomed(window) || IsIconic(window)) ShowWindow(window, SW_RESTORE);
    if (full) { SetMenu(window, 0); SetMenu(bar, menu); }
    else { SetMenu(bar, 0); SetMenu(window, menu); }
    SetWindowLongPtrA(window, GWL_STYLE, style | (IsWindowVisible(window) ? WS_VISIBLE : 0));
    AdjustWindowRect(&r, style, !full);
    int x = full ? 0 : (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2, y = full ? 0 : (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
    SetWindowPos(window, HWND_TOP, x, y < 0 ? 0 : y, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | (full ? 0 : SWP_NOACTIVATE));
    if (full && IsWindowVisible(window)) SetForegroundWindow(window);
    if (!full) SetCursor(LoadCursorA(0, (LPCSTR)IDC_ARROW));
}

static void command(int id) {
    if (id >= M_VALUE && id < M_VALUE + choices) { menu_set(choice[id - M_VALUE].set, choice[id - M_VALUE].value); return; }
    switch (id) {
    case M_PAUSE: menu_set(SET_PAUSED, !menu_get(SET_PAUSED)); SetWindowTextA(window, menu_get(SET_PAUSED) ? "One Piece Grand Adventure (paused)" : "One Piece Grand Adventure (recompiled)"); break;
    case M_STEP: if (!menu_get(SET_PAUSED)) command(M_PAUSE); else menu_set(SET_STEP, 1); break;
    case M_SHOT: menu_set(SET_SHOT, 1); break;
    case M_FOLDER: puts("[open] screenshots"); fflush(stdout); break;
    case M_FULL: menu_set(SET_FULL, !is_full); break;
    case M_CLOSE: fflush(stdout); _exit(0);
    case M_RESTART:
        if (MessageBoxA(window, "Restart the game?\n\nWhat you have not saved is lost. Choices made in the launcher that need a restart apply then.", "Restart",
                        MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) == IDOK) { puts("[restart]"); fflush(stdout); }
        break;
    case M_CONTROLS:
        MessageBoxA(window, "Keyboard (player 1)\n\nW A S D\tcontrol stick\nArrow keys\tD-pad\nJ\tA\nK\tB\nL\tX\nI\tY\nH\tZ\nU / O\tL / R\nEnter\tStart\n\n"
                    "F5\tpause\nF6\tnext frame, while paused\nF12\tscreenshot\nAlt+Enter\tfull screen\nEsc\tclose the game\n\n"
                    "Controllers: see the Controller page of the launcher.", "Controls", MB_OK);
        break;
    case M_ABOUT:
        MessageBoxA(window, "Everything in this menu changes at once.\n\nThese are chosen in the launcher and need a restart (Game > Restart the game):\n\n"
                    "-  Version (Stock, Grand Adventure+, Saving Ace)\n-  Renderer\n-  Voices\n-  Opening movie\n-  Developer credits\n-  Save file", "What needs a restart", MB_OK);
    }
}

#define WM_SIZE_IT (WM_APP + 1)                              /* plat_resize: full, w | h << 16 */
static LRESULT CALLBACK events(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (!window || (h != window && h != bar)) return DefWindowProcA(h, msg, wp, lp);     /* the hidden drawing windows have nothing to say */
    switch (msg) {
    case WM_COMMAND: if (!lp) command(LOWORD(wp)); return 0;
    case WM_INITMENU: mark_menu(); return 0;
    case WM_ENTERMENULOOP: menu_open = 1; plat_focus_lost(); return 0;
    case WM_EXITMENULOOP: menu_open = 0; if (h == bar) SetForegroundWindow(window); return 0;
    case WM_CLOSE: fflush(stdout); _exit(0);
    }
    if (h == bar) return DefWindowProcA(h, msg, wp, lp);
    if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) {
        int down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, first = down && !(lp >> 30 & 1), id = 0;
        if (wp == VK_RETURN && msg == WM_SYSKEYDOWN) { if (first) command(M_FULL); return 0; }
        if (wp == VK_F5 || wp == VK_PAUSE) id = M_PAUSE;
        else if (wp == VK_F6) id = M_STEP, first = down;
        else if (wp == VK_F12) id = M_SHOT;
        if (id) { if (first) command(id); return 0; }
        unsigned long sym = 0;
        if (wp >= 'A' && wp <= 'Z') sym = wp - 'A' + 'a';
        else if (wp == VK_LEFT) sym = 0xff51;
        else if (wp == VK_UP) sym = 0xff52;
        else if (wp == VK_RIGHT) sym = 0xff53;
        else if (wp == VK_DOWN) sym = 0xff54;
        else if (wp == VK_RETURN) sym = 0xff0d;
        else if (wp == VK_ESCAPE) sym = 0xff1b;
        if (sym && !(msg == WM_SYSKEYDOWN)) plat_key(sym, down);
        if (msg == WM_KEYDOWN || msg == WM_KEYUP) return 0;
    } else if (msg == WM_KILLFOCUS)
        plat_focus_lost();
    else if (msg == WM_SIZE && wp != SIZE_MINIMIZED)
        plat_resized(LOWORD(lp), is_full ? full_h : HIWORD(lp));
    else if (msg == WM_SIZE_IT) {
        set_window(LOWORD(lp), HIWORD(lp), (int)wp);
        return 0;
    } else if (msg == WM_SETCURSOR && is_full && LOWORD(lp) == HTCLIENT)
        return TRUE;                                         /* shown and hidden below */
    else if (msg == WM_TIMER && is_full) {
        POINT p;
        GetCursorPos(&p);
        int front = GetForegroundWindow() == window || GetForegroundWindow() == bar, inside = p.x >= 0 && p.x < full_w && p.y >= 0 && p.y < full_h;
        if (p.x != pointer.x || p.y != pointer.y) { pointer = p; moved_at = GetTickCount(); if (inside && front && !bar_on) SetCursor(LoadCursorA(0, (LPCSTR)IDC_ARROW)); }
        int near_top = inside && p.y < (bar_on ? GetSystemMetrics(SM_CYMENU) + 24 : 3);
        show_bar(front && (menu_open || near_top || menu_get(SET_PAUSED)));
        if (inside && front && !bar_on && GetTickCount() - moved_at > 1500) SetCursor(0);
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void set_format(HDC dc) {
    PIXELFORMATDESCRIPTOR p = {sizeof p, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    p.cDepthBits = 24;
    if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &p), &p)) { puts("STOPPED: cannot set up OpenGL"); exit(1); }
}

static struct { int w, h, full; const char* title; HANDLE ready; } start;
static DWORD WINAPI window_thread(void* unused) {
    (void)unused;
    HINSTANCE us = GetModuleHandleA(0);
    make_menu();
    HWND w = CreateWindowExA(0, "ga_recomp", start.title, WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, us, 0);
    bar = w ? CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "ga_recomp", "", WS_POPUP, 0, 0, 100, 20, w, 0, us, 0) : 0;
    window = w;
    if (!window || !bar) { puts("STOPPED: cannot open a window"); exit(1); }
    set_window(start.w, start.h, start.full);
    SetTimer(window, 1, 50, 0);
    SetEvent(start.ready);
    MSG m;
    while (GetMessageA(&m, 0, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

static void set_gl(HINSTANCE us);
void* plat_window(int w, int h, int full, const char* title, int gl) {
    WNDCLASSA c = {0};
    c.style = CS_OWNDC;
    c.lpfnWndProc = events;
    c.hInstance = GetModuleHandleA(0);
    c.hCursor = LoadCursorA(0, (LPCSTR)IDC_ARROW);
    c.hIcon = LoadIconA(0, (LPCSTR)IDI_APPLICATION);
    c.lpszClassName = "ga_recomp";
    RegisterClassA(&c);
    start.w = w, start.h = h, start.full = full, start.title = title, start.ready = CreateEventA(0, TRUE, FALSE, 0);
    CloseHandle(CreateThread(0, 0, window_thread, 0, 0, 0));
    WaitForSingleObject(start.ready, INFINITE);
    if (gl) set_gl(c.hInstance);
    for (int big = 0; big < 2; big++) {        /* taskbar, Alt+Tab and title bar: the straw hat jolly roger, from the program's folder */
        HANDLE icon = LoadImageA(0, "GA_Game.ico", IMAGE_ICON, GetSystemMetrics(big ? SM_CXICON : SM_CXSMICON),
                                 GetSystemMetrics(big ? SM_CYICON : SM_CYSMICON), LR_LOADFROMFILE);
        if (icon) SendMessageA(window, WM_SETICON, big ? ICON_BIG : ICON_SMALL, (LPARAM)icon);
    }
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    return window;
}
static void set_gl(HINSTANCE us) {
    HWND hidden = CreateWindowExA(0, "ga_recomp", "ga_recomp drawing", WS_POPUP, 0, 0, 1, 1, 0, 0, us, 0);
    HWND second = CreateWindowExA(0, "ga_recomp", "ga_recomp drawing 2", WS_POPUP, 0, 0, 1, 1, 0, 0, us, 0);
    if (!hidden || !second) { puts("STOPPED: cannot open a window"); exit(1); }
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
}

void plat_screen(int* w, int* h) { *w = GetSystemMetrics(SM_CXSCREEN); *h = GetSystemMetrics(SM_CYSCREEN); }

void plat_resize(int w, int h, int full) { SendMessageA(window, WM_SIZE_IT, full, MAKELPARAM(w, h)); }

void plat_events(void) {                                     /* of the renderer's hidden windows; the game's has its own thread */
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
