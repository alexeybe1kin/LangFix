/* LangFix - the keyboard and mouse hooks: tracks the word being typed, decides on Space,
   retypes the word and holds back keys pressed while that is in flight. */
#include "app.h"

#define TAG        0x4C460000u          /* dwExtraInfo of input we inject ('LF') */
#define TAG_MASK   0xFFFF0000u
#define TAG_REPLAY 0x8000u              /* replayed user key (vs. our own correction) */
#define VK_MASK    0xE8                 /* unassigned key: keeps a lone Alt from opening menus */
#define MAXHELD    128
#define CTX_MS     60000                /* the previous word counts as context this long */
#define IDLE_MS    30000                /* a word left alone this long is forgotten (and the mouse hook removed) */

static HHOOK hkKb, hkMs;
static DWORD lastHookTime, lastKeyTime, hookInstallTick;

/* ---------- input injection ---------- */

static INPUT inj[MAXW * 8 + 16];
static int   ninj;
static WORD  batch;                 /* id of the newest injected batch */
static int   pending;               /* its events not yet seen by the hook */
static int   holding;               /* user keys are being held back */
static DWORD batchTick;
static INPUT stale[MAXHELD], fresh[MAXHELD], flushbuf[MAXHELD * 2];
static int   nstale, nfresh;
static BYTE  relVk;                 /* modifier key-up to send before the next fix */
static int   relExt;

static void inj_begin(void) {
  ninj = 0;
  batch = (WORD)((batch + 1) & 0x7FFF);
}

static void inj_key(WORD vk, WORD scan, DWORD flags) {
  INPUT* i = &inj[ninj++];
  i->type = INPUT_KEYBOARD;
  i->ki.wVk = vk;
  i->ki.wScan = scan;
  i->ki.dwFlags = flags;
  i->ki.time = 0;
  i->ki.dwExtraInfo = TAG | batch;
}

static void inj_tap(WORD vk, WORD scan) {
  inj_key(vk, scan, 0);
  inj_key(vk, scan, KEYEVENTF_KEYUP);
}

static void inj_text(const WCHAR* t, int n) {
  int i;
  for (i = 0; i < n; i++) {
    inj_key(0, t[i], KEYEVENTF_UNICODE);
    inj_key(0, t[i], KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
  }
}

/* Windows usually runs injected keys through the hook synchronously, nested inside
   SendInput and ahead of keys already queued; set the counters first so both that and
   the asynchronous case work. Callers must finish their own state updates before this. */
static void inj_send(INPUT* in, int n) {
  UINT sent;
  if (!n) return;
  pending = n;
  holding = 1;
  batchTick = GetTickCount();
  sent = SendInput((UINT)n, in, sizeof(INPUT));
  pending -= n - (int)sent;            /* never inserted (UIPI): will never arrive */
  if (pending <= 0) pending = holding = 0;
}

static void inj_mask(void) {
  inj_begin();
  inj_tap(VK_MASK, 0);
  inj_send(inj, ninj);
}

static void hold(const KBDLLHOOKSTRUCT* k, int up, INPUT* q, int* nq) {
  INPUT* i;
  if (*nq >= MAXHELD) return;
  i = &q[(*nq)++];
  i->type = INPUT_KEYBOARD;
  if (k->vkCode == VK_PACKET) {
    i->ki.wVk = 0;
    i->ki.dwFlags = KEYEVENTF_UNICODE;
  } else {
    i->ki.wVk = (WORD)k->vkCode;
    i->ki.dwFlags = (k->flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0;
  }
  i->ki.wScan = (WORD)k->scanCode;
  if (up) i->ki.dwFlags |= KEYEVENTF_KEYUP;
  i->ki.time = 0;
}

/* Replay held keys: leftovers of an interrupted replay first, then newer keys. */
static void flush_held(void) {
  int i, n = 0;
  if (!nstale && !nfresh) return;
  batch = (WORD)((batch + 1) & 0x7FFF);
  for (i = 0; i < nstale; i++) flushbuf[n++] = stale[i];
  for (i = 0; i < nfresh; i++) flushbuf[n++] = fresh[i];
  for (i = 0; i < n; i++) flushbuf[i].ki.dwExtraInfo = TAG | TAG_REPLAY | batch;
  nstale = nfresh = 0;
  inj_send(flushbuf, n);
}

static int   forcedG = -1;          /* layout we just requested, until the window reports it */
static HWND  forcedWnd;
static DWORD forcedTick;

void switch_layout_in(HWND wnd, int g) {
  HKL h;
  if (!wnd || g < 0 || g >= g_nlay) return;
  h = g_lay[g].recent ? g_lay[g].recent : g_lay[g].hkl[0];
  PostMessageW(wnd, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)h);
  forcedG = g;
  forcedWnd = wnd;
  forcedTick = GetTickCount();
}

/* Erase `erase` chars, type `t`, optionally a space, and switch the layout to g. */
static void replace_text(int erase, const WCHAR* t, int n, int space, int g) {
  int i;
  inj_begin();
  if (relVk) {                       /* release the hotkey's modifier first */
    inj_key(relVk, (WORD)MapVirtualKeyW(relVk, MAPVK_VK_TO_VSC), KEYEVENTF_KEYUP | (relExt ? KEYEVENTF_EXTENDEDKEY : 0));
    relVk = 0;
  }
  for (i = 0; i < erase; i++) inj_tap(VK_BACK, 0x0E);
  inj_text(t, n);
  if (space) inj_tap(VK_SPACE, 0x39);
  switch_layout_in(GetForegroundWindow(), g);
  inj_send(inj, ninj);
}

/* ---------- word tracking ---------- */

static KEY  tok[MAXW];
static int  ntok, tokShown, tokBad, tokManual;
static HWND tokWnd;
static int  fgExcluded;             /* the foreground app is on the Apps list */
static KEY  lastK[MAXW];            /* the word before the current one */
static int  lastN, lastShown, lastOrig, lastManual;
static int  lastValid;              /* last word + one space + current word, nothing else */
static int  ctxG = -1;              /* layout the previous word was confidently in */
static DWORD ctxTick;
static BYTE swallowUp[256];
static int  caps, capsHeld, lsh, rsh;
static int  pendingAct;             /* custom convert hotkey waiting for its modifiers to be released */

static const BYTE MODKEYS[] = { VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN };

/* A click may move the caret, so it ends the word being tracked. Windows calls a
   low-level mouse hook for every mouse movement too, which costs CPU time and makes
   the whole system's mouse wait for us, so the hook is only installed while there is
   a word a click could invalidate. */
static int msWanted;

static void mouse_watch(int on) {
  if (on == msWanted) return;
  msWanted = on;
  PostMessageW(hWnd, WM_MOUSEHOOK, 0, 0);   /* (un)hooked outside the hook callbacks */
}

void reset_all(void) {
  ntok = tokBad = tokManual = 0;
  lastValid = 0;
  mouse_watch(0);
}

int group_of_window(HWND wnd) {
  HKL h = GetKeyboardLayout(GetWindowThreadProcessId(wnd, 0));
  int g;
  if (!h) return -1;
  g = eng_find(h);
  if (g < 0 && (g = eng_add_hkl(h)) >= 0) spell_warm();
  return g;
}

static int cur_group(HWND fg) {
  int g = group_of_window(fg);
  if (g >= 0 && forcedG >= 0) {
    if (g == forcedG || fg != forcedWnd || GetTickCount() - forcedTick > 400) forcedG = -1;
    else g = forcedG;               /* the window has not processed our switch yet */
  }
  return g;
}

int exe_of_window(HWND wnd, WCHAR* out, int max) {
  WCHAR path[MAX_PATH];
  DWORD pid = 0, n = MAX_PATH;
  HANDLE p;
  int i, start = 0;
  out[0] = 0;
  GetWindowThreadProcessId(wnd, &pid);
  if (!pid || !(p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))) return 0;
  if (QueryFullProcessImageNameW(p, 0, path, &n)) {
    for (i = 0; path[i]; i++)
      if (path[i] == L'\\') start = i + 1;
    for (i = 0; path[start + i] && i < max - 1; i++) out[i] = eng_lower(path[start + i]);
    out[i] = 0;
  }
  CloseHandle(p);
  return out[0] != 0;
}

static int is_password_field(HWND fg) {
  GUITHREADINFO gi;
  WCHAR cls[16];
  gi.cbSize = sizeof gi;
  if (!GetGUIThreadInfo(GetWindowThreadProcessId(fg, 0), &gi) || !gi.hwndFocus) return 0;
  if (!GetClassNameW(gi.hwndFocus, cls, 16) || CompareStringOrdinal(cls, -1, L"Edit", -1, TRUE) != CSTR_EQUAL) return 0;
  return (GetWindowLongW(gi.hwndFocus, GWL_STYLE) & ES_PASSWORD) != 0;
}

static void save_last(int shown, int orig, int manual) {
  int i;
  for (i = 0; i < ntok; i++) lastK[i] = tok[i];
  lastN = ntok;
  lastShown = shown;
  lastOrig = orig;
  lastManual = manual;
  lastValid = 1;
}

/* "ghbdtn → привет   ·   Pause undoes" for the hint near the caret. */
static void make_hint(int cur, const WCHAR* fixed) {
  WCHAR typed[MAXW + 1];
  const WCHAR* undo = setPause ? L"Pause" : setShifts ? L"Shift+Shift" : setConvertHk ? L"your hotkey" : 0;
  if (!setHints || !eng_render(cur, tok, ntok, typed, 0)) return;
  wsprintfW(g_hint, L"%s  \x2192  %s", typed, fixed);
  if (undo) {
    wcat(g_hint, L"     \x00B7  ", 256);
    wcat(g_hint, undo, 256);
    wcat(g_hint, L" undoes", 256);
  }
  PostMessageW(hWnd, WM_HINT, 0, 0);
}

/* A word ended with Space (enter = 0) or Enter (enter = 1). Returns 1 to swallow the key. */
static int on_boundary(HWND fg, int enter) {
  WCHAR out[MAXW + 1], prev[MAXW * 2 + 3];
  int cur, t, t2, i, n, ctx, erase, len;
  if (!ntok || tokBad) {               /* double space or unknown text */
    lastValid = 0;
    ntok = tokBad = tokManual = 0;
    return 0;
  }
  cur = cur_group(fg);
  ctx = ctxG >= 0 && GetTickCount() - ctxTick < CTX_MS ? ctxG : -1;
  if (!tokManual && !fgExcluded && cur == tokShown && !is_password_field(fg)) {
    t = eng_decide(tok, ntok, cur, ctx, spell_batch, out);
    if (t >= 0 && !ign_has(tok, ntok, cur)) {
      n = 0;
      /* The word before may have been ambiguous ("to" reads as Hebrew "אם"):
         if it also reads better in the new layout, fix it together with this one. */
      if (lastValid && lastOrig < 0 && !lastManual && lastShown == cur &&
          eng_gain(lastK, lastN, cur, spell_batch, &t2) > 0 && t2 == t &&
          eng_render(t, lastK, lastN, prev, 1)) {
        n = lastN;
        prev[n++] = L' ';
      }
      for (i = 0; i < ntok; i++) prev[n + i] = out[i];
      erase = ntok + (n ? lastN + 1 : 0);
      len = n + ntok;
      make_hint(cur, out);
      if (!enter) swallowUp[VK_SPACE] = 1;
      save_last(t, cur, 0);
      if (enter) lastValid = 0;        /* a line break follows: undo can't reach it */
      ctxG = t;
      ctxTick = GetTickCount();
      ntok = tokBad = tokManual = 0;
      fixCount++;
      PostMessageW(hWnd, WM_STATS, 0, 0);
      replace_text(erase, prev, len, !enter, t);   /* last: the hook may run again inside it */
      return !enter;                   /* Enter itself goes through after the fixed word */
    } else {
      save_last(cur, -1, 0);
      ctxG = g_gain < 0 ? cur : -1;   /* only a word that clearly belongs here is context */
      ctxTick = GetTickCount();
    }
  } else if (cur == tokShown) {
    save_last(tokShown, -1, tokManual);
  } else {
    lastValid = 0;
  }
  ntok = tokBad = tokManual = 0;
  return 0;
}

/* Convert the word being typed, or the word just finished (undoing an automatic fix
   and remembering it). Returns 1 if text was replaced. */
static int hotkey(void) {
  WCHAR out[MAXW + 1];
  int t;
  if (ntok > 0) {
    if (tokBad || (t = eng_pick(tok, ntok, tokShown, spell_batch, out)) < 0) return 0;
    tokShown = t;
    tokManual = 1;
    convCount++;
    PostMessageW(hWnd, WM_STATS, 0, 0);
    replace_text(ntok, out, ntok, 0, t);
    return 1;
  }
  if (!lastValid) return 0;
  if (lastOrig >= 0) {
    t = lastOrig;
    if (!eng_render(t, lastK, lastN, out, 0)) return 0;
    ign_add(lastK, lastN, t);
    undoCount++;
  } else if ((t = eng_pick(lastK, lastN, lastShown, spell_batch, out)) < 0) {
    return 0;
  } else {
    convCount++;
  }
  lastShown = t;
  lastOrig = -1;
  lastManual = 1;
  ctxG = t;
  ctxTick = GetTickCount();
  PostMessageW(hWnd, WM_STATS, 0, 0);
  replace_text(lastN + 1, out, lastN, 1, t);
  return 1;
}

static void on_back(void) {
  int i;
  if (ntok > 0) {
    if (!--ntok) tokBad = tokManual = 0;
  } else if (lastValid) {            /* the space after the last word is gone: back inside it */
    for (i = 0; i < lastN; i++) tok[i] = lastK[i];
    ntok = lastN;
    tokShown = lastShown;
    tokBad = 0;
    tokManual = lastManual || lastOrig >= 0;
    lastValid = 0;
  }
}

static int is_modkey(DWORD vk) {
  int i;
  for (i = 0; i < (int)sizeof MODKEYS; i++)
    if (MODKEYS[i] == vk) return 1;
  return 0;
}

static int other_mods_held(DWORD vk) {
  int i;
  for (i = 0; i < (int)sizeof MODKEYS; i++)
    if (MODKEYS[i] != vk && GetAsyncKeyState(MODKEYS[i]) < 0) return 1;
  return 0;
}

/* HOTKEYF_* of the modifiers held now, -1 if a Windows key is held. */
static int hk_mods(void) {
  if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) < 0) return -1;
  return (GetAsyncKeyState(VK_SHIFT) < 0 ? HOTKEYF_SHIFT : 0) |
         (GetAsyncKeyState(VK_CONTROL) < 0 ? HOTKEYF_CONTROL : 0) |
         (GetAsyncKeyState(VK_MENU) < 0 ? HOTKEYF_ALT : 0);
}

static int hk_match(DWORD hk, DWORD vk, int mods) {
  return hk && LOBYTE(hk) == vk && (HIBYTE(hk) & 7) == mods;
}

static int own_window(HWND fg) {
  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  return pid == GetCurrentProcessId();
}

/* The hotkey bound to this key press, 0 if none. */
static int which_hotkey(DWORD vk, int mods) {
  if (mods < 0) return 0;
  if (hk_match(setToggleHk, vk, mods)) return ACT_TOGGLE;
  if (aiEnabled && hk_match(aiFixHk, vk, mods)) return ACT_AIFIX;
  if (aiEnabled && hk_match(aiMenuHk, vk, mods)) return ACT_AIMENU;
  if (hk_match(setSelHk, vk, mods) || (setSelPause && vk == VK_PAUSE && mods == HOTKEYF_SHIFT)) return ACT_SELCONV;
  if (enabled && hk_match(setConvertHk, vk, mods)) return ACT_CONVERT;
  return 0;
}

/* Returns 1 to swallow the key. */
static int handle(const KBDLLHOOKSTRUCT* k, int up) {
  DWORD vk = k->vkCode;
  HWND fg;
  int cur, mods, act, *me, other;

  if (vk > 255) return 0;
  if (up) {
    if (vk == VK_LSHIFT) lsh = 0;
    else if (vk == VK_RSHIFT) rsh = 0;
    else if (vk == VK_CAPITAL) capsHeld = 0;
    if (pendingAct && is_modkey(vk) && !other_mods_held(vk)) {
      pendingAct = 0;                  /* the custom hotkey's last modifier is released */
      relVk = (BYTE)vk;
      relExt = (k->flags & LLKHF_EXTENDED) != 0;
      if (hotkey()) return 1;          /* our batch released the modifier itself */
      relVk = 0;
    }
    if (swallowUp[vk]) { swallowUp[vk] = 0; return 1; }
    return 0;
  }
  switch (vk) {
  case VK_LSHIFT: case VK_RSHIFT: case VK_SHIFT:
    me = vk == VK_RSHIFT ? &rsh : &lsh;
    other = vk == VK_RSHIFT ? lsh : rsh;
    if (!*me && other && enabled && setShifts) hotkey();
    *me = 1;
    return 0;
  case VK_CAPITAL:
    if (!capsHeld) caps ^= 1;
    capsHeld = 1;
    return 0;
  case VK_LCONTROL: case VK_RCONTROL: case VK_CONTROL:
  case VK_LMENU: case VK_RMENU: case VK_MENU: case VK_LWIN: case VK_RWIN:
    return 0;
  case VK_ESCAPE:
    if (ai_busy()) { ai_cancel(); swallowUp[VK_ESCAPE] = 1; return 1; }
    break;
  }

  fg = GetForegroundWindow();
  if (own_window(fg)) return 0;       /* our own windows: typing there is never fixed */

  mods = hk_mods();
  if ((act = which_hotkey(vk, mods)) != 0) {
    swallowUp[vk] = 1;
    if (mods & HOTKEYF_ALT) inj_mask();
    if (act == ACT_TOGGLE) PostMessageW(hWnd, WM_TOGGLE, 0, 0);
    else if (act != ACT_CONVERT) { reset_all(); PostMessageW(hWnd, WM_SEL, (WPARAM)act, 0); }
    else if (mods & (HOTKEYF_CONTROL | HOTKEYF_ALT)) pendingAct = 1;  /* fix once they are released */
    else hotkey();
    return 1;
  }
  if (!enabled) return 0;

  if (fg != tokWnd) {
    reset_all();
    ctxG = -1;
    tokWnd = fg;
    fgExcluded = 0;
    if (exe_of_window(fg, lastAppExe, MAXW + 1)) fgExcluded = list_find(apps, napps, lastAppExe) >= 0;
  }
  if (mods != 0 && mods != HOTKEYF_SHIFT) {
    reset_all();                       /* shortcuts edit text in ways we cannot follow */
    return 0;
  }
  if (vk == VK_PAUSE && setPause && !mods) {
    if (!hotkey()) return 0;
    swallowUp[VK_PAUSE] = 1;
    return 1;
  }
  if (vk == VK_BACK) { on_back(); return 0; }
  if (vk == VK_SPACE) return on_boundary(fg, 0);
  if (vk == VK_RETURN) {
    if (setEnter && ntok) on_boundary(fg, 1);
    reset_all();
    return 0;
  }

  cur = cur_group(fg);
  mods = (mods & HOTKEYF_SHIFT ? 1 : 0) | (caps ? 2 : 0);
  if (cur < 0 || !g_lay[cur].map[vk][mods]) {   /* Tab, arrows, F-keys... */
    reset_all();
    return 0;
  }
  if (!ntok) {
    tokShown = cur;
    tokBad = tokManual = 0;
    mouse_watch(1);
  } else if (cur != tokShown) {
    tokBad = 1;                        /* layout changed inside the word */
  }
  if (g_lay[cur].bad[vk]) tokBad = 1;
  if (ntok < MAXW) {
    tok[ntok].vk = (BYTE)vk;
    tok[ntok].mods = (BYTE)mods;
    ntok++;
  } else {
    tokBad = 1;
  }
  return 0;
}

#ifdef LF_DEBUG
static HANDLE dbgFile;
static void dbg(const KBDLLHOOKSTRUCT* k, int up, const char* what) {
  char line[160];
  DWORD n;
  if (!dbgFile) dbgFile = CreateFileW(L"langfix-debug.log", GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, 0, 0);
  n = (DWORD)wsprintfA(line, "%lu vk=%02x sc=%04x %s ex=%08lx batch=%u pend=%d hold=%d ntok=%d %s\r\n",
                       GetTickCount(), k->vkCode, k->scanCode, up ? "UP  " : "DOWN", (unsigned long)k->dwExtraInfo,
                       batch, pending, holding, ntok, what);
  WriteFile(dbgFile, line, n, &n, 0);
}
#define DBG(w) dbg(k, up, w)
#else
#define DBG(w)
#endif

static LRESULT CALLBACK KbProc(int code, WPARAM wp, LPARAM lp) {
  KBDLLHOOKSTRUCT* k = (KBDLLHOOKSTRUCT*)lp;
  int up, r = 0;
  if (code != HC_ACTION) return CallNextHookEx(0, code, wp, lp);
  up = (k->flags & LLKHF_UP) != 0;
  lastHookTime = lastKeyTime = k->time;
  DBG("in");

  if ((k->dwExtraInfo & TAG_MASK) == TAG_AI) {          /* our copy/paste for selected text */
    reset_all();
    return CallNextHookEx(0, code, wp, lp);
  }
  if ((k->dwExtraInfo & TAG_MASK) == TAG) {              /* our own input */
    if ((WORD)(k->dwExtraInfo & 0x7FFF) != batch) {     /* replay overtaken by a new fix */
      hold(k, up, stale, &nstale);
      return 1;
    }
    if (pending > 0 && --pending == 0) holding = 0;
    if (k->dwExtraInfo & TAG_REPLAY) r = handle(k, up);
    if (!holding) flush_held();
    return r ? 1 : CallNextHookEx(0, code, wp, lp);
  }
  if (holding && GetTickCount() - batchTick > 300) {   /* injected input got lost */
    holding = pending = 0;
    flush_held();
  }
  if (holding) {
    hold(k, up, fresh, &nfresh);
    return 1;
  }
  if (handle(k, up)) return 1;
  return CallNextHookEx(0, code, wp, lp);
}

static LRESULT CALLBACK MsProc(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    lastHookTime = ((MSLLHOOKSTRUCT*)lp)->time;
    if (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN || wp == WM_XBUTTONDOWN)
      reset_all();                     /* the caret may have moved */
  }
  return CallNextHookEx(0, code, wp, lp);
}

void mouse_sync(void) {
  if (msWanted && !hkMs) hkMs = SetWindowsHookExW(WH_MOUSE_LL, MsProc, hInst, 0);
  else if (!msWanted && hkMs) { UnhookWindowsHookEx(hkMs); hkMs = 0; }
}

static void hooks_install(void) {
  if (hkKb) UnhookWindowsHookEx(hkKb);
  if (hkMs) UnhookWindowsHookEx(hkMs);
  hkKb = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, hInst, 0);
  hkMs = 0;
  mouse_sync();
  hookInstallTick = lastHookTime = GetTickCount();
}

/* ---------- called from main.c ---------- */

void typing_start(void) {
  caps = GetKeyState(VK_CAPITAL) & 1;
  hooks_install();
}

void typing_stop(void) {
  UnhookWindowsHookEx(hkKb);
  UnhookWindowsHookEx(hkMs);
}

void typing_layouts_changed(void) {
  reset_all();
  ctxG = forcedG = -1;
}

/* Every few seconds: put lost hooks back and forget a word left alone. */
void typing_tick(void) {
  static POINT lastPt;
  LASTINPUTINFO li;
  POINT pt;
  /* Windows silently drops hooks that ever time out; if input arrives that we never
     saw, put them back (rate-limited, harmless when input went to an elevated window).
     While the mouse hook is off, unseen input that moved the cursor was the mouse. */
  li.cbSize = sizeof li;
  if (!GetCursorPos(&pt)) pt = lastPt;
  if (GetLastInputInfo(&li) && (int)(li.dwTime - lastHookTime) > 1000) {
    if (!hkMs && (pt.x != lastPt.x || pt.y != lastPt.y)) lastHookTime = li.dwTime;
    else if (GetTickCount() - hookInstallTick > 30000) hooks_install();
  }
  lastPt = pt;
  if (msWanted && GetTickCount() - lastKeyTime > IDLE_MS) reset_all();
}
