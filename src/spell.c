/* LangFix - the Windows spellchecker, on its own thread. */
#include "app.h"
#include <spellcheck.h>

#define MAXQ       16

static const CLSID CLSID_SCF_       = {0x7AB36653,0x1796,0x484B,{0xBD,0xFA,0xE7,0x4F,0x1D,0xB7,0xC1,0xDC}};
static const IID   IID_SCF_         = {0x8E018A9D,0x2415,0x4677,{0xBF,0x08,0x79,0x4E,0xA6,0x1F,0x94,0xBB}};

/* ---------- spellchecker worker thread ----------
   The Windows spellchecker runs on its own MTA thread; the hook thread hands it a
   batch and waits at most a few dozen ms, so a slow dictionary can never stall typing. */

static CRITICAL_SECTION cs;
static HANDLE evReq, evResp;
static LONG   reqSeq, doneSeq;
static int    qn, qmode[MAXQ], qres[MAXQ];
static WCHAR  qloc[MAXQ][LOCALE_NAME_MAX_LENGTH], qw[MAXQ][MAXW + 1];

static ISpellCheckerFactory* fac;
static struct { WCHAR loc[LOCALE_NAME_MAX_LENGTH]; ISpellChecker* sc; } chk[16];
static int nchk;

static ISpellChecker* checker(const WCHAR* loc) {
  int i;
  BOOL sup = FALSE;
  ISpellChecker* sc = 0;
  for (i = 0; i < nchk; i++)
    if (CompareStringOrdinal(chk[i].loc, -1, loc, -1, TRUE) == CSTR_EQUAL) return chk[i].sc;
  if (!fac || nchk == 16) return 0;
  if (SUCCEEDED(ISpellCheckerFactory_IsSupported(fac, loc, &sup)) && sup)
    ISpellCheckerFactory_CreateSpellChecker(fac, loc, &sc);
  wcopy(chk[nchk].loc, loc, LOCALE_NAME_MAX_LENGTH);
  chk[nchk].sc = sc;
  return chk[nchk++].sc;
}

static int spell_check(ISpellChecker* sc, const WCHAR* w) {
  IEnumSpellingError* e = 0;
  ISpellingError* err = 0;
  int r;
  if (!sc || FAILED(ISpellChecker_Check(sc, w, &e)) || !e) return -1;
  r = IEnumSpellingError_Next(e, &err) == S_OK ? 0 : 1;
  if (err) ISpellingError_Release(err);
  IEnumSpellingError_Release(e);
  return r;
}

/* 1 if the dictionary suggests a word one edit away from w (w is probably a typo). */
static int spell_typo(ISpellChecker* sc, const WCHAR* w) {
  IEnumString* es = 0;
  LPOLESTR s;
  ULONG got;
  int found = 0, n = wlen(w);
  if (!sc || FAILED(ISpellChecker_Suggest(sc, w, &es)) || !es) return -1;
  while (!found && IEnumString_Next(es, 1, &s, &got) == S_OK) {
    found = eng_one_edit(s, wlen(s), w, n);
    CoTaskMemFree(s);
  }
  IEnumString_Release(es);
  return found;
}

static DWORD WINAPI spell_thread(void* unused) {
  static WCHAR loc[MAXQ][LOCALE_NAME_MAX_LENGTH], w[MAXQ][MAXW + 1];
  int res[MAXQ], mode[MAXQ], n, i;
  LONG seq;
  (void)unused;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   /* the hook thread waits for us */
  CoInitializeEx(0, COINIT_MULTITHREADED);
  CoCreateInstance(&CLSID_SCF_, 0, CLSCTX_INPROC_SERVER, &IID_SCF_, (void**)&fac);
  for (;;) {
    WaitForSingleObject(evReq, INFINITE);
    EnterCriticalSection(&cs);
    seq = reqSeq;
    n = qn;
    for (i = 0; i < n; i++) {
      wcopy(loc[i], qloc[i], LOCALE_NAME_MAX_LENGTH);
      wcopy(w[i], qw[i], MAXW + 1);
      mode[i] = qmode[i];
    }
    LeaveCriticalSection(&cs);
    for (i = 0; i < n; i++)
      res[i] = mode[i] ? spell_typo(checker(loc[i]), w[i]) : spell_check(checker(loc[i]), w[i]);
    EnterCriticalSection(&cs);
    if (seq == reqSeq) {
      for (i = 0; i < n; i++) qres[i] = res[i];
      doneSeq = seq;
    }
    LeaveCriticalSection(&cs);
    SetEvent(evResp);
  }
}

int spell_ask(DICTQ* q, int nq, DWORD timeout) {
  int map[MAXQ], i, j, k, n = 0, r, *d;
  LONG seq;
  DWORD t0 = GetTickCount(), el;
  EnterCriticalSection(&cs);
  for (i = 0; i < nq; i++) {
    const LAYOUT* L = &g_lay[q[i].g];
    q[i].res = -1;
    for (j = 0; j < L->nloc && n < MAXQ; j++, n++) {
      wcopy(qloc[n], L->loc[j], LOCALE_NAME_MAX_LENGTH);
      for (k = 0; k < q[i].n && k < MAXW; k++) qw[n][k] = q[i].w[k];
      qw[n][k] = 0;
      qmode[n] = q[i].typo;
      map[n] = i;
    }
  }
  qn = n;
  seq = ++reqSeq;
  LeaveCriticalSection(&cs);
  SetEvent(evReq);
  if (!timeout) return 1;
  for (;;) {
    el = GetTickCount() - t0;
    if (el >= timeout || WaitForSingleObject(evResp, timeout - el) != WAIT_OBJECT_0) return 0;
    EnterCriticalSection(&cs);
    if (doneSeq == seq) {
      for (j = 0; j < n; j++) {
        r = qres[j];
        d = &q[map[j]].res;
        if (r == 1) *d = 1;
        else if (r == 0 && *d != 1) *d = 0;
      }
      LeaveCriticalSection(&cs);
      return 1;
    }
    LeaveCriticalSection(&cs);
  }
}

int spell_batch(DICTQ* q, int nq) { return spell_ask(q, nq, 50); }

/* Load every layout's dictionary in the background so the first real word is fast. */
void spell_warm(void) {
  DICTQ q[MAXL];
  int g;
  for (g = 0; g < g_nlay; g++) {
    q[g].g = g;
    q[g].w = L"hello";
    q[g].n = 5;
    q[g].typo = 0;
  }
  spell_ask(q, g_nlay, 0);
}

void spell_start(void) {
  InitializeCriticalSection(&cs);
  evReq = CreateEventW(0, FALSE, FALSE, 0);
  evResp = CreateEventW(0, FALSE, FALSE, 0);
  CloseHandle(CreateThread(0, 0, spell_thread, 0, 0, 0));
  spell_warm();
}
