/* LangFix - actions on selected text: keyboard-layout conversion and Claude writing tools
   (fix, rewrite, translate, the user's own request).

   Flow: hotkey -> capture thread copies the selection with Ctrl+C (or the line before the
   caret when nothing is selected) -> the menu or the hotkey picks an instruction -> AI
   thread calls the Claude Messages API over WinHTTP -> paste thread pastes the result with
   Ctrl+V and puts the user's clipboard back. Only the selected text is sent, and only
   when the user presses an AI hotkey. The API key is stored encrypted with DPAPI. */
#include "app.h"

static const WCHAR* const INSTR[] = {
  0,
  L"Fix spelling, grammar, punctuation and words typed on the wrong keyboard layout. "
  L"Keep the language, meaning, tone and wording otherwise unchanged.",
  L"Rewrite it so it reads clearly and naturally. Keep the language, the meaning and roughly the length.",
  L"Make it shorter and more concise. Keep the language and the meaning.",
  L"Rewrite it in a polite, professional tone. Keep the language and the meaning.",
  L"Rewrite it in a warm, friendly, casual tone. Keep the language and the meaning.",
};

/* Editors that copy the whole line when nothing is selected. */
static const WCHAR* const LINE_COPIERS[] = {
  L"code.exe", L"code - insiders.exe", L"cursor.exe", L"windsurf.exe", L"devenv.exe", L"sublime_text.exe",
  L"idea64.exe", L"studio64.exe", L"pycharm64.exe", L"webstorm64.exe", L"rider64.exe", L"clion64.exe",
  L"goland64.exe", L"phpstorm64.exe", L"rubymine64.exe", L"datagrip64.exe", 0
};

/* ---------- clipboard ---------- */

typedef struct { UINT fmt; HGLOBAL h; } CLIPITEM;
static CLIPITEM saved[32];
static int nsaved;

static int clip_open(void) {
  int i;
  for (i = 0; i < 25; i++) {
    if (OpenClipboard(hWnd)) return 1;
    Sleep(20);
  }
  return 0;
}

/* Keeps our temporary clipboard contents out of clipboard history (Win+V). */
static void clip_mark_private(void) {
  static UINT cf;
  HGLOBAL h;
  if (!cf) cf = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  if (cf && (h = GlobalAlloc(GMEM_MOVEABLE, 4)) != 0 && !SetClipboardData(cf, h)) GlobalFree(h);
}

/* Copy every memory-based format of the open clipboard so it can be put back. */
static void clip_save(void) {
  UINT f = 0;
  HANDLE h;
  SIZE_T sz;
  void *s, *d;
  HGLOBAL copy;
  nsaved = 0;
  while ((f = EnumClipboardFormats(f)) != 0 && nsaved < 32) {
    if (f == CF_BITMAP || f == CF_METAFILEPICT || f == CF_ENHMETAFILE || f == CF_PALETTE || f == CF_OWNERDISPLAY ||
        f == CF_DSPBITMAP || f == CF_DSPMETAFILEPICT || f == CF_DSPENHMETAFILE || f == CF_DSPTEXT)
      continue;                        /* GDI handles; the bitmap comes back from CF_DIB */
    if (!(h = GetClipboardData(f)) || !(sz = GlobalSize(h)) || sz > 64 * 1024 * 1024) continue;
    if (!(s = GlobalLock(h))) continue;
    if ((copy = GlobalAlloc(GMEM_MOVEABLE, sz)) != 0 && (d = GlobalLock(copy)) != 0) {
      memcpy(d, s, sz);
      GlobalUnlock(copy);
      saved[nsaved].fmt = f;
      saved[nsaved].h = copy;
      nsaved++;
    }
    GlobalUnlock(h);
  }
}

static void clip_discard(void) {
  int i;
  for (i = 0; i < nsaved; i++) GlobalFree(saved[i].h);
  nsaved = 0;
}

static void clip_restore(void) {
  int i;
  if (!clip_open()) { clip_discard(); return; }
  EmptyClipboard();
  for (i = 0; i < nsaved; i++)
    if (!SetClipboardData(saved[i].fmt, saved[i].h)) GlobalFree(saved[i].h);
  nsaved = 0;
  CloseClipboard();
}

static int clip_set_text(const WCHAR* t) {
  HGLOBAL h;
  WCHAR* d;
  int n = wlen(t), ok = 0;
  if (!clip_open()) return 0;
  EmptyClipboard();
  if ((h = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)(n + 1) * sizeof(WCHAR))) != 0 && (d = (WCHAR*)GlobalLock(h)) != 0) {
    wcopy(d, t, n + 1);
    GlobalUnlock(h);
    ok = SetClipboardData(CF_UNICODETEXT, h) != 0;
    if (!ok) GlobalFree(h);
    clip_mark_private();
  }
  CloseClipboard();
  return ok;
}

static WCHAR* clip_get_text(void) {
  HANDLE h;
  const WCHAR* s;
  WCHAR* out = 0;
  int n;
  if (!clip_open()) return 0;
  if ((h = GetClipboardData(CF_UNICODETEXT)) != 0 && (s = (const WCHAR*)GlobalLock(h)) != 0) {
    n = wlen(s);
    if ((out = (WCHAR*)mem_alloc((SIZE_T)(n + 1) * sizeof(WCHAR))) != 0) wcopy(out, s, n + 1);
    GlobalUnlock(h);
  }
  CloseClipboard();
  return out;
}

static int clip_wait(DWORD seq0, int ms) {
  for (; ms > 0; ms -= 10) {
    if (GetClipboardSequenceNumber() != seq0) { Sleep(40); return 1; }
    Sleep(10);
  }
  return 0;
}

/* ---------- keys we send for copy / paste ---------- */

static int mods_down(void) {
  return (GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_MENU) |
          GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) < 0;
}

static void wait_mods_up(void) {
  int i;
  for (i = 0; i < 300 && mods_down(); i++) Sleep(10);
}

static void chord(WORD mod, WORD key) {
  INPUT in[4];
  int i;
  zero(in, sizeof in);
  for (i = 0; i < 4; i++) {
    in[i].type = INPUT_KEYBOARD;
    in[i].ki.dwExtraInfo = TAG_AI;
  }
  in[0].ki.wVk = mod;
  in[1].ki.wVk = key;
  in[2].ki.wVk = key;
  in[3].ki.wVk = mod;
  in[2].ki.dwFlags = in[3].ki.dwFlags = KEYEVENTF_KEYUP;
  if (key == VK_HOME) { in[1].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY; in[2].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY; }
  SendInput(4, in, sizeof(INPUT));
}

static void bring_to_front(HWND w) {
  HWND fg = GetForegroundWindow();
  DWORD me = GetCurrentThreadId(), ft = fg ? GetWindowThreadProcessId(fg, 0) : 0;
  if (!w || fg == w) return;
  if (ft && ft != me) AttachThreadInput(me, ft, TRUE);
  SetForegroundWindow(w);
  if (ft && ft != me) AttachThreadInput(me, ft, FALSE);
}

/* ---------- the job: one selected-text action at a time ---------- */

enum { ST_IDLE, ST_CAPTURE, ST_CHOOSE, ST_AI, ST_PASTE };

typedef struct {
  LONG   seq;
  int    ok, test;
  DWORD  ms;
  WCHAR* text;
  WCHAR* out;
  WCHAR  instr[700];
  WCHAR  err[200];
} AIREQ;

static struct {
  int    state, act, line;
  LONG   seq;
  HWND   target;                 /* the window with the selection */
  HWND   focus;                  /* the control inside it that had the keyboard focus */
  WCHAR* text;
  WCHAR* result;
} job;

/* Back to the window and the exact control the text came from (our menu took the focus). */
static void back_to_target(void) {
  DWORD me = GetCurrentThreadId(), tt = GetWindowThreadProcessId(job.target, 0);
  bring_to_front(job.target);
  if (!job.focus || !IsWindow(job.focus) || !tt) return;
  if (tt != me) AttachThreadInput(me, tt, TRUE);
  SetFocus(job.focus);
  if (tt != me) AttachThreadInput(me, tt, FALSE);
}

int ai_busy(void) { return job.state == ST_AI; }

static void job_end(void) {
  mem_free(job.text);
  mem_free(job.result);
  job.text = job.result = 0;
  job.state = ST_IDLE;
}

void ai_cancel(void) {
  if (job.state != ST_AI) return;
  job.seq++;                                   /* the reply, when it comes, is dropped */
  PostMessageW(hWnd, WM_JOB_END, (WPARAM)job.seq, 2);
}

static int one_line_with_break(const WCHAR* t) {
  int i, breaks = 0, n = wlen(t);
  for (i = 0; i < n; i++)
    if (t[i] == L'\n') breaks++;
  return breaks == 1 && n && t[n - 1] == L'\n';
}

static DWORD WINAPI capture_thread(void* p) {
  LONG seq = (LONG)(INT_PTR)p;
  WCHAR* t = 0;
  WCHAR exe[64];
  DWORD s0;
  int i, copier = 0;
  wait_mods_up();
  if (exe_of_window(job.target, exe, 64))
    for (i = 0; LINE_COPIERS[i]; i++)
      if (weq(exe, LINE_COPIERS[i])) copier = 1;
  if (clip_open()) {
    clip_save();
    CloseClipboard();
  }
  s0 = GetClipboardSequenceNumber();
  chord(VK_CONTROL, 'C');
  if (clip_wait(s0, 700)) t = clip_get_text();
  if (t && copier && one_line_with_break(t)) {   /* the editor copied the whole line: no selection */
    mem_free(t);
    t = 0;
  }
  if ((!t || !t[0]) && job.act != ACT_SELCONV) {  /* nothing selected: take the line up to the caret */
    mem_free(t);
    t = 0;
    s0 = GetClipboardSequenceNumber();
    chord(VK_SHIFT, VK_HOME);
    Sleep(60);
    chord(VK_CONTROL, 'C');
    if (clip_wait(s0, 700)) t = clip_get_text();
    job.line = 1;
  }
  PostMessageW(hWnd, WM_SEL_DONE, (WPARAM)seq, (LPARAM)t);
  return 0;
}

static DWORD WINAPI paste_thread(void* p) {
  LONG seq = (LONG)(INT_PTR)p;
  int pasted = 0;
  wait_mods_up();
  Sleep(30);
  if (GetForegroundWindow() == job.target && clip_set_text(job.result)) {
    chord(VK_CONTROL, 'V');
    Sleep(300);                                  /* let the app read it before we restore */
    clip_restore();
    pasted = 1;
  } else if (clip_set_text(job.result)) {
    clip_discard();                              /* the window is gone: leave the result to paste */
  }
  PostMessageW(hWnd, WM_JOB_END, (WPARAM)seq, pasted);
  return 0;
}

static void paste_start(void) {
  job.state = ST_PASTE;
  CloseHandle(CreateThread(0, 0, paste_thread, (void*)(INT_PTR)job.seq, 0, 0));
}

void sel_start(int act) {
  GUITHREADINFO gi;
  WCHAR key[256];
  if (job.state != ST_IDLE) {
    hint_show(L"LangFix is still working on the last request\x2026", 1500);
    return;
  }
  if ((act == ACT_AIFIX || act == ACT_AIMENU) && !ai_key_get(key, 256)) {
    hint_show(L"Add your Claude API key in LangFix \x2192 AI to use the AI tools", 3500);
    ui_show(PAGE_AI);
    return;
  }
  SecureZeroMemory(key, sizeof key);
  job.state = ST_CAPTURE;
  job.act = act;
  job.line = 0;
  job.seq++;
  job.target = GetForegroundWindow();
  gi.cbSize = sizeof gi;
  job.focus = GetGUIThreadInfo(GetWindowThreadProcessId(job.target, 0), &gi) ? gi.hwndFocus : 0;
  CloseHandle(CreateThread(0, 0, capture_thread, (void*)(INT_PTR)job.seq, 0, 0));
}

static DWORD WINAPI ai_thread(void* p) {
  AIREQ* r = (AIREQ*)p;
  DWORD t0 = GetTickCount();
  r->ok = claude_call(r->instr, r->text, &r->out, r->err, 200);
  r->ms = GetTickCount() - t0;
  PostMessageW(hWnd, WM_AI_DONE, 0, (LPARAM)r);
  return 0;
}

static void ai_start(const WCHAR* instr) {
  AIREQ* r = (AIREQ*)mem_alloc(sizeof *r);
  int n = wlen(job.text);
  if (!r || !(r->text = (WCHAR*)mem_alloc((SIZE_T)(n + 1) * sizeof(WCHAR)))) {
    mem_free(r);
    clip_restore();
    job_end();
    return;
  }
  wcopy(r->text, job.text, n + 1);
  wcopy(r->instr, instr, 700);
  r->seq = job.seq;
  job.state = ST_AI;
  hint_show(L"\x2728  Claude is working\x2026   Esc cancels", 0);
  CloseHandle(CreateThread(0, 0, ai_thread, r, 0, 0));
}

void ai_test(void) {
  AIREQ* r = (AIREQ*)mem_alloc(sizeof *r);
  if (!r || !(r->text = (WCHAR*)mem_alloc(8 * sizeof(WCHAR)))) { mem_free(r); return; }
  wcopy(r->text, L"OK", 8);
  wcopy(r->instr, L"Reply with exactly the text as it is.", 700);
  r->test = 1;
  CloseHandle(CreateThread(0, 0, ai_thread, r, 0, 0));
}

static int is_ws(WCHAR c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; }

/* The reply trimmed, with the selection's own leading/trailing whitespace and CRLF line ends. */
static WCHAR* fit_reply(const WCHAR* orig, const WCHAR* res) {
  int n = wlen(orig), a = 0, b = n, ra = 0, rb = wlen(res), i, o = 0;
  WCHAR* out;
  while (a < n && is_ws(orig[a])) a++;
  while (b > a && is_ws(orig[b - 1])) b--;
  while (ra < rb && is_ws(res[ra])) ra++;
  while (rb > ra && is_ws(res[rb - 1])) rb--;
  if (rb - ra >= 13 && CompareStringOrdinal(res + ra, 6, L"<text>", 6, TRUE) == CSTR_EQUAL &&
      CompareStringOrdinal(res + rb - 7, 7, L"</text>", 7, TRUE) == CSTR_EQUAL) {
    ra += 6;
    rb -= 7;
    while (ra < rb && is_ws(res[ra])) ra++;
    while (rb > ra && is_ws(res[rb - 1])) rb--;
  }
  if (!(out = (WCHAR*)mem_alloc((SIZE_T)(a + 2 * (rb - ra) + (n - b) + 1) * sizeof(WCHAR)))) return 0;
  for (i = 0; i < a; i++) out[o++] = orig[i];
  for (i = ra; i < rb; i++) {
    if (res[i] == L'\n' && (i == ra || res[i - 1] != L'\r')) out[o++] = L'\r';
    out[o++] = res[i];
  }
  for (i = b; i < n; i++) out[o++] = orig[i];
  out[o] = 0;
  return out;
}

static void do_convert(void) {
  int n = wlen(job.text), t;
  WCHAR* out = (WCHAR*)mem_alloc((SIZE_T)(n + 1) * sizeof(WCHAR));
  t = out ? eng_convert_text(job.text, n, out) : -1;
  if (t < 0) {
    mem_free(out);
    clip_restore();
    job_end();
    hint_show(L"Nothing to convert in this text", 2000);
    return;
  }
  job.result = out;
  convCount++;
  PostMessageW(hWnd, WM_STATS, 0, 0);
  switch_layout_in(job.target, t);
  paste_start();
}

static void ai_menu(void) {
  WCHAR langs[MAXL][64], label[96], instr[700];
  HMENU m = CreatePopupMenu();
  POINT pt;
  int i, nl, cmd, ch;
  AppendMenuW(m, MF_STRING, 1, L"&Fix spelling and grammar");
  AppendMenuW(m, MF_STRING, 2, L"&Improve writing");
  AppendMenuW(m, MF_STRING, 3, L"Make &shorter");
  AppendMenuW(m, MF_STRING, 4, L"Make more f&ormal");
  AppendMenuW(m, MF_STRING, 5, L"Make more friend&ly");
  AppendMenuW(m, MF_SEPARATOR, 0, 0);
  nl = target_languages(langs);
  for (i = 0; i < nl; i++) {
    wsprintfW(label, L"&Translate to %s", langs[i]);
    AppendMenuW(m, MF_STRING, 10 + i, label);
  }
  AppendMenuW(m, MF_SEPARATOR, 0, 0);
  AppendMenuW(m, MF_STRING, 30, L"Convert keyboard la&yout (no AI)");
  AppendMenuW(m, MF_STRING, 31, L"&Ask Claude\x2026");
  SetMenuDefaultItem(m, 1, FALSE);
  caret_point(&pt, &ch);
  job.state = ST_CHOOSE;
  bring_to_front(hWnd);
  PostMessageW(hWnd, WM_KEYDOWN, VK_DOWN, 0);     /* highlight the first item: Enter picks "Fix" */
  cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y + ch, 0, hWnd, 0);
  PostMessageW(hWnd, WM_NULL, 0, 0);
  DestroyMenu(m);
  if (cmd == 31) {
    if (!ui_ask(0, instr, 700)) cmd = 0;
  } else if (cmd >= 10 && cmd < 10 + nl) {
    wsprintfW(instr, L"Translate it into %s. Keep the tone, names and formatting.", langs[cmd - 10]);
  } else if (cmd >= 1 && cmd <= 5) {
    wcopy(instr, INSTR[cmd], 700);
  }
  back_to_target();
  if (!cmd) {
    clip_restore();
    job_end();
  } else if (cmd == 30) {
    do_convert();
  } else {
    ai_start(instr);
  }
}

LRESULT ai_message(UINT m, WPARAM w, LPARAM l) {
  WCHAR msg[260];
  AIREQ* r;
  WCHAR* t;
  switch (m) {
  case WM_SEL:
    sel_start((int)w);
    break;
  case WM_SEL_DONE:
    t = (WCHAR*)l;
    if ((LONG)w != job.seq || job.state != ST_CAPTURE) { mem_free(t); break; }
    if (!t || !t[0] || wlen(t) > MAXSEL) {
      clip_restore();
      job_end();
      hint_show(t && t[0] ? L"That selection is too long" : L"Select some text first", 2500);
      mem_free(t);
      break;
    }
    job.text = t;
    if (job.act == ACT_SELCONV) do_convert();
    else if (job.act == ACT_AIFIX) ai_start(INSTR[1]);
    else ai_menu();
    break;
  case WM_AI_DONE:
    r = (AIREQ*)l;
    if (r->test) {
      if (r->ok) wsprintfW(msg, L"Connected \x2014 Claude answered in %lu.%lu s.", r->ms / 1000, r->ms % 1000 / 100);
      else wsprintfW(msg, L"Not working: %s.", r->err);
      ui_ai_result(msg);
    } else if (r->seq == job.seq && job.state == ST_AI) {
      hint_hide();
      if (!r->ok) {
        clip_restore();
        job_end();
        wsprintfW(msg, L"Claude: %s", r->err);
        hint_show(msg, 5000);
      } else if ((job.result = fit_reply(job.text, r->out)) != 0) {
        aiCount++;
        PostMessageW(hWnd, WM_STATS, 0, 0);
        back_to_target();
        paste_start();
      } else {
        clip_restore();
        job_end();
      }
    }
    mem_free(r->text);
    mem_free(r->out);
    mem_free(r);
    break;
  case WM_JOB_END:
    if ((LONG)w != job.seq) break;
    if (l == 2) {                                  /* cancelled with Esc */
      clip_restore();
      hint_show(L"Cancelled", 1000);
    } else if (!l) {
      hint_show(L"The window changed \x2014 the result is on the clipboard", 3500);
    }
    job_end();
    break;
  case WM_UPDATE:
    t = (WCHAR*)l;
    wsprintfW(msg, L"LangFix %s is available. Click here to open the download page.", t);
    balloon(L"LangFix update", msg);
    mem_free(t);
    break;
  }
  return 0;
}
