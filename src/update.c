/* LangFix - the update check. */
#include "net.h"

/* ---------- update check (GitHub releases, at most once a day) ---------- */

static int version_num(const WCHAR* s) {
  int part[3] = { 0, 0, 0 }, i = 0;
  if (*s == L'v' || *s == L'V') s++;
  for (; *s && i < 3; s++) {
    if (*s >= L'0' && *s <= L'9') part[i] = part[i] * 10 + (*s - L'0');
    else if (*s == L'.') i++;
    else break;
  }
  return part[0] * 10000 + part[1] * 100 + part[2];
}

static DWORD WINAPI update_thread(void* p) {
  char* resp = 0;
  DWORD n = 0, status = 0;
  WCHAR* tag = 0;
  (void)p;
  if (http_request(L"GET", L"https://api.github.com/repos/alexeybe1kin/LangFix/releases/latest",
                   L"Accept: application/vnd.github+json\r\n", 0, 0, &resp, &n, &status, 15000) &&
      status == 200 && resp)
    tag = js_wstr(js_key(js_ws(resp, resp + n), resp + n, "tag_name"), resp + n);
  if (tag && version_num(tag) > version_num(APP_VERSION)) PostMessageW(hWnd, WM_UPDATE, 0, (LPARAM)tag);
  else mem_free(tag);
  mem_free(resp);
  return 0;
}

void update_check(BOOL force) {
  static DWORD checkedDay;
  FILETIME ft;
  ULARGE_INTEGER u;
  DWORD day;
  GetSystemTimeAsFileTime(&ft);
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  day = (DWORD)(u.QuadPart / 864000000000ULL);
  if (!checkedDay) checkedDay = reg_dword(L"LastUpdateCheck", 0);
  if (!force && day == checkedDay) return;
  checkedDay = day;
  reg_set_dword(L"LastUpdateCheck", day);
  CloseHandle(CreateThread(0, 0, update_thread, 0, 0, 0));
}

void update_open(void) {
  ShellExecuteW(0, L"open", REPO_URL L"/releases/latest", 0, 0, SW_SHOWNORMAL);
}
