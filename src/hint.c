/* LangFix - the small hint popup near the caret. */
#include "app.h"

static HWND  hHint;
static WCHAR hintText[512];
static HFONT hintFont;
static UINT  hintDpi;

static LRESULT CALLBACK HintProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  PAINTSTRUCT ps;
  RECT rc;
  HDC dc;
  HBRUSH bg;
  if (m == WM_NCHITTEST) return HTTRANSPARENT;
  if (m != WM_PAINT) return DefWindowProcW(h, m, w, l);
  dc = BeginPaint(h, &ps);
  GetClientRect(h, &rc);
  bg = CreateSolidBrush(RGB(32, 33, 36));
  FillRect(dc, &rc, bg);
  DeleteObject(bg);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(242, 242, 242));
  SelectObject(dc, hintFont);
  DrawTextW(dc, hintText, -1, &rc, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  EndPaint(h, &ps);
  return 0;
}

/* Screen point of the text caret in the foreground window (the mouse if unknown). */
void caret_point(POINT* pt, int* height) {
  GUITHREADINFO gi;
  HWND fg = GetForegroundWindow();
  gi.cbSize = sizeof gi;
  *height = 0;
  if (fg && GetGUIThreadInfo(GetWindowThreadProcessId(fg, 0), &gi) && gi.hwndCaret &&
      gi.rcCaret.bottom > gi.rcCaret.top) {
    pt->x = gi.rcCaret.left;
    pt->y = gi.rcCaret.top;
    ClientToScreen(gi.hwndCaret, pt);
    *height = gi.rcCaret.bottom - gi.rcCaret.top;
    return;
  }
  GetCursorPos(pt);
  *height = 16;
}

void hint_show(const WCHAR* text, DWORD ms) {
  WNDCLASSW wc;
  POINT pt;
  SIZE sz;
  MONITORINFO mi;
  HDC dc;
  HRGN rgn;
  UINT dpi;
  int ch, pad, w, h, x, y;
  if (!hHint) {
    zero(&wc, sizeof wc);
    wc.lpfnWndProc = HintProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"LangFixHint";
    RegisterClassW(&wc);
    hHint = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, 0, 0, hInst, 0);
    SetLayeredWindowAttributes(hHint, 0, 238, LWA_ALPHA);
  }
  wcopy(hintText, text, 512);
  caret_point(&pt, &ch);
  SetWindowPos(hHint, HWND_TOPMOST, pt.x, pt.y, 1, 1, SWP_NOACTIVATE);   /* to read that monitor's DPI */
  dpi = GetDpiForWindow(hHint);
  if (!dpi) dpi = 96;
  if (dpi != hintDpi || !hintFont) {
    if (hintFont) DeleteObject(hintFont);
    hintFont = CreateFontW(-MulDiv(10, (int)dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    hintDpi = dpi;
  }
  dc = GetDC(hHint);
  SelectObject(dc, hintFont);
  GetTextExtentPoint32W(dc, hintText, wlen(hintText), &sz);
  ReleaseDC(hHint, dc);
  pad = MulDiv(12, (int)dpi, 96);
  w = sz.cx + 2 * pad;
  h = sz.cy + pad;
  x = pt.x;
  y = pt.y + ch + MulDiv(6, (int)dpi, 96);
  mi.cbSize = sizeof mi;
  if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = pt.y - h - MulDiv(6, (int)dpi, 96);
  }
  rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, h / 2, h / 2);
  SetWindowRgn(hHint, rgn, FALSE);
  SetWindowPos(hHint, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(hHint, 0, TRUE);
  UpdateWindow(hHint);
  KillTimer(hWnd, TIMER_HINT);
  if (ms) SetTimer(hWnd, TIMER_HINT, ms, 0);
}

void hint_hide(void) {
  KillTimer(hWnd, TIMER_HINT);
  if (hHint) ShowWindow(hHint, SW_HIDE);
}
