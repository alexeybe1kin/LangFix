/* LangFix - the installed keyboard layouts and the characters their keys give. See engine.h. */
#include "engine.h"

LAYOUT g_lay[MAXL];
int    g_nlay;

static HKL s_list[32];
static int s_nlist;

int eng_script_of(WCHAR c) {
  if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) return SC_LATIN;
  if (c < 0xC0) return SC_NONE;
  if (c <= 0x24F) return (c == 0xD7 || c == 0xF7) ? SC_NONE : SC_LATIN;
  if (c >= 0x370 && c <= 0x3FF) return SC_GREEK;
  if (c >= 0x400 && c <= 0x52F) return SC_CYR;
  if (c >= 0x5D0 && c <= 0x5EA) return SC_HEB;
  if (c >= 0x620 && c <= 0x64A) return SC_ARAB;
  return IsCharAlphaW(c) ? SC_OTHER : SC_NONE;
}

WCHAR eng_lower(WCHAR c) {
  if (c >= L'A' && c <= L'Z') return (WCHAR)(c + 32);
  if (c >= 0x410 && c <= 0x42F) return (WCHAR)(c + 32);
  if (c == 0x401 || c == 0x451) return 0x435;           /* ё -> е */
  if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return (WCHAR)(c + 32);
  return c;
}

/* ---------- layout tables ---------- */

static void build_map(LAYOUT* L, HKL h) {
  BYTE ks[256];
  WCHAR buf[8];
  int vk, m, i, r;
  UINT sc;
  for (vk = 1; vk < 255; vk++) {
    if (vk <= VK_XBUTTON2 || vk == VK_BACK || vk == VK_TAB || vk == VK_RETURN ||
        vk == VK_ESCAPE || vk == VK_SPACE || vk == VK_PACKET)
      continue;
    sc = MapVirtualKeyExW((UINT)vk, MAPVK_VK_TO_VSC, h);
    if (!sc) continue;
    for (m = 0; m < 4; m++) {
      for (i = 0; i < 256; i++) ks[i] = 0;
      if (m & 1) ks[VK_SHIFT] = ks[VK_LSHIFT] = 0x80;
      if (m & 2) ks[VK_CAPITAL] = 0x01;
      /* flag 4: do not touch the kernel keyboard state (dead keys) */
      r = ToUnicodeEx((UINT)vk, sc, ks, buf, 8, 4, h);
      if (r == 1 && buf[0] >= 0x20 && buf[0] != 0x7F) L->map[vk][m] = buf[0];
      else if (r < 0 || r > 1) L->bad[vk] = 1;
    }
  }
}

static int same_map(const LAYOUT* a, const LAYOUT* b) {
  int vk, m;
  for (vk = 0; vk < 256; vk++)
    for (m = 0; m < 4; m++)
      if (a->map[vk][m] != b->map[vk][m]) return 0;
  return 1;
}

static int str_ieq(const WCHAR* a, const WCHAR* b) {
  return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

int eng_find(HKL h) {
  int g, i;
  for (g = 0; g < g_nlay; g++)
    for (i = 0; i < g_lay[g].nhkl; i++)
      if (g_lay[g].hkl[i] == h) { g_lay[g].recent = h; return g; }
  return -1;
}

int eng_add_hkl(HKL h) {
  static LAYOUT tmp;
  LAYOUT* L;
  WCHAR loc[LOCALE_NAME_MAX_LENGTH];
  BYTE* p;
  int g, i, cnt[SC_OTHER + 1];
  LANGID lang = LOWORD((UINT_PTR)h);

  if (!h) return -1;
  g = eng_find(h);
  if (g >= 0) return g;

  for (p = (BYTE*)&tmp, i = 0; i < (int)sizeof tmp; i++) p[i] = 0;
  build_map(&tmp, h);
  for (g = 0; g < g_nlay; g++)
    if (same_map(&g_lay[g], &tmp)) break;
  if (g == g_nlay) {
    if (g_nlay == MAXL) return -1;
    g_lay[g] = tmp;
    L = &g_lay[g];
    L->model = -1;
    L->enabled = 1;
    for (i = 0; i <= SC_OTHER; i++) cnt[i] = 0;
    for (i = 'A'; i <= 'Z'; i++) cnt[eng_script_of(L->map[i][0])]++;
    L->script = SC_LATIN;
    for (i = 1; i <= SC_OTHER; i++)
      if (cnt[i] > cnt[L->script]) L->script = i;
    g_nlay++;
  }
  L = &g_lay[g];
  if (L->nhkl < MAXH) L->hkl[L->nhkl++] = h;
  if (!L->recent) L->recent = h;

  if (L->model < 0) {
    if (L->script == SC_HEB) L->model = 2;
    else if (L->script == SC_LATIN && PRIMARYLANGID(lang) == LANG_ENGLISH) L->model = 0;
    else if (L->script == SC_CYR && PRIMARYLANGID(lang) == LANG_RUSSIAN) L->model = 1;
  }

  if (L->nloc < MAXH && LCIDToLocaleName(MAKELCID(lang, SORT_DEFAULT), loc, LOCALE_NAME_MAX_LENGTH, 0)) {
    for (i = 0; i < L->nloc; i++)
      if (str_ieq(L->loc[i], loc)) break;
    if (i == L->nloc) {
      for (i = 0; (L->loc[L->nloc][i] = loc[i]) != 0; i++) {}
      L->nloc++;
    }
  }
  return g;
}

void eng_init_layouts(void) {
  int i;
  g_nlay = 0;
  eng_dict_reset();                    /* cached answers are keyed by group index */
  s_nlist = GetKeyboardLayoutList(32, s_list);
  for (i = 0; i < s_nlist; i++) eng_add_hkl(s_list[i]);
}

BOOL eng_layouts_changed(void) {
  HKL now[32];
  int n = GetKeyboardLayoutList(32, now), i;
  if (n != s_nlist) return TRUE;
  for (i = 0; i < n; i++)
    if (now[i] != s_list[i]) return TRUE;
  return FALSE;
}
