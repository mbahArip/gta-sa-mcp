/*
 * gta_mcp_test.h — small test harness for GTA SA ASI plugins.
 *
 * Usage:
 *   #include <gta_mcp_test.h>              // declarations
 *   static const GtaMcpPatchEntry kPatches[] = {
 *       { 0x541DD0, 5, "CPad::UpdatePads hook" },
 *   };
 *   #define GTA_MCP_TEST_IMPLEMENTATION
 *   #define GTA_MCP_MANIFEST_NAME "myplugin.asi"
 *   #define GTA_MCP_MANIFEST_PATCHES kPatches
 *   #define GTA_MCP_MANIFEST_PATCH_COUNT 1
 *   #include <gta_mcp_test.h>             // exports + test state
 *
 * Hooks/events should be registered with explicit IDs and removed in the
 * unload callback so plugin_unload/plugin_reload can verify cleanup:
 *   enum { HOOK_TICK = 0x2001 };
 *   Events::gameProcessEvent.AddAfterAtId(HOOK_TICK, OnTick);
 *   GTA_MCP_SET_UNLOAD([]{ Events::gameProcessEvent.RemoveAfterById(HOOK_TICK); });
 *
 * The header exports GtaMcpGetManifest, GtaMcpTestStatus, GtaMcpTestReset
 * and GtaMcpUnload from the translation unit that defines
 * GTA_MCP_TEST_IMPLEMENTATION. plugin_test_status reports
 * hit counters, assertions and a log with an explicit truncation flag.
 */
#ifndef GTA_MCP_TEST_DECLARED
#define GTA_MCP_TEST_DECLARED

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GtaMcpPatchEntry {
    uint32_t address;
    uint32_t size;
    const char* purpose;
} GtaMcpPatchEntry;

typedef struct GtaMcpManifest {
    uint32_t version;
    const char* name;
    const GtaMcpPatchEntry* patches;
    uint32_t patchCount;
} GtaMcpManifest;

typedef void (*GtaMcpUnloadCallback)(void);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport) const GtaMcpManifest* GtaMcpGetManifest(void);
__declspec(dllexport) const char* GtaMcpTestStatus(void);
__declspec(dllexport) void GtaMcpTestReset(void);
__declspec(dllexport) void GtaMcpUnload(void);

void GtaMcpTestHit(const char* name);
void GtaMcpTestAssert(int condition, const char* message, const char* file, int line);
void GtaMcpTestLog(const char* fmt, ...);
void GtaMcpTestSetUnload(GtaMcpUnloadCallback callback);

#ifdef __cplusplus
}
#endif

#define GTA_MCP_HIT(name) GtaMcpTestHit(name)
#define GTA_MCP_ASSERT(cond, message) GtaMcpTestAssert((cond) ? 1 : 0, message, __FILE__, __LINE__)
#define GTA_MCP_LOG(...) GtaMcpTestLog(__VA_ARGS__)
#define GTA_MCP_SET_UNLOAD(callback) GtaMcpTestSetUnload(callback)

#endif // GTA_MCP_TEST_DECLARED

#ifdef GTA_MCP_TEST_IMPLEMENTATION
#ifndef GTA_MCP_TEST_IMPLEMENTED
#define GTA_MCP_TEST_IMPLEMENTED

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#ifndef GTA_MCP_MANIFEST_NAME
#define GTA_MCP_MANIFEST_NAME "unknown.asi"
#endif
#ifndef GTA_MCP_MANIFEST_PATCHES
#define GTA_MCP_MANIFEST_PATCHES nullptr
#endif
#ifndef GTA_MCP_MANIFEST_PATCH_COUNT
#define GTA_MCP_MANIFEST_PATCH_COUNT 0
#endif

#define GTA_MCP_MAX_HITS 32
#define GTA_MCP_LOG_CAPACITY 4096
#define GTA_MCP_ASSERT_CAPACITY 2048

struct GtaMcpHitEntry {
    char name[32];
    uint32_t count;
};

static GtaMcpHitEntry g_gtaMcpHits[GTA_MCP_MAX_HITS];
static int g_gtaMcpHitCount = 0;
static uint32_t g_gtaMcpAssertionsPassed = 0;
static uint32_t g_gtaMcpAssertionsFailed = 0;
static char g_gtaMcpLog[GTA_MCP_LOG_CAPACITY];
static int g_gtaMcpLogLen = 0;
static int g_gtaMcpLogTruncated = 0;
static char g_gtaMcpAssertLog[GTA_MCP_ASSERT_CAPACITY];
static int g_gtaMcpAssertLogLen = 0;
static int g_gtaMcpAssertLogTruncated = 0;
static GtaMcpUnloadCallback g_gtaMcpUnloadCallback = nullptr;
static char g_gtaMcpStatusJson[65536];

extern "C" const GtaMcpManifest* GtaMcpGetManifest(void) {
    static const GtaMcpManifest manifest = {
        1,
        GTA_MCP_MANIFEST_NAME,
        GTA_MCP_MANIFEST_PATCHES,
        (uint32_t)GTA_MCP_MANIFEST_PATCH_COUNT,
    };
    return &manifest;
}

static void GtaMcpAppend(char* buffer, int capacity, int* length, int* truncated, const char* text) {
    int incoming = (int)strlen(text);
    int room = capacity - 1 - *length;
    if (room <= 0) {
        *truncated = 1;
        return;
    }
    int take = incoming < room ? incoming : room;
    memcpy(buffer + *length, text, (size_t)take);
    *length += take;
    buffer[*length] = '\0';
    if (take < incoming) *truncated = 1;
}

void GtaMcpTestHit(const char* name) {
    if (!name || !*name) return;
    for (int i = 0; i < g_gtaMcpHitCount; i++) {
        if (strcmp(g_gtaMcpHits[i].name, name) == 0) {
            g_gtaMcpHits[i].count++;
            return;
        }
    }
    if (g_gtaMcpHitCount >= GTA_MCP_MAX_HITS) return;
    GtaMcpHitEntry& entry = g_gtaMcpHits[g_gtaMcpHitCount++];
    snprintf(entry.name, sizeof(entry.name), "%s", name);
    entry.count = 1;
}

void GtaMcpTestAssert(int condition, const char* message, const char* file, int line) {
    if (condition) g_gtaMcpAssertionsPassed++;
    else g_gtaMcpAssertionsFailed++;
    char lineBuf[320];
    const char* base = file ? file : "?";
    const char* slash = strrchr(base, '\\');
    if (slash) base = slash + 1;
    snprintf(lineBuf, sizeof(lineBuf), "[%s] %s:%d %s\n", condition ? "PASS" : "FAIL", base, line, message ? message : "");
    GtaMcpAppend(g_gtaMcpAssertLog, GTA_MCP_ASSERT_CAPACITY, &g_gtaMcpAssertLogLen, &g_gtaMcpAssertLogTruncated, lineBuf);
}

void GtaMcpTestLog(const char* fmt, ...) {
    char lineBuf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(lineBuf, sizeof(lineBuf), fmt ? fmt : "", args);
    va_end(args);
    GtaMcpAppend(g_gtaMcpLog, GTA_MCP_LOG_CAPACITY, &g_gtaMcpLogLen, &g_gtaMcpLogTruncated, lineBuf);
    GtaMcpAppend(g_gtaMcpLog, GTA_MCP_LOG_CAPACITY, &g_gtaMcpLogLen, &g_gtaMcpLogTruncated, "\n");
}

void GtaMcpTestSetUnload(GtaMcpUnloadCallback callback) {
    g_gtaMcpUnloadCallback = callback;
}

static void GtaMcpJsonEscape(char* out, int capacity, const char* input) {
    int used = 0;
    if (capacity <= 1) return;
    for (const unsigned char* p = (const unsigned char*)(input ? input : ""); *p && used < capacity - 7; p++) {
        switch (*p) {
            case '"': out[used++] = '\\'; out[used++] = '"'; break;
            case '\\': out[used++] = '\\'; out[used++] = '\\'; break;
            case '\n': out[used++] = '\\'; out[used++] = 'n'; break;
            case '\r': out[used++] = '\\'; out[used++] = 'r'; break;
            case '\t': out[used++] = '\\'; out[used++] = 't'; break;
            default:
                if (*p < 0x20) used += snprintf(out + used, (size_t)(capacity - used), "\\u%04x", *p);
                else out[used++] = (char)*p;
                break;
        }
    }
    out[used] = '\0';
}

extern "C" const char* GtaMcpTestStatus(void) {
    char escName[128];
    char escLog[GTA_MCP_LOG_CAPACITY * 6 + 1];
    char escAssertLog[GTA_MCP_ASSERT_CAPACITY * 6 + 1];
    GtaMcpJsonEscape(escName, sizeof(escName), GTA_MCP_MANIFEST_NAME);
    GtaMcpJsonEscape(escLog, sizeof(escLog), g_gtaMcpLog);
    GtaMcpJsonEscape(escAssertLog, sizeof(escAssertLog), g_gtaMcpAssertLog);

    int pos = snprintf(g_gtaMcpStatusJson, sizeof(g_gtaMcpStatusJson),
        "{\"name\":\"%s\",\"hits\":{", escName);
    for (int i = 0; i < g_gtaMcpHitCount && pos > 0 && pos < (int)sizeof(g_gtaMcpStatusJson); i++) {
        char key[64];
        GtaMcpJsonEscape(key, sizeof(key), g_gtaMcpHits[i].name);
        pos += snprintf(g_gtaMcpStatusJson + pos, sizeof(g_gtaMcpStatusJson) - (size_t)pos,
            "%s\"%s\":%u", i ? "," : "", key, g_gtaMcpHits[i].count);
    }
    if (pos > 0 && pos < (int)sizeof(g_gtaMcpStatusJson)) {
        snprintf(g_gtaMcpStatusJson + pos, sizeof(g_gtaMcpStatusJson) - (size_t)pos,
            "},\"assertions\":{\"passed\":%u,\"failed\":%u,\"log\":\"%s\",\"truncated\":%s},"
            "\"log\":\"%s\",\"logTruncated\":%s,\"capacity\":%d}",
            g_gtaMcpAssertionsPassed, g_gtaMcpAssertionsFailed, escAssertLog,
            g_gtaMcpAssertLogTruncated ? "true" : "false",
            escLog, g_gtaMcpLogTruncated ? "true" : "false", GTA_MCP_LOG_CAPACITY);
    }
    return g_gtaMcpStatusJson;
}

extern "C" void GtaMcpTestReset(void) {
    memset(g_gtaMcpHits, 0, sizeof(g_gtaMcpHits));
    g_gtaMcpHitCount = 0;
    g_gtaMcpAssertionsPassed = 0;
    g_gtaMcpAssertionsFailed = 0;
    memset(g_gtaMcpLog, 0, sizeof(g_gtaMcpLog));
    g_gtaMcpLogLen = 0;
    g_gtaMcpLogTruncated = 0;
    memset(g_gtaMcpAssertLog, 0, sizeof(g_gtaMcpAssertLog));
    g_gtaMcpAssertLogLen = 0;
    g_gtaMcpAssertLogTruncated = 0;
}

extern "C" void GtaMcpUnload(void) {
    if (g_gtaMcpUnloadCallback) {
        GtaMcpUnloadCallback callback = g_gtaMcpUnloadCallback;
        g_gtaMcpUnloadCallback = nullptr;
        callback();
    }
}

#endif // GTA_MCP_TEST_IMPLEMENTED
#endif // GTA_MCP_TEST_IMPLEMENTATION
