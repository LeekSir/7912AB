/* Win32 GDI 后端：Windows 下零外部依赖，直接用 Visual Studio / MinGW 编译 */
#define _WIN32_WINNT 0x0601
#define WINVER 0x0601
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include "sim_runtime.h"

static int g_mouse_down;

static void map_mouse(HWND hwnd, LPARAM lparam, int *ox, int *oy)
{
    RECT rc;
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0) cw = 1;
    if (ch <= 0) ch = 1;
    int mx = (int)(short)LOWORD(lparam);
    int my = (int)(short)HIWORD(lparam);
    int x = mx * SIM_W / cw;
    int y = my * SIM_H / ch;
    if (x < 0) x = 0;
    if (x >= SIM_W) x = SIM_W - 1;
    if (y < 0) y = 0;
    if (y >= SIM_H) y = SIM_H - 1;
    *ox = x;
    *oy = y;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int cw = rc.right - rc.left;
        int ch = rc.bottom - rc.top;
        if (cw > 0 && ch > 0) {
            BITMAPINFO bmi;
            ZeroMemory(&bmi, sizeof(bmi));
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = SIM_W;
            bmi.bmiHeader.biHeight = -SIM_H;   /* top-down */
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(hdc, COLORONCOLOR);
            StretchDIBits(hdc, 0, 0, cw, ch, 0, 0, SIM_W, SIM_H,
                          sim_fb, &bmi, DIB_RGB_COLORS, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN: {
        int x, y;
        map_mouse(hwnd, lparam, &x, &y);
        g_mouse_down = 1;
        SetCapture(hwnd);
        sim_pointer_set(1, x, y);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_mouse_down) {
            int x, y;
            map_mouse(hwnd, lparam, &x, &y);
            sim_pointer_set(1, x, y);
        }
        return 0;
    case WM_LBUTTONUP: {
        int x, y;
        map_mouse(hwnd, lparam, &x, &y);
        g_mouse_down = 0;
        ReleaseCapture();
        sim_pointer_set(0, x, y);
        return 0;
    }
    case WM_KEYDOWN:
        if ((lparam & 0x40000000) == 0) {   /* ignore auto-repeat */
            switch (wparam) {
            case VK_SPACE: sim_handle_hotkey(' '); break;
            case 'B':      sim_handle_hotkey('b'); break;
            case 'W':      sim_handle_hotkey('w'); break;
            case 'S':      sim_handle_hotkey('s'); break;
            case 'P':      sim_handle_hotkey('p'); break;
            case 'C':      sim_handle_hotkey('c'); break;
            default: break;
            }
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wparam, lparam);
    }
}

int main(void)
{
    SetProcessDPIAware();

    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "AISpeakerUISim";
    if (!RegisterClassA(&wc)) {
        fprintf(stderr, "RegisterClass failed\n");
        return 1;
    }

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc = { 0, 0, SIM_W * 3, SIM_H * 3 };
    AdjustWindowRect(&rc, style, FALSE);
    HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "AI Speaker UI Simulator (296x240)",
                                style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top,
                                NULL, NULL, wc.hInstance, NULL);
    if (hwnd == NULL) {
        fprintf(stderr, "CreateWindow failed\n");
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    sim_runtime_init();

    ULONGLONG last = GetTickCount64();
    MSG msg;
    for (;;) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        ULONGLONG now = GetTickCount64();
        int dt = (int)(now - last);
        last = now;
        if (dt < 1) dt = 1;

        sim_runtime_loop(dt);

        if (sim_fb_take_dirty()) {
            InvalidateRect(hwnd, NULL, FALSE);
            UpdateWindow(hwnd);
        }
        Sleep(1);
    }
}
