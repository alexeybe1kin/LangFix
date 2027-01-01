/* LangFix - the Claude Messages API: settings, the encrypted API key and one request. */
#include "net.h"
#include <wincrypt.h>

#define API_VERSION  L"2026-10-21"
#define DEFAULT_BASE L"https://api.anthropic.com"
#define FALLBACK_BETA L"server-side-fallback-2026-07-01"

DWORD aiEnabled = 1, aiModel, aiMenuHk, aiFixHk;
static WCHAR aiBase[256];

static const struct { const char* id; const WCHAR* label; int fallbacks; } AI_MODELS[NMODELS] = {
  { "claude-opus-5-5",   L"Claude Opus 5.5 \x2014 best quality (recommended)", 1 },
  { "claude-sonnet-5-5", L"Claude Sonnet 5.5 \x2014 faster", 1 },
  { "claude-haiku-5-5",  L"Claude Haiku 5.5 \x2014 fastest and cheapest", 0 },
};

const WCHAR* ai_model_label(int i) { return AI_MODELS[i].label; }

void ai_load_settings(void) {
  aiEnabled = reg_dword(L"AiEnabled", 1);
  aiModel = reg_dword(L"AiModel", 0);
  if (aiModel >= NMODELS) aiModel = 0;
  aiMenuHk = reg_dword(L"AiMenuHotkey", VK_SPACE | (HOTKEYF_CONTROL | HOTKEYF_ALT) << 8);
  aiFixHk = reg_dword(L"AiFixHotkey", VK_RETURN | (HOTKEYF_CONTROL | HOTKEYF_ALT) << 8);
  if (!reg_str(L"AiBaseUrl", aiBase, 256)) wcopy(aiBase, DEFAULT_BASE, 256);
}

/* ---------- API key (DPAPI, bound to this Windows account) ---------- */

int ai_key_get(WCHAR* out, int max) {
  BYTE buf[2048];
  DWORD sz = sizeof buf;
  DATA_BLOB in, plain;
  out[0] = 0;
  if (!RegGetValueW(HKEY_CURRENT_USER, REGKEY, L"AiKey", RRF_RT_REG_BINARY, 0, buf, &sz)) {
    in.cbData = sz;
    in.pbData = buf;
    if (CryptUnprotectData(&in, 0, 0, 0, 0, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
      wcopy(out, (const WCHAR*)plain.pbData, max);
      SecureZeroMemory(plain.pbData, plain.cbData);
      LocalFree(plain.pbData);
    }
  }
  if (!out[0] && GetEnvironmentVariableW(L"ANTHROPIC_API_KEY", out, (DWORD)max) >= (DWORD)max) out[0] = 0;
  return out[0] != 0;
}

void ai_key_set(const WCHAR* key) {
  DATA_BLOB in, out;
  if (!key[0]) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, REGKEY, L"AiKey");
    return;
  }
  in.cbData = (DWORD)((wlen(key) + 1) * sizeof(WCHAR));
  in.pbData = (BYTE*)key;
  if (CryptProtectData(&in, L"LangFix API key", 0, 0, 0, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
    RegSetKeyValueW(HKEY_CURRENT_USER, REGKEY, L"AiKey", REG_BINARY, out.pbData, out.cbData);
    LocalFree(out.pbData);
  }
}

/* ---------- Claude ---------- */

/* English names of the languages LangFix switches between ("English", "Russian", ...). */
int target_languages(WCHAR (*names)[64]) {
  WCHAR nm[64];
  int g, j, n = 0;
  for (g = 0; g < g_nlay && n < MAXL; g++) {
    if (!g_lay[g].enabled || !g_lay[g].nloc) continue;
    if (!GetLocaleInfoEx(g_lay[g].loc[0], LOCALE_SENGLISHLANGUAGENAME, nm, 64)) continue;
    for (j = 0; j < n && !weq(names[j], nm); j++) {}
    if (j == n) wcopy(names[n++], nm, 64);
  }
  return n;
}

static void build_body(SB* b, const WCHAR* instr, const WCHAR* text) {
  static WCHAR sys[1200], user[MAXSEL + 900];
  WCHAR langs[MAXL][64];
  int i, n = target_languages(langs);
  wcopy(sys,
        L"You edit text for someone typing in a Windows app. The user message holds an instruction and the "
        L"text between <text> and </text>. Reply with only the resulting text: no quotes, labels, explanations "
        L"or markdown that the original doesn't use. Keep line breaks, lists and emojis unless the instruction "
        L"asks otherwise. Some words may have been typed on the wrong keyboard layout (for example \"ghbdtn\" "
        L"meaning \"\x043F\x0440\x0438\x0432\x0435\x0442\", or \"\x05D9\x05E7\x05DA\x05DA\x05DD\" meaning "
        L"\"hello\"); read them as the words the person meant.", 1200);
  if (n) {
    wcat(sys, L" They write in ", 1200);
    for (i = 0; i < n; i++) {
      if (i) wcat(sys, i == n - 1 ? L" and " : L", ", 1200);
      wcat(sys, langs[i], 1200);
    }
    wcat(sys, L".", 1200);
  }
  wcopy(user, L"Instruction: ", MAXSEL + 900);
  wcat(user, instr, MAXSEL + 900);
  wcat(user, L"\n\n<text>\n", MAXSEL + 900);
  wcat(user, text, MAXSEL + 900);
  wcat(user, L"\n</text>", MAXSEL + 900);

  sb_str(b, "{\"model\":\"");
  sb_str(b, AI_MODELS[aiModel].id);
  sb_str(b, "\",\"max_tokens\":16000,\"output_config\":{\"effort\":\"low\"},");
  if (AI_MODELS[aiModel].fallbacks) sb_str(b, "\"fallbacks\":\"default\",");
  sb_str(b, "\"system\":");
  sb_json(b, sys);
  sb_str(b, ",\"messages\":[{\"role\":\"user\",\"content\":");
  sb_json(b, user);
  sb_str(b, "}]}");
}

static void friendly_error(DWORD status, const char* resp, DWORD n, WCHAR* err, int max) {
  const char *e = resp + n, *eo, *msg;
  WCHAR* w = 0;
  switch (status) {
  case 401: wcopy(err, L"the API key was rejected \x2014 check it in LangFix \x2192 AI", max); return;
  case 402: wcopy(err, L"there is a billing problem on your Anthropic account", max); return;
  case 429: wcopy(err, L"rate limit reached \x2014 try again in a moment", max); return;
  case 529: case 503: wcopy(err, L"Claude is overloaded right now \x2014 try again shortly", max); return;
  }
  if (resp && (eo = js_key(resp, e, "error")) != 0 && (msg = js_key(eo, e, "message")) != 0) w = js_wstr(msg, e);
  if (w) { wcopy(err, w, max); mem_free(w); }
  else wsprintfW(err, L"the API answered with HTTP %lu", status);
}

/* Runs on a worker thread. Returns 1 with *out (caller frees) or 0 with err. */
int claude_call(const WCHAR* instr, const WCHAR* text, WCHAR** out, WCHAR* err, int errMax) {
  static const WCHAR fmt[] = L"content-type: application/json\r\nx-api-key: %s\r\nanthropic-version: " API_VERSION L"\r\n%s";
  WCHAR key[256], url[320], headers[600];
  SB body = { 0, 0, 0 };
  char* resp = 0;
  const char *e, *root, *p, *el, *ty;
  DWORD n = 0, status = 0;
  int tries, ok = 0, len;
  WCHAR *piece, *acc = 0;
  *out = 0;
  err[0] = 0;
  if (!ai_key_get(key, 256)) { wcopy(err, L"no API key", errMax); return 0; }
  wcopy(url, aiBase, 300);
  len = wlen(url);
  while (len && url[len - 1] == L'/') url[--len] = 0;
  wcat(url, L"/v1/messages", 320);
  wsprintfW(headers, fmt, key, AI_MODELS[aiModel].fallbacks ? L"anthropic-beta: " FALLBACK_BETA L"\r\n" : L"");
  SecureZeroMemory(key, sizeof key);
  build_body(&body, instr, text);

  for (tries = 0; tries < 2; tries++) {      /* one retry for overload / rate limits / network */
    mem_free(resp);
    resp = 0;
    if (!http_request(L"POST", url, headers, body.p, (DWORD)body.n, &resp, &n, &status, 90000)) {
      wcopy(err, L"can't reach the Claude API \x2014 check your internet connection", errMax);
      if (!tries) { Sleep(1000); continue; }
      break;
    }
    if ((status == 429 || status == 500 || status == 503 || status == 529) && !tries) { Sleep(1500); continue; }
    break;
  }
  SecureZeroMemory(headers, sizeof headers);
  mem_free(body.p);
  if (!resp) return 0;
  e = resp + n;
  root = js_ws(resp, e);
  if (status != 200) {
    friendly_error(status, root, (DWORD)(e - root), err, errMax);
  } else if (js_is(js_key(root, e, "stop_reason"), e, "\"refusal\"")) {
    wcopy(err, L"Claude declined to change this text", errMax);
  } else if ((p = js_key(root, e, "content")) != 0 && *p == '[') {
    /* concatenate the text blocks; thinking (and fallback) blocks are skipped */
    for (p = js_ws(p + 1, e); p < e && *p == '{'; ) {
      el = p;
      ty = js_key(el, e, "type");
      if (js_is(ty, e, "\"text\"") && (piece = js_wstr(js_key(el, e, "text"), e)) != 0) {
        int a = acc ? wlen(acc) : 0, b = wlen(piece);
        WCHAR* nb = (WCHAR*)mem_alloc((SIZE_T)(a + b + 1) * sizeof(WCHAR));
        if (nb) {
          if (acc) wcopy(nb, acc, a + 1);
          wcopy(nb + a, piece, b + 1);
        }
        mem_free(acc);
        mem_free(piece);
        acc = nb;
      }
      p = js_ws(js_skip(el, e), e);
      if (p < e && *p == ',') p = js_ws(p + 1, e);
    }
    if (acc && acc[0]) { *out = acc; ok = 1; }
    else { mem_free(acc); wcopy(err, L"Claude returned no text", errMax); }
  } else {
    wcopy(err, L"unexpected answer from the API", errMax);
  }
  mem_free(resp);
  return ok;
}
