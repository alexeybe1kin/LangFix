/* LangFix - fixes words typed in the wrong keyboard layout.

   A low-level keyboard hook records the keys of the word being typed. On Space the
   engine reads those keys through every installed layout; when another layout clearly
   fits, the word is erased, retyped as Unicode and the window's layout is switched.
   Keys the user presses while our replacement is in flight are held back and replayed
   afterwards, so fast typing never interleaves with the correction.

   Pause, both Shift keys or a custom hotkey convert the current/last word by hand, or
   undo an automatic fix and remember the word so it is left alone next time. Selected
   text can be converted or handed to Claude (ai.c). The hooks are in typing.c, the settings
   window in ui.c; this file holds the entry point, the tray icon and the message window.

   "--tray" (used for autostart) starts without opening the window. No CRT. */
#include "app.h"
#include <intrin.h>
#include <objbase.h>

/* ---------- no-CRT support ---------- */
#pragma function(memset, memcpy)
void* __cdecl memset(void* d, int c, size_t n) { __stosb((unsigned char*)d, (unsigned char)c, n); return d; }
void* __cdecl memcpy(void* d, const void* s, size_t n) { __movsb((unsigned char*)d, (const unsigned char*)s, n); return d; }

enum { IDM_OPEN = 100, IDM_ENABLE, IDM_AUTOSTART, IDM_EXIT };

HINSTANCE hInst;
HWND  hWnd;
HICON icoOn, icoOff, icoBig;
static UINT  wmTaskbarCreated;
static NOTIFYICONDATAW nid;
int   fixCount, undoCount, convCount, aiCount;
WCHAR g_hint[256];

/* ---------- small helpers ---------- */

int wlen(const WCHAR* s) { int n = 0; while (s[n]) n++; return n; }
void wcopy(WCHAR* d, const WCHAR* s, int max) {
  int i;
  for (i = 0; i < max - 1 && s[i]; i++) d[i] = s[i];
  d[i] = 0;
}
void wcat(WCHAR* d, const WCHAR* s, int max) { int n = wlen(d); wcopy(d + n, s, max - n); }
int weq(const WCHAR* a, const WCHAR* b) {
  while (*a && *a == *b) { a++; b++; }
  return *a == *b;
}
void zero(void* p, int n) { BYTE* b = (BYTE*)p; while (n--) *b++ = 0; }
void* mem_alloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
void mem_free(void* p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

/* ---------- tray ---------- */

static void tray(DWORD msg) {
  nid.cbSize = sizeof nid;
  nid.hWnd = hWnd;
  nid.uID = 1;
  nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  nid.uCallbackMessage = WM_TRAY;
  nid.hIcon = enabled ? icoOn : icoOff;
  wcopy(nid.szTip, enabled ? L"LangFix - on" : L"LangFix - paused", 128);
  Shell_NotifyIconW(msg, &nid);
  if (msg == NIM_ADD) {
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
  }
}

void balloon(const WCHAR* title, const WCHAR* text) {
  nid.uFlags = NIF_INFO;
  wcopy(nid.szInfoTitle, title, 64);
  wcopy(nid.szInfo, text, 256);
  nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
  Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void set_enabled(BOOL on) {
  enabled = on;
  reset_all();
  reg_set_dword(L"Enabled", on);
  tray(NIM_MODIFY);
  ui_stats();
}

static void show_menu(int x, int y) {
  HMENU m = CreatePopupMenu();
  int cmd;
  AppendMenuW(m, MF_STRING, IDM_OPEN, L"&Open LangFix");
  SetMenuDefaultItem(m, IDM_OPEN, FALSE);
  AppendMenuW(m, MF_SEPARATOR, 0, 0);
  AppendMenuW(m, MF_STRING | (enabled ? MF_CHECKED : 0), IDM_ENABLE, L"&Enabled");
  AppendMenuW(m, MF_STRING | (autostart_get() ? MF_CHECKED : 0), IDM_AUTOSTART, L"Start with &Windows");
  AppendMenuW(m, MF_SEPARATOR, 0, 0);
  AppendMenuW(m, MF_STRING, IDM_EXIT, L"E&xit");
  SetForegroundWindow(hWnd);
  cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, 0, hWnd, 0);
  PostMessageW(hWnd, WM_NULL, 0, 0);
  DestroyMenu(m);
  switch (cmd) {
  case IDM_OPEN: ui_show(-1); break;
  case IDM_ENABLE: set_enabled(!enabled); break;
  case IDM_AUTOSTART: autostart_set(!autostart_get()); ui_stats(); break;
  case IDM_EXIT:
    if (hDlg) DestroyWindow(hDlg);
    DestroyWindow(hWnd);
    break;
  }
}

static void on_timer(void) {
  if (eng_layouts_changed()) {
    eng_init_layouts();
    layouts_apply();
    typing_layouts_changed();
    spell_warm();
    ui_langs_changed();
  }
  typing_tick();
  if (setUpdates) update_check(FALSE);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == wmTaskbarCreated && m) { tray(NIM_ADD); return 0; }
  switch (m) {
  case WM_TRAY:
    switch (LOWORD(l)) {
    case NIN_SELECT: case NIN_KEYSELECT: ui_show(-1); break;
    case NIN_BALLOONUSERCLICK: update_open(); break;
    case WM_CONTEXTMENU: show_menu((short)LOWORD(w), (short)HIWORD(w)); break;
    }
    return 0;
  case WM_SHOWUI:
    ui_show((int)w);
    return 0;
  case WM_TOGGLE:
    set_enabled(!enabled);
    hint_show(enabled ? L"LangFix is on" : L"LangFix is paused", 1500);
    return 0;
  case WM_STATS:
    ui_stats();
    return 0;
  case WM_MOUSEHOOK:
    mouse_sync();
    return 0;
  case WM_HINT:
    hint_show(g_hint, 2400);
    return 0;
  case WM_SEL: case WM_SEL_DONE: case WM_AI_DONE: case WM_JOB_END: case WM_UPDATE:
    return ai_message(m, w, l);
  case WM_TIMER:
    if (w == TIMER_HINT) hint_hide();
    else on_timer();
    return 0;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

static int has_arg(const WCHAR* arg) {
  const WCHAR* c = GetCommandLineW();
  int n = wlen(arg), i;
  for (; *c; c++) {
    for (i = 0; i < n && c[i] == arg[i]; i++) {}
    if (i == n) return 1;
  }
  return 0;
}

static int run(void) {
  INITCOMMONCONTROLSEX icc;
  WNDCLASSW wc;
  MSG msg;
  HWND other;
  int tray_only = has_arg(L"--tray");

  CreateMutexW(0, TRUE, L"Local\\LangFix.Instance");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {        /* already running: just show it */
    other = FindWindowW(L"LangFixWnd", 0);
    if (other && !tray_only) {
      AllowSetForegroundWindow(ASFW_ANY);
      PostMessageW(other, WM_SHOWUI, (WPARAM)-1, 0);
    }
    return 0;
  }
  hInst = GetModuleHandleW(0);
  SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  CoInitializeEx(0, COINIT_APARTMENTTHREADED);         /* Start menu shortcut */
  icc.dwSize = sizeof icc;
  icc.dwICC = ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_HOTKEY_CLASS | ICC_STANDARD_CLASSES | ICC_LINK_CLASS;
  InitCommonControlsEx(&icc);

  settings_load();
  eng_init_layouts();
  layouts_apply();

  spell_start();

  /* the exe may have moved since autostart / the shortcut were made */
  if (autostart_get()) autostart_set(TRUE);
  if (shortcut_get()) shortcut_set(TRUE);

  wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  icoOn = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  icoOff = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_OFF), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  icoBig = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ON), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
  zero(&wc, sizeof wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.lpszClassName = L"LangFixWnd";
  RegisterClassW(&wc);
  hWnd = CreateWindowExW(0, wc.lpszClassName, APP, WS_POPUP, 0, 0, 0, 0, 0, 0, hInst, 0);
  tray(NIM_ADD);

  typing_start();
  SetTimer(hWnd, TIMER_MAIN, 5000, 0);
  if (!tray_only) ui_show(-1);
  if (setUpdates) update_check(FALSE);
  while (GetMessageW(&msg, 0, 0, 0) > 0) {
    if (hDlg && IsDialogMessageW(hDlg, &msg)) continue;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  typing_stop();
  Shell_NotifyIconW(NIM_DELETE, &nid);
  return 0;
}

void WINAPI start(void) { ExitProcess((UINT)run()); }
