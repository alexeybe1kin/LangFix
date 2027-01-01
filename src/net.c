/* LangFix - small JSON writer and reader, and HTTP requests over WinHTTP. */
#include "net.h"
#include <winhttp.h>

/* ---------- JSON (UTF-8) ---------- */

void sb_put(SB* b, const char* s, int n) {
  char* np;
  if (b->n + n + 1 > b->cap) {
    b->cap = (b->n + n + 1) * 2 + 256;
    np = b->p ? (char*)HeapReAlloc(GetProcessHeap(), 0, b->p, (SIZE_T)b->cap) : (char*)mem_alloc((SIZE_T)b->cap);
    if (!np) return;
    b->p = np;
  }
  memcpy(b->p + b->n, s, (SIZE_T)n);
  b->n += n;
  b->p[b->n] = 0;
}

void sb_str(SB* b, const char* s) { sb_put(b, s, lstrlenA(s)); }

/* A JSON string literal from UTF-16 text. */
void sb_json(SB* b, const WCHAR* w) {
  char u[16];
  int i, j, n;
  sb_put(b, "\"", 1);
  for (i = 0; w[i]; ) {
    WCHAR c = w[i];
    if (c == L'"') { sb_put(b, "\\\"", 2); i++; }
    else if (c == L'\\') { sb_put(b, "\\\\", 2); i++; }
    else if (c == L'\n') { sb_put(b, "\\n", 2); i++; }
    else if (c == L'\r') { sb_put(b, "\\r", 2); i++; }
    else if (c == L'\t') { sb_put(b, "\\t", 2); i++; }
    else if (c < 0x20) { wsprintfA(u, "\\u%04x", c); sb_put(b, u, 6); i++; }
    else if (c < 0x80) { u[0] = (char)c; sb_put(b, u, 1); i++; }
    else {                                       /* a run of non-ASCII text (keeps surrogate pairs together) */
      for (j = i; w[j] >= 0x80; j++) {}
      n = WideCharToMultiByte(CP_UTF8, 0, w + i, j - i, 0, 0, 0, 0);
      if (n > 0) {
        char* tmp = (char*)mem_alloc((SIZE_T)n);
        if (tmp) {
          WideCharToMultiByte(CP_UTF8, 0, w + i, j - i, tmp, n, 0, 0);
          sb_put(b, tmp, n);
          mem_free(tmp);
        }
      }
      i = j;
    }
  }
  sb_put(b, "\"", 1);
}

const char* js_ws(const char* p, const char* e) {
  while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
  return p;
}

static const char* js_skip_str(const char* p, const char* e) {
  for (p++; p < e && *p != '"'; p++)
    if (*p == '\\') p++;
  return p < e ? p + 1 : e;
}

/* Skips one JSON value. */
const char* js_skip(const char* p, const char* e) {
  int depth = 0;
  p = js_ws(p, e);
  if (p >= e) return e;
  if (*p == '"') return js_skip_str(p, e);
  if (*p != '{' && *p != '[') {
    while (p < e && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
  }
  while (p < e) {
    if (*p == '"') { p = js_skip_str(p, e); continue; }
    if (*p == '{' || *p == '[') depth++;
    else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
    p++;
  }
  return e;
}

/* The value of `key` in the object starting at obj, or 0. */
const char* js_key(const char* obj, const char* e, const char* key) {
  const char* p = js_ws(obj, e);
  const char* k;
  int n = lstrlenA(key), match;
  if (p >= e || *p != '{') return 0;
  for (p++;;) {
    p = js_ws(p, e);
    if (p >= e || *p != '"') return 0;
    k = p + 1;
    p = js_skip_str(p, e);
    match = p - 1 - k == n && CompareStringA(LOCALE_INVARIANT, 0, k, n, key, n) == CSTR_EQUAL;
    p = js_ws(p, e);
    if (p >= e || *p != ':') return 0;
    p = js_ws(p + 1, e);
    if (match) return p;
    p = js_ws(js_skip(p, e), e);
    if (p >= e || *p != ',') return 0;
    p++;
  }
}

int js_is(const char* p, const char* e, const char* lit) {
  int n = lstrlenA(lit);
  return p && e - p >= n && CompareStringA(LOCALE_INVARIANT, 0, p, n, lit, n) == CSTR_EQUAL;
}

static int hexv(char c) {
  return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* Decodes the JSON string at p into newly allocated UTF-16 (caller frees). */
WCHAR* js_wstr(const char* p, const char* e) {
  char* u;
  WCHAR* w;
  unsigned cp, lo;
  int n = 0, wn, k;
  const char* q;
  if (!p || p >= e || *p != '"') return 0;
  if (!(u = (char*)mem_alloc((SIZE_T)(e - p) + 8))) return 0;
  for (q = p + 1; q < e && *q != '"'; q++) {
    if (*q != '\\') { u[n++] = *q; continue; }
    if (++q >= e) break;
    switch (*q) {
    case 'n': u[n++] = '\n'; break;
    case 'r': u[n++] = '\r'; break;
    case 't': u[n++] = '\t'; break;
    case 'b': u[n++] = '\b'; break;
    case 'f': u[n++] = '\f'; break;
    case 'u':
      for (cp = 0, k = 1; k <= 4 && q + k < e && hexv(q[k]) >= 0; k++) cp = cp * 16 + (unsigned)hexv(q[k]);
      q += 4;
      if (cp >= 0xD800 && cp < 0xDC00 && q + 6 < e && q[1] == '\\' && q[2] == 'u') {
        for (lo = 0, k = 3; k <= 6 && hexv(q[k]) >= 0; k++) lo = lo * 16 + (unsigned)hexv(q[k]);
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        q += 6;
      }
      if (cp < 0x80) u[n++] = (char)cp;
      else if (cp < 0x800) { u[n++] = (char)(0xC0 | cp >> 6); u[n++] = (char)(0x80 | (cp & 63)); }
      else if (cp < 0x10000) { u[n++] = (char)(0xE0 | cp >> 12); u[n++] = (char)(0x80 | (cp >> 6 & 63)); u[n++] = (char)(0x80 | (cp & 63)); }
      else { u[n++] = (char)(0xF0 | cp >> 18); u[n++] = (char)(0x80 | (cp >> 12 & 63)); u[n++] = (char)(0x80 | (cp >> 6 & 63)); u[n++] = (char)(0x80 | (cp & 63)); }
      break;
    default: u[n++] = *q;                        /* \" \\ \/ */
    }
  }
  wn = MultiByteToWideChar(CP_UTF8, 0, u, n, 0, 0);
  if ((w = (WCHAR*)mem_alloc((SIZE_T)(wn + 1) * sizeof(WCHAR))) != 0) {
    MultiByteToWideChar(CP_UTF8, 0, u, n, w, wn);
    w[wn] = 0;
  }
  mem_free(u);
  return w;
}

/* ---------- HTTP (WinHTTP) ---------- */

int http_request(const WCHAR* method, const WCHAR* url, const WCHAR* headers, const char* body, DWORD bodyLen,
                        char** resp, DWORD* respLen, DWORD* status, int timeoutMs) {
  URL_COMPONENTS uc;
  WCHAR host[256], path[1024];
  HINTERNET hs = 0, hc = 0, hr = 0;
  DWORD sz, avail, got, cap = 0;
  char* buf = 0;
  int ok = 0;
  *resp = 0;
  *respLen = *status = 0;
  zero(&uc, sizeof uc);
  uc.dwStructSize = sizeof uc;
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 1024;
  if (!WinHttpCrackUrl(url, 0, 0, &uc)) return 0;
  if (!(hs = WinHttpOpen(L"LangFix/" APP_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                         WINHTTP_NO_PROXY_BYPASS, 0)))
    return 0;
  WinHttpSetTimeouts(hs, 10000, 10000, 30000, timeoutMs);
  if ((hc = WinHttpConnect(hs, host, uc.nPort, 0)) != 0 &&
      (hr = WinHttpOpenRequest(hc, method, path, 0, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                               uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)) != 0 &&
      WinHttpSendRequest(hr, headers, (DWORD)-1L, (void*)body, bodyLen, bodyLen, 0) &&
      WinHttpReceiveResponse(hr, 0)) {
    sz = sizeof *status;
    WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        status, &sz, WINHTTP_NO_HEADER_INDEX);
    ok = 1;
    while (WinHttpQueryDataAvailable(hr, &avail) && avail) {
      if (*respLen + avail + 1 > cap) {
        char* nb;
        cap = (*respLen + avail + 1) * 2;
        if (cap > 8 * 1024 * 1024) { ok = 0; break; }
        nb = buf ? (char*)HeapReAlloc(GetProcessHeap(), 0, buf, cap) : (char*)mem_alloc(cap);
        if (!nb) { ok = 0; break; }
        buf = nb;
      }
      if (!WinHttpReadData(hr, buf + *respLen, avail, &got) || !got) break;
      *respLen += got;
    }
    if (buf) buf[*respLen] = 0;
  }
  if (hr) WinHttpCloseHandle(hr);
  if (hc) WinHttpCloseHandle(hc);
  WinHttpCloseHandle(hs);
  if (!ok) { mem_free(buf); buf = 0; *respLen = 0; }
  *resp = buf;
  return ok;
}
