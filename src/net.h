/* LangFix - JSON and HTTP helpers in net.c, used by claude.c and update.c. */
#pragma once
#include "app.h"

typedef struct { char* p; int n, cap; } SB;      /* a growing UTF-8 string */

void  sb_put(SB* b, const char* s, int n);
void  sb_str(SB* b, const char* s);
void  sb_json(SB* b, const WCHAR* w);
const char* js_ws(const char* p, const char* e);
const char* js_skip(const char* p, const char* e);
const char* js_key(const char* obj, const char* e, const char* key);
int   js_is(const char* p, const char* e, const char* lit);
WCHAR* js_wstr(const char* p, const char* e);
int   http_request(const WCHAR* method, const WCHAR* url, const WCHAR* headers, const char* body, DWORD bodyLen,
                   char** resp, DWORD* respLen, DWORD* status, int timeoutMs);
