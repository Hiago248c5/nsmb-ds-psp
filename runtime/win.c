/* A plain Windows window: two screens, keyboard as buttons, mouse as pen. */
#include <windows.h>
#include "nds.h"

static HWND wnd;
static int closed;
static void area(RECT *r) {      /* the largest 256x384 picture that fits, centred */
    RECT c; GetClientRect(wnd, &c);
    int w = c.right, h = w * 3 / 2;
    if (h > c.bottom) { h = c.bottom; w = h * 2 / 3; }
    r->left = (c.right - w) / 2; r->top = (c.bottom - h) / 2; r->right = r->left + w; r->bottom = r->top + h;
}
static void paint(HDC dc) {
    static u32 rgb[384][256];
    for (int i = 0; i < 256 * 384; i++) { u32 c = ((u16 *)screen)[i]; c = (c & 31) << 19 | (c & 0x3E0) << 6 | (c >> 10 & 31) << 3; ((u32 *)rgb)[i] = c | (c >> 5 & 0x070707); }
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), 256, -384, 1, 32, BI_RGB}};
    RECT r, c; area(&r); GetClientRect(wnd, &c);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, 0, 0, 256, 384, rgb, &bi, DIB_RGB_COLORS, SRCCOPY);
    HBRUSH b = GetStockObject(BLACK_BRUSH);
    RECT bars[4] = {{0, 0, c.right, r.top}, {0, r.bottom, c.right, c.bottom}, {0, r.top, r.left, r.bottom}, {r.right, r.top, c.right, r.bottom}};
    for (int i = 0; i < 4; i++) FillRect(dc, &bars[i], b);
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { closed = 1; return 0; }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) { PAINTSTRUCT p; HDC dc = BeginPaint(h, &p); if (wnd) paint(dc); EndPaint(h, &p); return 0; }
    if (m == WM_LBUTTONDOWN) SetCapture(h);
    if (m == WM_LBUTTONUP) ReleaseCapture();
    return DefWindowProcA(h, m, w, l);
}
/* Queue the frame's sound. About four frames stay queued, so small hiccups are not heard. */
static void play(void) {
    static HWAVEOUT out; static WAVEHDR h[10]; static s16 mem[10][600][2]; static int state;
    if (!state) {
        WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, SOUND_RATE, SOUND_RATE * 4, 4, 16, 0};
        state = waveOutOpen(&out, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) ? -1 : 1;
        if (state < 0) printf("no sound device\n");
    }
    if (state < 0) return;
    int busy = 0;
    for (int i = 0; i < 10; i++) if (h[i].dwFlags & WHDR_INQUEUE) busy++;
    if (!busy) printf("[%u] sound queue empty\n", frame);
    if (busy > 7) { printf("[%u] sound queue full\n", frame); return; }      /* ahead of the sound card: drop one frame */
    for (int pad = busy ? 0 : 3; pad >= 0; pad--) for (int i = 0; i < 10; i++) if (!(h[i].dwFlags & WHDR_INQUEUE)) {
        if (h[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(out, &h[i], sizeof h[i]);
        if (pad) memset(mem[i], 0, sizeof mem[i]); else memcpy(mem[i], sound_out, sizeof mem[i]);
        h[i] = (WAVEHDR){.lpData = (LPSTR)mem[i], .dwBufferLength = (DWORD)sound_count * 4};
        waveOutPrepareHeader(out, &h[i], sizeof h[i]); waveOutWrite(out, &h[i], sizeof h[i]);
        break;
    }
}
int win_open(void) {
    SetProcessDPIAware();
    WNDCLASSA c = {0};
    c.lpfnWndProc = proc; c.hInstance = GetModuleHandleA(0); c.lpszClassName = "nsmb"; c.hCursor = LoadCursorA(0, (LPCSTR)IDC_ARROW);
    RegisterClassA(&c);
    RECT r = {0, 0, 512, 768};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    wnd = CreateWindowA("nsmb", "NSMB", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, 0, r.right - r.left, r.bottom - r.top, 0, 0, c.hInstance, 0);
    ShowWindow(wnd, SW_SHOWNORMAL);      /* the first show follows the parent process, which may be hidden */
    timeBeginPeriod(1);
    return wnd != 0;
}
/* Show the frame, read input and keep to the DS frame rate. Returns 0 once the window is closed. */
int win_frame(void) {
    static const int key[12][2] = {{'X', 0}, {'Z', 0}, {VK_BACK, VK_RSHIFT}, {VK_RETURN, 0}, {VK_RIGHT, 0}, {VK_LEFT, 0}, {VK_UP, 0}, {VK_DOWN, 0}, {'W', 0}, {'Q', 0}, {'S', 0}, {'A', 0}};
    static LARGE_INTEGER freq, next; static LONGLONG second; static int frames;
    MSG m;
    while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
    if (closed) return 0;
    play();
    HDC dc = GetDC(wnd); paint(dc); ReleaseDC(wnd, dc);
    u32 b = 0; int down = 0, x = 0, y = 0;
    if (GetForegroundWindow() == wnd) {
        for (int i = 0; i < 12; i++) for (int k = 0; k < 2; k++) if (key[i][k] && GetAsyncKeyState(key[i][k]) < 0) b |= 1u << i;
        if (GetCapture() == wnd) {
            RECT r; POINT p; area(&r); GetCursorPos(&p); ScreenToClient(wnd, &p);
            if (r.right > r.left && r.bottom > r.top) {
                x = (p.x - r.left) * 256 / (r.right - r.left); y = (p.y - r.top) * 384 / (r.bottom - r.top) - 192;
                down = x >= 0 && x < 256 && y >= 0 && y < 192;
            }
        }
    }
    input_set(b, down, x, y);
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); next = now; second = now.QuadPart; }
    next.QuadPart += freq.QuadPart * 1000 / 59826;
    if (next.QuadPart < now.QuadPart - freq.QuadPart / 10) next = now;      /* fell behind: do not rush to catch up */
    while (now.QuadPart < next.QuadPart) { Sleep((DWORD)((next.QuadPart - now.QuadPart) * 1000 / freq.QuadPart)); QueryPerformanceCounter(&now); }
    frames++;
    if (now.QuadPart - second >= freq.QuadPart) {
        char t[64]; snprintf(t, sizeof t, "NSMB - %d FPS", (int)(frames * freq.QuadPart / (now.QuadPart - second)));
        SetWindowTextA(wnd, t); frames = 0; second = now.QuadPart;
    }
    return 1;
}
