/* LangFix - settings and word lists in the registry, autostart and the Start menu entry. */
#include "app.h"
#include <shlobj.h>

#define RUNKEY     L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static const CLSID CLSID_ShellLink_ = {0x00021401,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const IID   IID_IShellLinkW_ = {0x000214F9,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const IID   IID_IPersistFile_= {0x0000010B,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID  FOLDERID_Programs_ = {0xA77F5D77,0x2E2B,0x44C3,{0xA6,0xA2,0xAB,0xA6,0x01,0x05,0x4A,0x51}};

/* settings (HKCU\Software\LangFix) */
BOOL  enabled = TRUE;
DWORD setPause = 1, setShifts = 1, setConvertHk, setToggleHk, setSens = 1, setHints = 1, setEnter,
      setUpdates = 1, setSelPause = 1, setSelHk;
static const int sensGain[3] = { 80, 64, 48 };   /* careful, balanced, eager */

/* ---------- settings & word lists ---------- */

WCHAR ign[MAXIGN][MAXW + 1];
int   nign;
WCHAR apps[MAXAPPS][MAXW + 1];
int   napps;
WCHAR lastAppExe[MAXW + 1];
static WCHAR regbuf[MAXIGN * (MAXW + 1) + 2];

DWORD reg_dword(const WCHAR* name, DWORD def) {
  DWORD v, sz = sizeof v;
  return RegGetValueW(HKEY_CURRENT_USER, REGKEY, name, RRF_RT_REG_DWORD, 0, &v, &sz) ? def : v;
}
void reg_set_dword(const WCHAR* name, DWORD v) {
  RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, name, REG_DWORD, &v, sizeof v);
}
int reg_str(const WCHAR* name, WCHAR* out, int max) {
  DWORD sz = (DWORD)(max * sizeof(WCHAR));
  out[0] = 0;
  return !RegGetValueW(HKEY_CURRENT_USER, REGKEY, name, RRF_RT_REG_SZ, 0, out, &sz) && out[0];
}
void reg_set_str(const WCHAR* name, const WCHAR* s) {
  RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, name, REG_SZ, s, (DWORD)((wlen(s) + 1) * sizeof(WCHAR)));
}

void list_save(const WCHAR* name, WCHAR (*list)[MAXW + 1], int n) {
  int i, len = 0;
  for (i = 0; i < n; i++) {
    wcopy(regbuf + len, list[i], MAXW + 1);
    len += wlen(list[i]) + 1;
  }
  regbuf[len++] = 0;
  if (len == 1) regbuf[len++] = 0;
  RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, name, REG_MULTI_SZ, regbuf, (DWORD)(len * sizeof(WCHAR)));
}

int list_load(const WCHAR* name, WCHAR (*list)[MAXW + 1], int max) {
  DWORD sz = sizeof regbuf - 2 * sizeof(WCHAR);
  WCHAR* p = regbuf;
  int n = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, REGKEY, name, RRF_RT_REG_MULTI_SZ, 0, regbuf, &sz)) return 0;
  regbuf[sz / sizeof(WCHAR)] = 0;
  regbuf[sz / sizeof(WCHAR) + 1] = 0;
  while (*p && n < max) {
    wcopy(list[n++], p, MAXW + 1);
    p += wlen(p) + 1;
  }
  return n;
}

int list_find(WCHAR (*list)[MAXW + 1], int n, const WCHAR* s) {
  int i;
  for (i = 0; i < n; i++)
    if (weq(list[i], s)) return i;
  return -1;
}

void list_remove(WCHAR (*list)[MAXW + 1], int* n, int at) {
  int i;
  for (i = at + 1; i < *n; i++) wcopy(list[i - 1], list[i], MAXW + 1);
  (*n)--;
}

/* A user-typed word, cleaned: trimmed, lower-case, no inner spaces. */
int clean_word(const WCHAR* in, WCHAR* out) {
  int i, n = 0;
  while (*in == L' ' || *in == L'\t') in++;
  for (i = 0; in[i] && n < MAXW; i++) out[n++] = eng_lower(in[i]);
  while (n && (out[n - 1] == L' ' || out[n - 1] == L'\t')) n--;
  out[n] = 0;
  for (i = 0; i < n; i++)
    if (out[i] == L' ' || out[i] == L'\t') return 0;
  return n > 0 && !in[i];
}

/* The never-change key is the word as it looked when typed, lower-cased. */
static int ign_key(const KEY* k, int n, int g, WCHAR* s) {
  int i;
  if (!eng_render(g, k, n, s, 0)) return 0;
  for (i = 0; i < n; i++) s[i] = eng_lower(s[i]);
  return 1;
}

int ign_has(const KEY* k, int n, int g) {
  WCHAR s[MAXW + 1];
  return nign && ign_key(k, n, g, s) && list_find(ign, nign, s) >= 0;
}

void ign_add(const KEY* k, int n, int g) {
  WCHAR s[MAXW + 1];
  if (!ign_key(k, n, g, s) || list_find(ign, nign, s) >= 0) return;
  if (nign == MAXIGN) list_remove(ign, &nign, 0);   /* forget the oldest */
  wcopy(ign[nign++], s, MAXW + 1);
  list_save(L"Ignore", ign, nign);
}

void apply_engine_settings(void) {
  g_par.minGain = g_par.minGainShort = sensGain[setSens < 3 ? setSens : 1];
}

/* Layouts the user switched off are kept as the low 32 bits of their HKLs. */
void layouts_apply(void) {
  static WCHAR off[32][MAXW + 1];
  WCHAR hex[16];
  int n = list_load(L"Disabled", off, 32), g, i;
  for (g = 0; g < g_nlay; g++) {
    g_lay[g].enabled = 1;
    for (i = 0; i < g_lay[g].nhkl; i++) {
      wsprintfW(hex, L"%08lx", (DWORD)(UINT_PTR)g_lay[g].hkl[i]);
      if (list_find(off, n, hex) >= 0) g_lay[g].enabled = 0;
    }
  }
}

void layouts_save(void) {
  static WCHAR off[32][MAXW + 1];
  int n = 0, g, i;
  for (g = 0; g < g_nlay; g++)
    if (!g_lay[g].enabled)
      for (i = 0; i < g_lay[g].nhkl && n < 32; i++)
        wsprintfW(off[n++], L"%08lx", (DWORD)(UINT_PTR)g_lay[g].hkl[i]);
  list_save(L"Disabled", off, n);
}

void settings_load(void) {
  int i, n;
  enabled = reg_dword(L"Enabled", 1) != 0;
  setPause = reg_dword(L"PauseKey", 1);
  setShifts = reg_dword(L"ShiftKeys", 1);
  setConvertHk = reg_dword(L"ConvertHotkey", 0);
  setToggleHk = reg_dword(L"ToggleHotkey", 0);
  setSelPause = reg_dword(L"SelPause", 1);
  setSelHk = reg_dword(L"SelHotkey", 0);
  setSens = reg_dword(L"Sensitivity", 1);
  setHints = reg_dword(L"Hints", 1);
  setEnter = reg_dword(L"EnterKey", 0);
  setUpdates = reg_dword(L"Updates", 1);
  g_par.slang = reg_dword(L"Slang", 1) != 0;
  nign = list_load(L"Ignore", ign, MAXIGN);
  napps = list_load(L"Apps", apps, MAXAPPS);
  n = list_load(L"MyWords", g_user, MAXUSER);
  for (g_nuser = 0, i = 0; i < n; i++)
    if (clean_word(g_user[i], g_user[g_nuser])) g_nuser++;
  apply_engine_settings();
  ai_load_settings();
}

/* ---------- autostart & Start menu ---------- */

BOOL autostart_get(void) {
  DWORD sz = 0;
  return RegGetValueW(HKEY_CURRENT_USER, RUNKEY, APP, RRF_RT_REG_SZ, 0, 0, &sz) == ERROR_SUCCESS;
}

void autostart_set(BOOL on) {
  WCHAR path[MAX_PATH + 16];
  DWORD n;
  if (!on) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, RUNKEY, APP);
    return;
  }
  path[0] = L'"';
  n = GetModuleFileNameW(0, path + 1, MAX_PATH);
  path[n + 1] = 0;
  wcat(path, L"\" --tray", MAX_PATH + 16);
  RegSetKeyValueW(HKEY_CURRENT_USER, RUNKEY, APP, REG_SZ, path, (wlen(path) + 1) * sizeof(WCHAR));
}

static BOOL shortcut_path(WCHAR* out) {
  PWSTR p;
  if (FAILED(SHGetKnownFolderPath(&FOLDERID_Programs_, 0, 0, &p))) return FALSE;
  wcopy(out, p, MAX_PATH);
  CoTaskMemFree(p);
  wcat(out, L"\\LangFix.lnk", MAX_PATH);
  return TRUE;
}

BOOL shortcut_get(void) {
  WCHAR path[MAX_PATH];
  return shortcut_path(path) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

void shortcut_set(BOOL on) {
  WCHAR path[MAX_PATH], exe[MAX_PATH];
  IShellLinkW* sl = 0;
  IPersistFile* pf = 0;
  if (!shortcut_path(path)) return;
  if (!on) {
    DeleteFileW(path);
    return;
  }
  GetModuleFileNameW(0, exe, MAX_PATH);
  if (FAILED(CoCreateInstance(&CLSID_ShellLink_, 0, CLSCTX_INPROC_SERVER, &IID_IShellLinkW_, (void**)&sl))) return;
  IShellLinkW_SetPath(sl, exe);
  IShellLinkW_SetDescription(sl, L"Fixes words typed in the wrong keyboard layout");
  IShellLinkW_SetIconLocation(sl, exe, 0);
  if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile_, (void**)&pf))) {
    IPersistFile_Save(pf, path, TRUE);
    IPersistFile_Release(pf);
  }
  IShellLinkW_Release(sl);
}
