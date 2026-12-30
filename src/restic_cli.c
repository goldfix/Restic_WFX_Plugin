#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "restic_cli.h"
#include "fsplugin.h"
#if defined(_DEBUG) && !defined(__SANITIZE_ADDRESS__)
#define _CRTDBG_MAP_ALLOC
#include <stdlib.h>
#include <crtdbg.h>
#else
#include <stdlib.h>
#endif
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "cJSON.h"

/* 100-nanosecond FILETIME ticks per minute (timezone offset conversion) */
#define FILETIME_TICKS_PER_MINUTE 600000000ULL
/* Maximum accepted WFX path length in UTF-16 units (Total Commander allows 1023) */
#define MAX_WFX_PATH 1024
/* Worst-case UTF-8 size of a MAX_WFX_PATH UTF-16 path, plus NUL */
#define MAX_UTF8_PATH (MAX_WFX_PATH * 3 + 1)
/* CreateProcessW command line limit in UTF-16 units */
#define MAX_CMDLINE_CHARS 32767
/* Poll interval for the cancellation callback while Restic is running */
#define CANCEL_POLL_MS 100
/*
 * Kernel-side buffer of the stdout pipe. The default (4 KB) makes restic.exe block on WriteFile
 * as soon as the reader is one scheduling quantum late; while streaming `restic ls --recursive`
 * that happens for every subfolder tree blob. 64 KB absorbs the bursts.
 */
#define STDOUT_PIPE_BYTES 65536
/* Idle wait before the pipes are polled again (short: Restic pauses only for a few hundred us) */
#define IDLE_WAIT_MS 1

/* ------------------------------------------------------------------------------------------ */
/* Small helpers                                                                              */
/* ------------------------------------------------------------------------------------------ */

static BOOL is_ascii_digit(char c) {
    return (c >= '0' && c <= '9');
}

static BOOL is_hex_string(const char* s) {
    if (!s || s[0] == '\0') return FALSE;
    for (; *s != '\0'; ++s) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F'))) {
            return FALSE;
        }
    }
    return TRUE;
}

/* Converts UTF-8 to UTF-16, truncating (never failing) when dst is too small */
static void utf8_to_wide_trunc(const char* src, WCHAR* dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = L'\0';
    if (!src) return;

    size_t len = strlen(src);
    if (len > cap - 1) {
        len = cap - 1;
        /* Never cut in the middle of a multi-byte sequence: step back to the first byte of the
           partial character, which then belongs entirely to the dropped tail. */
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) {
            --len;
        }
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, src, (int)len, dst, (int)(cap - 1));
    dst[n > 0 ? n : 0] = L'\0';
}

/* ------------------------------------------------------------------------------------------ */
/* Time, naming and path helpers                                                              */
/* ------------------------------------------------------------------------------------------ */

static int parse_fixed_digits(const char* s, size_t count) {
    int val = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!is_ascii_digit(s[i])) return -1;
        val = (val * 10) + (s[i] - '0');
    }
    return val;
}

BOOL restic_parse_iso8601_time(const char* iso_str, FILETIME* out_ft) {
    if (!iso_str || !out_ft) return FALSE;
    memset(out_ft, 0, sizeof(FILETIME));

    if (strlen(iso_str) < 19) return FALSE;
    if (iso_str[4] != '-' || iso_str[7] != '-' ||
        (iso_str[10] != 'T' && iso_str[10] != 't' && iso_str[10] != ' ') ||
        iso_str[13] != ':' || iso_str[16] != ':') {
        return FALSE;
    }

    int year   = parse_fixed_digits(iso_str + 0, 4);
    int month  = parse_fixed_digits(iso_str + 5, 2);
    int day    = parse_fixed_digits(iso_str + 8, 2);
    int hour   = parse_fixed_digits(iso_str + 11, 2);
    int minute = parse_fixed_digits(iso_str + 14, 2);
    int second = parse_fixed_digits(iso_str + 17, 2);

    if (year < 1601 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) {
        return FALSE;
    }

    SYSTEMTIME st;
    memset(&st, 0, sizeof(st));
    st.wYear   = (WORD)year;
    st.wMonth  = (WORD)month;
    st.wDay    = (WORD)day;
    st.wHour   = (WORD)hour;
    st.wMinute = (WORD)minute;
    st.wSecond = (WORD)(second == 60 ? 59 : second); /* Leap second -> last valid second */

    FILETIME ft;
    if (!SystemTimeToFileTime(&st, &ft)) { /* Also rejects e.g. February 30 */
        return FALSE;
    }

    /* Optional fractional seconds, kept up to 100 ns precision (7 digits) */
    const char* p = iso_str + 19;
    unsigned long long frac_ticks = 0;
    if (*p == '.') {
        ++p;
        unsigned long long multiplier = 1000000ULL;
        while (is_ascii_digit(*p)) {
            if (multiplier > 0) {
                frac_ticks += (unsigned long long)(*p - '0') * multiplier;
                multiplier /= 10ULL;
            }
            ++p;
        }
    }

    /* Optional timezone designator: 'Z', '+HH:MM', '-HH:MM', '+HHMM', '-HHMM', '+HH' */
    long long tz_offset_minutes = 0;
    if (*p == '+' || *p == '-') {
        int sign = (*p == '+') ? 1 : -1;
        ++p;
        int tz_h = parse_fixed_digits(p, 2);
        if (tz_h < 0 || tz_h > 23) return FALSE;
        p += 2;
        if (*p == ':') ++p;
        int tz_m = 0;
        if (is_ascii_digit(p[0]) && is_ascii_digit(p[1])) {
            tz_m = parse_fixed_digits(p, 2);
            if (tz_m < 0 || tz_m > 59) return FALSE;
        }
        tz_offset_minutes = (long long)sign * ((long long)tz_h * 60LL + (long long)tz_m);
    }

    ULARGE_INTEGER uli;
    uli.LowPart  = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    uli.QuadPart += frac_ticks;

    /* Local time with offset -> UTC: UTC = local - offset */
    if (tz_offset_minutes > 0) {
        unsigned long long delta = (unsigned long long)tz_offset_minutes * FILETIME_TICKS_PER_MINUTE;
        if (uli.QuadPart < delta) return FALSE; /* Would precede the FILETIME epoch */
        uli.QuadPart -= delta;
    } else if (tz_offset_minutes < 0) {
        uli.QuadPart += (unsigned long long)(-tz_offset_minutes) * FILETIME_TICKS_PER_MINUTE;
    }

    out_ft->dwLowDateTime  = uli.LowPart;
    out_ft->dwHighDateTime = uli.HighPart;
    return TRUE;
}

BOOL restic_format_snapshot_dirname(
    const char* iso_time,
    const char* snapshot_id,
    WCHAR* out_dirname,
    size_t out_capacity
) {
    if (!iso_time || !snapshot_id || !out_dirname || out_capacity == 0) {
        return FALSE;
    }
    out_dirname[0] = L'\0';

    FILETIME ignored;
    if (!restic_parse_iso8601_time(iso_time, &ignored) || !is_hex_string(snapshot_id)) {
        return FALSE;
    }

    char short_id[9] = {0};
    strncpy_s(short_id, sizeof(short_id), snapshot_id, 8);

    char formatted[64] = {0};
    int written = snprintf(
        formatted, sizeof(formatted), "%.4s-%.2s-%.2s_%.2s-%.2s-%.2s_[%s]",
        iso_time + 0, iso_time + 5, iso_time + 8,
        iso_time + 11, iso_time + 14, iso_time + 17, short_id
    );
    if (written <= 0 || (size_t)written >= sizeof(formatted)) {
        return FALSE;
    }

    return MultiByteToWideChar(CP_UTF8, 0, formatted, -1, out_dirname, (int)out_capacity) > 0;
}

BOOL restic_extract_snapshot_id(
    const WCHAR* snapshot_dirname,
    char* out_id,
    size_t out_capacity
) {
    if (!snapshot_dirname || !out_id || out_capacity < 2) {
        return FALSE;
    }
    out_id[0] = '\0';

    const WCHAR* open_bracket = wcsrchr(snapshot_dirname, L'[');
    if (!open_bracket) {
        return FALSE;
    }
    /* Only the folder name produced by restic_format_snapshot_dirname()
       ("YYYY-MM-DD_HH-MM-SS_[<hex>]") identifies a snapshot: a backup file such as
       "report_[deadbeef].txt" or "file[deadbeef]" must never be mistaken for one. */
    if (open_bracket > snapshot_dirname && open_bracket[-1] != L'_') {
        return FALSE;
    }
    const WCHAR* close_bracket = wcschr(open_bracket + 1, L']');
    if (!close_bracket || close_bracket == open_bracket + 1 || close_bracket[1] != L'\0') {
        return FALSE;
    }

    size_t len = (size_t)(close_bracket - (open_bracket + 1));
    if (len >= out_capacity) {
        return FALSE;
    }

    for (size_t i = 0; i < len; ++i) {
        WCHAR wc = open_bracket[1 + i];
        if (!((wc >= L'0' && wc <= L'9') ||
              (wc >= L'a' && wc <= L'f') ||
              (wc >= L'A' && wc <= L'F'))) {
            return FALSE;
        }
        out_id[i] = (char)wc;
    }
    out_id[len] = '\0';
    return TRUE;
}

/* U+FF3C FULLWIDTH REVERSE SOLIDUS in UTF-8, and the pair that marks a UNC volume display name */
#define UNC_DISPLAY_CHAR_UTF8 "\xEF\xBC\xBC"
#define UNC_DISPLAY_PAIR_UTF8 "\xEF\xBC\xBC\xEF\xBC\xBC"

BOOL restic_normalize_filter_path(
    const WCHAR* subpath_w,
    char* out_utf8,
    size_t out_capacity
) {
    if (!out_utf8 || out_capacity < 2) return FALSE;
    out_utf8[0] = '\0';

    if (!subpath_w || subpath_w[0] == L'\0') {
        strcpy_s(out_utf8, out_capacity, "/");
        return TRUE;
    }

    char raw_utf8[MAX_UTF8_PATH] = {0};
    if (WideCharToMultiByte(CP_UTF8, 0, subpath_w, -1, raw_utf8, (int)sizeof(raw_utf8), NULL, NULL) <= 0) {
        return FALSE;
    }

    size_t out_idx = 0;
    out_utf8[out_idx++] = '/';

    for (const char* p = raw_utf8; *p != '\0'; ) {
        /* First segment written with two full-width reverse solidus characters: it is the display
           name of a UNC volume (see node_to_find_data) and maps back to "\\host\share" */
        if (out_idx == 1 && strncmp(p, UNC_DISPLAY_PAIR_UTF8, 6) == 0) {
            while (*p != '\0' && *p != '\\' && *p != '/') {
                char c = *p;
                if (strncmp(p, UNC_DISPLAY_CHAR_UTF8, 3) == 0) {
                    c = '\\';
                    p += 3;
                } else {
                    ++p;
                }
                if (out_idx + 1 >= out_capacity) return FALSE;
                out_utf8[out_idx++] = c;
            }
            continue;
        }

        char c = (*p == '\\') ? '/' : *p;
        ++p;
        if (c == '/' && out_utf8[out_idx - 1] == '/') {
            continue; /* Collapse consecutive separators */
        }
        if (out_idx + 1 >= out_capacity) return FALSE;
        out_utf8[out_idx++] = c;
    }

    while (out_idx > 1 && out_utf8[out_idx - 1] == '/') {
        out_idx--;
    }
    out_utf8[out_idx] = '\0';
    return TRUE;
}

WCHAR* restic_quote_arg(const WCHAR* arg) {
    if (!arg) return NULL;

    /* Worst case: every character doubled (quotes/backslashes) plus 2 quotes and NUL */
    WCHAR* out = (WCHAR*)malloc((wcslen(arg) * 2 + 3) * sizeof(WCHAR));
    if (!out) return NULL;

    size_t o = 0;
    out[o++] = L'"';
    for (size_t i = 0;;) {
        size_t backslashes = 0;
        while (arg[i] == L'\\') {
            backslashes++;
            i++;
        }
        if (arg[i] == L'\0') { /* Backslashes before the closing quote must be doubled */
            for (size_t k = 0; k < backslashes * 2; ++k) out[o++] = L'\\';
            break;
        }
        if (arg[i] == L'"') { /* Backslashes before an embedded quote are doubled, quote escaped */
            for (size_t k = 0; k < backslashes * 2 + 1; ++k) out[o++] = L'\\';
        } else {
            for (size_t k = 0; k < backslashes; ++k) out[o++] = L'\\';
        }
        out[o++] = arg[i++];
    }
    out[o++] = L'"';
    out[o] = L'\0';
    return out;
}

/* ------------------------------------------------------------------------------------------ */
/* JSON / NDJSON parsing                                                                      */
/* ------------------------------------------------------------------------------------------ */

static BOOL append_find_data(
    WIN32_FIND_DATAW** items,
    size_t* count,
    size_t* capacity,
    const WIN32_FIND_DATAW* entry
) {
    if (*count >= *capacity) {
        size_t new_cap = (*capacity == 0) ? 16 : (*capacity * 2);
        WIN32_FIND_DATAW* new_buf = (WIN32_FIND_DATAW*)realloc(*items, new_cap * sizeof(WIN32_FIND_DATAW));
        if (!new_buf) return FALSE;
        *items = new_buf;
        *capacity = new_cap;
    }
    (*items)[(*count)++] = *entry;
    return TRUE;
}

ResticResult restic_parse_snapshots_json(
    const char* json_text,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count
) {
    if (!json_text || !out_items || !out_count) {
        return RESTIC_ERR_INVALID_ARG;
    }
    *out_items = NULL;
    *out_count = 0;

    cJSON* root = cJSON_Parse(json_text);
    if (!root) {
        return RESTIC_ERR_JSON_PARSE;
    }
    if (cJSON_IsNull(root)) { /* Older Restic versions print "null" for an empty repository */
        cJSON_Delete(root);
        return RESTIC_OK;
    }
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return RESTIC_ERR_JSON_PARSE;
    }

    size_t capacity = 0;
    cJSON* snap = NULL;
    cJSON_ArrayForEach(snap, root) {
        if (!cJSON_IsObject(snap)) continue;

        const cJSON* j_time     = cJSON_GetObjectItemCaseSensitive(snap, "time");
        const cJSON* j_short_id = cJSON_GetObjectItemCaseSensitive(snap, "short_id");
        const cJSON* j_id       = cJSON_GetObjectItemCaseSensitive(snap, "id");

        const char* time_str = cJSON_IsString(j_time) ? j_time->valuestring : NULL;
        const char* id_str   = NULL;
        if (cJSON_IsString(j_short_id) && j_short_id->valuestring[0] != '\0') {
            id_str = j_short_id->valuestring;
        } else if (cJSON_IsString(j_id) && j_id->valuestring[0] != '\0') {
            id_str = j_id->valuestring;
        }
        if (!time_str || !id_str) continue;

        WIN32_FIND_DATAW fd;
        memset(&fd, 0, sizeof(fd));
        FILETIME ft;
        if (!restic_format_snapshot_dirname(time_str, id_str, fd.cFileName, MAX_PATH) ||
            !restic_parse_iso8601_time(time_str, &ft)) {
            continue;
        }

        fd.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY;
        fd.ftLastWriteTime  = ft;
        fd.ftCreationTime   = ft;
        fd.ftLastAccessTime = ft;

        if (!append_find_data(out_items, out_count, &capacity, &fd)) {
            free(*out_items);
            *out_items = NULL;
            *out_count = 0;
            cJSON_Delete(root);
            return RESTIC_ERR_OUT_OF_MEMORY;
        }
    }

    cJSON_Delete(root);
    return RESTIC_OK;
}

/* Checks whether node_path is an immediate child of filter_path */
static BOOL is_direct_child_path(const char* node_path, const char* filter_path) {
    if (!node_path || !filter_path || node_path[0] != '/') return FALSE;

    if (strcmp(filter_path, "/") == 0) {
        return node_path[1] != '\0' && strchr(node_path + 1, '/') == NULL;
    }

    size_t filter_len = strlen(filter_path);
    if (strncmp(node_path, filter_path, filter_len) != 0) {
        return FALSE;
    }
    if (node_path[filter_len] != '/' || node_path[filter_len + 1] == '\0') {
        return FALSE; /* Either filter_path itself or a sibling sharing the same prefix */
    }
    return strchr(node_path + filter_len + 1, '/') == NULL;
}

/* Fills a WIN32_FIND_DATAW from one `restic ls --json` node object. Returns FALSE to skip it. */
static BOOL node_to_find_data(const cJSON* obj, BOOL at_root, WIN32_FIND_DATAW* fd) {
    const cJSON* j_name  = cJSON_GetObjectItemCaseSensitive(obj, "name");
    const cJSON* j_type  = cJSON_GetObjectItemCaseSensitive(obj, "type");
    const cJSON* j_size  = cJSON_GetObjectItemCaseSensitive(obj, "size");
    const cJSON* j_mtime = cJSON_GetObjectItemCaseSensitive(obj, "mtime");
    const cJSON* j_ctime = cJSON_GetObjectItemCaseSensitive(obj, "ctime");
    const cJSON* j_atime = cJSON_GetObjectItemCaseSensitive(obj, "atime");

    memset(fd, 0, sizeof(*fd));
    if (!cJSON_IsString(j_name) ||
        MultiByteToWideChar(CP_UTF8, 0, j_name->valuestring, -1, fd->cFileName, MAX_PATH) <= 0) {
        return FALSE;
    }
    /* Empty names and "."/".." would break Total Commander's navigation: never report them.
       A UNC volume ("\\host\share", the root node of a backup started from a network share) is
       the one name with separators that is legitimate: it is shown with full-width reverse
       solidus characters, which restic_normalize_filter_path() maps back. Any other name with a
       path separator (a Linux/macOS file can contain one) is skipped, because Total Commander
       would treat it as a directory boundary (and the recursive F5 copy would extract it outside
       the target directory). */
    if (at_root && fd->cFileName[0] == L'\\' && fd->cFileName[1] == L'\\') {
        for (WCHAR* c = fd->cFileName; *c != L'\0'; ++c) {
            if (*c == L'\\') *c = RESTIC_UNC_SEPARATOR_DISPLAY;
        }
    }
    if (fd->cFileName[0] == L'\0' || wcscmp(fd->cFileName, L".") == 0 ||
        wcscmp(fd->cFileName, L"..") == 0 || wcschr(fd->cFileName, L'\\') != NULL ||
        wcschr(fd->cFileName, L'/') != NULL) {
        return FALSE;
    }

    if (cJSON_IsString(j_type) && strcmp(j_type->valuestring, "dir") == 0) {
        fd->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY;
    } else { /* Files, symlinks, devices... (the WFX API wants links reported as plain files) */
        fd->dwFileAttributes = FILE_ATTRIBUTE_READONLY;
        if (cJSON_IsNumber(j_size) && j_size->valuedouble >= 0.0) {
            unsigned long long sz = (unsigned long long)j_size->valuedouble;
            fd->nFileSizeLow  = (DWORD)(sz & 0xFFFFFFFFULL);
            fd->nFileSizeHigh = (DWORD)(sz >> 32);
        }
    }

    FILETIME ft;
    FS_SET_TIME_UNKNOWN(fd->ftLastWriteTime);
    if (cJSON_IsString(j_mtime) && restic_parse_iso8601_time(j_mtime->valuestring, &ft)) {
        fd->ftLastWriteTime  = ft;
        fd->ftCreationTime   = ft;
        fd->ftLastAccessTime = ft;
    }
    if (cJSON_IsString(j_ctime) && restic_parse_iso8601_time(j_ctime->valuestring, &ft)) {
        fd->ftCreationTime = ft;
    }
    if (cJSON_IsString(j_atime) && restic_parse_iso8601_time(j_atime->valuestring, &ft)) {
        fd->ftLastAccessTime = ft;
    }
    return TRUE;
}

ResticResult restic_parse_ls_ndjson(
    const char* ndjson_text,
    const char* filter_path,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count
) {
    if (!ndjson_text || !filter_path || !out_items || !out_count) {
        return RESTIC_ERR_INVALID_ARG;
    }
    *out_items = NULL;
    *out_count = 0;

    ResticResult result = RESTIC_OK;
    size_t capacity = 0;
    size_t parsed_objects = 0;
    const BOOL at_root = (strcmp(filter_path, "/") == 0);
    BOOL self_found = FALSE; /* Restic emits the filtered directory node itself before its children */
    BOOL self_is_dir = FALSE;
    const char* line_start = ndjson_text;

    while (*line_start != '\0' && result == RESTIC_OK) {
        const char* line_end = strchr(line_start, '\n');
        size_t line_len = line_end ? (size_t)(line_end - line_start) : strlen(line_start);

        while (line_len > 0 && (line_start[line_len - 1] == '\r' || line_start[line_len - 1] == ' ' ||
                                line_start[line_len - 1] == '\t')) {
            line_len--;
        }
        while (line_len > 0 && (*line_start == ' ' || *line_start == '\t')) {
            line_start++;
            line_len--;
        }

        if (line_len > 0) {
            cJSON* obj = cJSON_ParseWithLength(line_start, line_len);
            if (!obj || !cJSON_IsObject(obj)) {
                result = RESTIC_ERR_JSON_PARSE;
            } else {
                parsed_objects++;
                const cJSON* j_msg  = cJSON_GetObjectItemCaseSensitive(obj, "message_type");
                const cJSON* j_path = cJSON_GetObjectItemCaseSensitive(obj, "path");

                if (cJSON_IsString(j_msg) && strcmp(j_msg->valuestring, "node") == 0 &&
                    cJSON_IsString(j_path)) {
                    const char* path = j_path->valuestring;
                    WIN32_FIND_DATAW fd;

                    if (strcmp(path, filter_path) == 0) {
                        const cJSON* j_type = cJSON_GetObjectItemCaseSensitive(obj, "type");
                        self_found = TRUE;
                        self_is_dir = cJSON_IsString(j_type) && strcmp(j_type->valuestring, "dir") == 0;
                    } else if (is_direct_child_path(path, filter_path) &&
                               node_to_find_data(obj, at_root, &fd)) {
                        if (!append_find_data(out_items, out_count, &capacity, &fd)) {
                            result = RESTIC_ERR_OUT_OF_MEMORY;
                        }
                    }
                }
            }
            cJSON_Delete(obj);
        }

        if (!line_end) break;
        line_start = line_end + 1;
    }

    if (result == RESTIC_OK && parsed_objects == 0 && ndjson_text[0] != '\0') {
        result = RESTIC_ERR_JSON_PARSE;
    }
    /* A missing (or non-directory) filter target yields an empty stream: report it explicitly */
    if (result == RESTIC_OK && strcmp(filter_path, "/") != 0 && (!self_found || !self_is_dir)) {
        result = RESTIC_ERR_PATH_NOT_FOUND;
    }
    if (result != RESTIC_OK) {
        free(*out_items);
        *out_items = NULL;
        *out_count = 0;
    }
    return result;
}

/* ------------------------------------------------------------------------------------------ */
/* Child process execution                                                                    */
/* ------------------------------------------------------------------------------------------ */

/* Growable NUL-terminated byte buffer used to capture the child's output streams */
typedef struct {
    char* data;
    size_t len;
    size_t cap;
} ByteBuf;

static BOOL bytebuf_append(ByteBuf* b, const char* src, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t new_cap = b->cap ? b->cap : 4096;
        while (b->len + n + 1 > new_cap) new_cap *= 2;
        char* p = (char*)realloc(b->data, new_cap);
        if (!p) return FALSE;
        b->data = p;
        b->cap  = new_cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return TRUE;
}

/* Moves every byte currently available in a pipe into buf. Sets *eof once the pipe is closed. */
static BOOL drain_pipe(HANDLE pipe, ByteBuf* buf, BOOL* eof) {
    char chunk[4096];
    while (!*eof) {
        DWORD avail = 0;
        DWORD got = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL)) {
            *eof = TRUE; /* ERROR_BROKEN_PIPE: writer closed */
            break;
        }
        if (avail == 0) break;
        if (!ReadFile(pipe, chunk, avail < sizeof(chunk) ? avail : (DWORD)sizeof(chunk), &got, NULL) ||
            got == 0) {
            *eof = TRUE;
            break;
        }
        if (!bytebuf_append(buf, chunk, got)) return FALSE;
    }
    return TRUE;
}

static BOOL starts_with_env_key(const WCHAR* entry, const WCHAR* prefix) {
    return _wcsnicmp(entry, prefix, wcslen(prefix)) == 0;
}

/* Inherited variables that would conflict with the credentials injected by the plugin */
static const WCHAR* const kStrippedEnvKeys[] = {
    L"RESTIC_REPOSITORY=", L"RESTIC_REPOSITORY_FILE=",
    L"RESTIC_PASSWORD=",   L"RESTIC_PASSWORD_FILE=",   L"RESTIC_PASSWORD_COMMAND="
};

/*
 * Builds a UTF-16 environment block: the parent environment (Go needs SystemRoot, APPDATA, TEMP...)
 * minus conflicting RESTIC_* credential variables, plus RESTIC_REPOSITORY and RESTIC_PASSWORD.
 * The caller must wipe the block with SecureZeroMemory before releasing it.
 */
static WCHAR* build_child_environment(const WCHAR* repo_target, const WCHAR* password, size_t* out_chars) {
    *out_chars = 0;
    LPWCH parent_env = GetEnvironmentStringsW();
    size_t parent_chars = 0;

    for (const WCHAR* p = parent_env; p && *p != L'\0'; p += wcslen(p) + 1) {
        parent_chars += wcslen(p) + 1;
    }

    size_t total_cap = parent_chars + wcslen(L"RESTIC_REPOSITORY=") + wcslen(repo_target) + 1 +
                       wcslen(L"RESTIC_PASSWORD=") + wcslen(password) + 1 + 1;
    WCHAR* block = (WCHAR*)calloc(total_cap, sizeof(WCHAR));
    if (!block) {
        if (parent_env) FreeEnvironmentStringsW(parent_env);
        return NULL;
    }

    size_t offset = 0;
    for (const WCHAR* p = parent_env; p && *p != L'\0'; p += wcslen(p) + 1) {
        BOOL stripped = FALSE;
        for (size_t i = 0; i < _countof(kStrippedEnvKeys); ++i) {
            if (starts_with_env_key(p, kStrippedEnvKeys[i])) {
                stripped = TRUE;
                break;
            }
        }
        if (!stripped) {
            size_t len = wcslen(p) + 1;
            wmemcpy(block + offset, p, len);
            offset += len;
        }
    }
    if (parent_env) FreeEnvironmentStringsW(parent_env);

    int n = swprintf_s(block + offset, total_cap - offset, L"RESTIC_REPOSITORY=%ls", repo_target);
    if (n < 0) goto fail;
    offset += (size_t)n + 1;
    n = swprintf_s(block + offset, total_cap - offset, L"RESTIC_PASSWORD=%ls", password);
    if (n < 0) goto fail;
    offset += (size_t)n + 1;

    block[offset++] = L'\0'; /* Block terminator */
    *out_chars = offset;
    return block;

fail:
    SecureZeroMemory(block, total_cap * sizeof(WCHAR));
    free(block);
    return NULL;
}

/*
 * Starts cmd_line hidden with stdin=NUL and stdout/stderr redirected to two anonymous pipes.
 * Only these three handles are inherited (PROC_THREAD_ATTRIBUTE_HANDLE_LIST): other threads of the
 * host process spawning children concurrently can therefore neither keep our pipes open nor leak
 * unrelated inheritable handles into Restic.
 */
static BOOL spawn_hidden(
    WCHAR* cmd_line,
    WCHAR* env_block,
    HANDLE* out_read,
    HANDLE* err_read,
    PROCESS_INFORMATION* pi
) {
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    HANDLE in_nul = INVALID_HANDLE_VALUE;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    BOOL attrs_ready = FALSE;
    BOOL ok = FALSE;

    if (!CreatePipe(&out_r, &out_w, &sa, STDOUT_PIPE_BYTES) ||
        !CreatePipe(&err_r, &err_w, &sa, 0)) {
        goto done;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    in_nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (in_nul == INVALID_HANDLE_VALUE) goto done;

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size); /* Fails by design: size query */
    attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) goto done;
    attrs_ready = TRUE;

    HANDLE inherit[3] = {in_nul, out_w, err_w};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                   sizeof(inherit), NULL, NULL)) {
        goto done;
    }

    STARTUPINFOEXW si;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb          = sizeof(si);
    si.StartupInfo.dwFlags     = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput   = in_nul;
    si.StartupInfo.hStdOutput  = out_w;
    si.StartupInfo.hStdError   = err_w;
    si.lpAttributeList         = attrs;

    memset(pi, 0, sizeof(*pi));
    ok = CreateProcessW(NULL, cmd_line, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                        env_block, NULL, &si.StartupInfo, pi);

done:
    if (attrs_ready) DeleteProcThreadAttributeList(attrs);
    free(attrs);
    /* Child-side ends must be closed in the parent so EOF is observable */
    if (out_w) CloseHandle(out_w);
    if (err_w) CloseHandle(err_w);
    if (in_nul != INVALID_HANDLE_VALUE) CloseHandle(in_nul);
    if (ok) {
        *out_read = out_r;
        *err_read = err_r;
    } else {
        if (out_r) CloseHandle(out_r);
        if (err_r) CloseHandle(err_r);
    }
    return ok;
}

/*
 * Reads both pipes until the child exits (no deadlock if one stream fills up), honouring the
 * optional timeout and cancellation callback. The child is NOT terminated here.
 */
static ResticResult collect_output(
    HANDLE process,
    HANDLE out_pipe,
    HANDLE err_pipe,
    const ResticExecOptions* options,
    ByteBuf* out,
    ByteBuf* err
) {
    ULONGLONG last_activity = GetTickCount64();
    ULONGLONG last_poll     = last_activity;
    BOOL out_eof = FALSE, err_eof = FALSE;

    for (;;) {
        const size_t before = out->len + err->len;
        if (!drain_pipe(out_pipe, out, &out_eof) || !drain_pipe(err_pipe, err, &err_eof)) {
            return RESTIC_ERR_OUT_OF_MEMORY;
        }
        if (out->len + err->len != before) {
            last_activity = GetTickCount64(); /* The inactivity timeout only counts silence */
        } else if (WaitForSingleObject(process, IDLE_WAIT_MS) == WAIT_OBJECT_0) {
            /* Only sleep when idle; wake immediately when the child exits */
            if (!drain_pipe(out_pipe, out, &out_eof) || !drain_pipe(err_pipe, err, &err_eof)) {
                return RESTIC_ERR_OUT_OF_MEMORY;
            }
            return RESTIC_OK;
        }

        if (options) {
            ULONGLONG now = GetTickCount64();
            if (options->timeout_ms != 0 && now - last_activity >= options->timeout_ms) {
                return RESTIC_ERR_TIMEOUT;
            }
            if (options->cancel_proc && now - last_poll >= CANCEL_POLL_MS) {
                last_poll = now;
                if (options->cancel_proc(options->cancel_ctx)) return RESTIC_ERR_CANCELLED;
            }
        }
    }
}

/* Copies the "message" field of the first JSON line found in text. Returns TRUE if found. */
static BOOL find_json_message(const char* text, WCHAR* dst, size_t cap) {
    for (const char* line = text; line && *line != '\0';) {
        const char* next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) : strlen(line);
        if (len > 0 && *line == '{') {
            cJSON* obj = cJSON_ParseWithLength(line, len);
            if (obj) {
                const cJSON* j_msg = cJSON_GetObjectItemCaseSensitive(obj, "message");
                if (j_msg != NULL && cJSON_IsString(j_msg) && j_msg->valuestring != NULL &&
                    j_msg->valuestring[0] != '\0') {
                    utf8_to_wide_trunc(j_msg->valuestring, dst, cap);
                    cJSON_Delete(obj);
                    return TRUE;
                }
                cJSON_Delete(obj);
            }
        }
        line = next ? next + 1 : NULL;
    }
    return FALSE;
}

/* Builds a human-readable failure reason from Restic's streams (JSON message preferred) */
static void build_error_message(const ByteBuf* out, const ByteBuf* err, WCHAR* dst, size_t cap) {
    if (find_json_message(err->data, dst, cap) || find_json_message(out->data, dst, cap)) return;
    utf8_to_wide_trunc(err->len > 0 ? err->data : out->data, dst, cap);
    for (size_t n = wcslen(dst); n > 0 && (dst[n - 1] == L'\r' || dst[n - 1] == L'\n'); --n) {
        dst[n - 1] = L'\0';
    }
}

/* Validates the arguments, builds the command line and the credential environment, and starts
 * restic.exe with its stdout/stderr redirected to two pipes. Caller closes pi->hThread. */
static ResticResult spawn_restic_command(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const WCHAR* args,
    PROCESS_INFORMATION* pi,
    HANDLE* out_pipe,
    HANDLE* err_pipe
) {
    /* A bare file name would make CreateProcess search the current directory: refuse it */
    if (restic_exe[0] == L'\0' || wcspbrk(restic_exe, L"\\/:") == NULL) {
        return RESTIC_ERR_SPAWN_FAILED;
    }

    size_t cmd_chars = wcslen(restic_exe) + wcslen(args) + 4; /* quotes, space, NUL */
    if (cmd_chars > MAX_CMDLINE_CHARS) {
        return RESTIC_ERR_INVALID_ARG;
    }
    WCHAR* cmd_line = (WCHAR*)malloc(cmd_chars * sizeof(WCHAR));
    if (!cmd_line) {
        return RESTIC_ERR_OUT_OF_MEMORY;
    }
    swprintf_s(cmd_line, cmd_chars, L"\"%ls\" %ls", restic_exe, args);

    size_t env_chars = 0;
    WCHAR* env_block = build_child_environment(repo_target, password, &env_chars);
    if (!env_block) {
        free(cmd_line);
        return RESTIC_ERR_OUT_OF_MEMORY;
    }

    BOOL spawned = spawn_hidden(cmd_line, env_block, out_pipe, err_pipe, pi);

    /* Credentials must not outlive the CreateProcess call in this process' memory */
    SecureZeroMemory(env_block, env_chars * sizeof(WCHAR));
    free(env_block);
    free(cmd_line);
    return spawned ? RESTIC_OK : RESTIC_ERR_SPAWN_FAILED;
}

/* Maps a non-zero Restic exit code to a ResticResult and fills the human-readable reason */
static ResticResult classify_exit_code(
    DWORD exit_code,
    const ByteBuf* out,
    const ByteBuf* err,
    WCHAR* msg,
    size_t msg_capacity
) {
    if (msg && msg_capacity > 0) {
        build_error_message(out, err, msg, msg_capacity);
    }
    switch (exit_code) {
        case 10: return RESTIC_ERR_REPO_NOT_FOUND;
        case 11: return RESTIC_ERR_REPO_LOCKED;
        case 12: return RESTIC_ERR_WRONG_PASSWORD;
        default: return RESTIC_ERR_CLI_FAILED;
    }
}

ResticResult restic_exec_command(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const WCHAR* args,
    const ResticExecOptions* options,
    ResticCommandOutput* out_result
) {
    if (!restic_exe || !repo_target || !password || !args || !out_result) {
        return RESTIC_ERR_INVALID_ARG;
    }
    memset(out_result, 0, sizeof(ResticCommandOutput));

    HANDLE out_pipe = NULL, err_pipe = NULL;
    PROCESS_INFORMATION pi;
    ResticResult result =
        spawn_restic_command(restic_exe, repo_target, password, args, &pi, &out_pipe, &err_pipe);
    if (result != RESTIC_OK) return result;
    CloseHandle(pi.hThread);

    ByteBuf out = {0}, err = {0};
    result = RESTIC_ERR_OUT_OF_MEMORY;
    if (bytebuf_append(&out, "", 0) && bytebuf_append(&err, "", 0)) {
        result = collect_output(pi.hProcess, out_pipe, err_pipe, options, &out, &err);
    }

    if (result == RESTIC_OK) {
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        out_result->exit_code = exit_code;
        if (exit_code != 0) {
            result = classify_exit_code(exit_code, &out, &err, out_result->error_message,
                                        _countof(out_result->error_message));
        }
    } else {
        TerminateProcess(pi.hProcess, 1); /* Timeout, cancellation or memory failure */
        WaitForSingleObject(pi.hProcess, 5000);
    }

    CloseHandle(out_pipe);
    CloseHandle(err_pipe);
    CloseHandle(pi.hProcess);

    out_result->output       = out.data;
    out_result->length       = out.len;
    out_result->error_output = err.data;
    out_result->error_length = err.len;
    return result;
}

void restic_free_command_output(ResticCommandOutput* result) {
    if (!result) return;
    free(result->output);
    free(result->error_output);
    memset(result, 0, sizeof(ResticCommandOutput));
}

/* ------------------------------------------------------------------------------------------ */
/* Streaming line-by-line execution                                                            */
/* ------------------------------------------------------------------------------------------ */

/* Accumulates stdout bytes and forwards complete lines to a ResticLineProc */
typedef struct {
    ByteBuf pending;
    size_t start; /* First byte of pending[] not forwarded yet */
    ResticLineProc proc;
    void* user_data;
} LineStream;

/*
 * Forwards the line pending[start..line_end) without its terminator (a trailing CR is dropped as
 * well) and continues with the next line at `next_start`. RESTIC_ERR_CANCELLED on callback stop.
 */
static ResticResult line_stream_emit(LineStream* stream, size_t line_end, size_t next_start) {
    size_t length = line_end - stream->start;
    while (length > 0 && stream->pending.data[stream->start + length - 1] == '\r') {
        --length;
    }
    if (!stream->proc(stream->pending.data + stream->start, length, stream->user_data)) {
        return RESTIC_ERR_CANCELLED;
    }
    stream->start = next_start;
    return RESTIC_OK;
}

/* Appends freshly read bytes and forwards every line that is now complete */
static ResticResult line_stream_feed(LineStream* stream, const char* data, size_t length) {
    if (!bytebuf_append(&stream->pending, data, length)) {
        return RESTIC_ERR_OUT_OF_MEMORY;
    }

    for (;;) {
        const char* begin = stream->pending.data + stream->start;
        const char* newline = (const char*)memchr(begin, '\n', stream->pending.len - stream->start);
        if (newline == NULL) break;
        const size_t line_end = (size_t)(newline - stream->pending.data);
        ResticResult res      = line_stream_emit(stream, line_end, line_end + 1);
        if (res != RESTIC_OK) return res;
    }

    /* Drop the consumed prefix so the pending buffer never grows with the stream length */
    if (stream->start > 0) {
        size_t remaining = stream->pending.len - stream->start;
        if (remaining > 0) {
            memmove(stream->pending.data, stream->pending.data + stream->start, remaining);
        }
        stream->pending.len = remaining;
        stream->pending.data[remaining] = '\0';
        stream->start = 0;
    }
    return RESTIC_OK;
}

/*
 * Reads everything currently available from the child's stdout, forwarding complete lines.
 * `*out_read_any` is set when ReadFile returned at least one byte: the pending buffer shrinks back
 * to its residual line after every batch, so its length cannot be used to detect progress.
 */
static ResticResult line_stream_drain(HANDLE pipe, LineStream* stream, BOOL* eof,
                                      BOOL* out_read_any) {
    char chunk[4096];
    while (!*eof) {
        DWORD avail = 0;
        DWORD got = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL)) {
            *eof = TRUE;
            break;
        }
        if (avail == 0) break;
        if (!ReadFile(pipe, chunk, avail < sizeof(chunk) ? avail : (DWORD)sizeof(chunk), &got, NULL) ||
            got == 0) {
            *eof = TRUE;
            break;
        }
        *out_read_any     = TRUE;
        ResticResult res = line_stream_feed(stream, chunk, got);
        if (res != RESTIC_OK) return res;
    }
    return RESTIC_OK;
}

/* Reads both pipes until the child exits, forwarding stdout lines and collecting stderr */
static ResticResult collect_stream_lines(
    HANDLE process,
    HANDLE out_pipe,
    HANDLE err_pipe,
    const ResticExecOptions* options,
    LineStream* stream,
    ByteBuf* err
) {
    ULONGLONG last_activity = GetTickCount64();
    ULONGLONG last_poll     = last_activity;
    BOOL out_eof = FALSE, err_eof = FALSE;

    for (;;) {
        BOOL read_any   = FALSE;
        BOOL progressed = FALSE;

        ResticResult res = line_stream_drain(out_pipe, stream, &out_eof, &read_any);
        if (res != RESTIC_OK) return res;
        if (read_any) progressed = TRUE;

        size_t before_err = err->len;
        if (!drain_pipe(err_pipe, err, &err_eof)) return RESTIC_ERR_OUT_OF_MEMORY;
        if (err->len != before_err) progressed = TRUE;

        if (progressed) {
            last_activity = GetTickCount64(); /* The inactivity timeout only counts silence */
        } else if (WaitForSingleObject(process, IDLE_WAIT_MS) == WAIT_OBJECT_0) {
            res = line_stream_drain(out_pipe, stream, &out_eof, &read_any);
            if (res != RESTIC_OK) return res;
            if (!drain_pipe(err_pipe, err, &err_eof)) return RESTIC_ERR_OUT_OF_MEMORY;
            return RESTIC_OK;
        }

        if (options) {
            ULONGLONG now = GetTickCount64();
            if (options->timeout_ms != 0 && now - last_activity >= options->timeout_ms) {
                return RESTIC_ERR_TIMEOUT;
            }
            if (options->cancel_proc && now - last_poll >= CANCEL_POLL_MS) {
                last_poll = now;
                if (options->cancel_proc(options->cancel_ctx)) return RESTIC_ERR_CANCELLED;
            }
        }
    }
}

ResticResult restic_exec_lines(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const WCHAR* args,
    const ResticExecOptions* options,
    ResticLineProc line_proc,
    void* user_data,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!restic_exe || !repo_target || !password || !args || !line_proc) {
        return RESTIC_ERR_INVALID_ARG;
    }

    HANDLE out_pipe = NULL, err_pipe = NULL;
    PROCESS_INFORMATION pi;
    ResticResult result =
        spawn_restic_command(restic_exe, repo_target, password, args, &pi, &out_pipe, &err_pipe);
    if (result != RESTIC_OK) return result;
    CloseHandle(pi.hThread);

    LineStream stream;
    memset(&stream, 0, sizeof(stream));
    stream.proc      = line_proc;
    stream.user_data = user_data;

    ByteBuf err = {0};
    result      = RESTIC_ERR_OUT_OF_MEMORY;
    if (bytebuf_append(&stream.pending, "", 0) && bytebuf_append(&err, "", 0)) {
        result = collect_stream_lines(pi.hProcess, out_pipe, err_pipe, options, &stream, &err);
        /* A last line without terminator still belongs to the output */
        if (result == RESTIC_OK && stream.pending.len > stream.start) {
            result = line_stream_emit(&stream, stream.pending.len, stream.pending.len);
        }
    }

    if (result == RESTIC_OK) {
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        if (exit_code != 0) {
            ByteBuf empty_out = {0};
            result = classify_exit_code(exit_code, &empty_out, &err, out_error_msg, err_capacity);
        }
    } else {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        /* An abnormal end must not be reported as "no output": keep the reason if there is one */
        if (out_error_msg && err_capacity > 0 && result != RESTIC_ERR_CANCELLED) {
            build_error_message(&stream.pending, &err, out_error_msg, err_capacity);
        }
    }

    free(stream.pending.data);
    free(err.data);
    CloseHandle(out_pipe);
    CloseHandle(err_pipe);
    CloseHandle(pi.hProcess);
    return result;
}

/* ------------------------------------------------------------------------------------------ */
/* High-level helpers                                                                         */
/* ------------------------------------------------------------------------------------------ */

/* Runs a Restic command; on failure copies the reason into out_error_msg and frees the output */
static ResticResult run_and_check(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const WCHAR* args,
    const ResticExecOptions* options,
    ResticCommandOutput* cmd_out,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    ResticResult res = restic_exec_command(restic_exe, repo_target, password, args, options, cmd_out);
    if (res != RESTIC_OK) {
        if (out_error_msg && err_capacity > 0) {
            wcsncpy_s(out_error_msg, err_capacity, cmd_out->error_message, _TRUNCATE);
        }
        restic_free_command_output(cmd_out);
    }
    return res;
}

ResticResult restic_fetch_snapshots_json(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const ResticExecOptions* options,
    char** out_json,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (out_json == NULL) {
        return RESTIC_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    if (!restic_exe || !repo_target || !password) {
        return RESTIC_ERR_INVALID_ARG;
    }

    ResticCommandOutput cmd_out;
    ResticResult res = run_and_check(restic_exe, repo_target, password, L"snapshots --json --no-lock",
                                     options, &cmd_out, out_error_msg, err_capacity);
    if (res != RESTIC_OK) return res;

    /* Transfer the ownership of the stdout buffer to the caller */
    *out_json        = cmd_out.output;
    cmd_out.output   = NULL;
    cmd_out.length   = 0;
    restic_free_command_output(&cmd_out);
    return RESTIC_OK;
}

ResticResult restic_list_snapshots(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const ResticExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_items == NULL || out_count == NULL) {
        return RESTIC_ERR_INVALID_ARG;
    }
    *out_items = NULL;
    *out_count = 0;

    char* json  = NULL;
    ResticResult res =
        restic_fetch_snapshots_json(restic_exe, repo_target, password, options, &json, out_error_msg,
                                    err_capacity);
    if (res != RESTIC_OK) return res;

    res = restic_parse_snapshots_json(json, out_items, out_count);
    free(json);
    return res;
}

/*
 * Extracts the UNC volume ("\\host\share") of a snapshot source path. Device paths such as
 * "\\?\C:\..." or "\\.\..." are not network volumes and are refused.
 */
static BOOL unc_volume_of_path(const char* path, char* out, size_t capacity) {
    if (path == NULL || path[0] != '\\' || path[1] != '\\') return FALSE;

    const char* host      = path + 2;
    const char* host_end  = strchr(host, '\\');
    if (host_end == NULL || host_end == host || *host == '?' || *host == '.') return FALSE;

    const char* share     = host_end + 1;
    const char* share_end = strchr(share, '\\');
    size_t share_len      = (share_end != NULL) ? (size_t)(share_end - share) : strlen(share);
    if (share_len == 0) return FALSE;

    size_t volume_len = (size_t)(share + share_len - path);
    if (volume_len + 1 > capacity) return FALSE;
    memcpy(out, path, volume_len);
    out[volume_len] = '\0';
    return TRUE;
}

ResticResult restic_add_unc_volumes(
    const char* snapshots_json,
    WIN32_FIND_DATAW** items,
    size_t* count
) {
    if (!snapshots_json || !items || !count) return RESTIC_ERR_INVALID_ARG;

    cJSON* root = cJSON_Parse(snapshots_json);
    if (!root) return RESTIC_ERR_JSON_PARSE;
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return RESTIC_ERR_JSON_PARSE;
    }

    ResticResult result = RESTIC_OK;
    const cJSON* snapshot = NULL;
    cJSON_ArrayForEach(snapshot, root) {
        const cJSON* paths = cJSON_GetObjectItemCaseSensitive(snapshot, "paths");
        const cJSON* path  = NULL;
        cJSON_ArrayForEach(path, paths) {
            char volume[MAX_PATH * 3] = {0};
            WIN32_FIND_DATAW fd;
            if (!cJSON_IsString(path) || !unc_volume_of_path(path->valuestring, volume, sizeof(volume))) {
                continue;
            }

            memset(&fd, 0, sizeof(fd));
            if (MultiByteToWideChar(CP_UTF8, 0, volume, -1, fd.cFileName, MAX_PATH) <= 0) continue;
            for (WCHAR* c = fd.cFileName; *c != L'\0'; ++c) {
                if (*c == L'\\') *c = RESTIC_UNC_SEPARATOR_DISPLAY;
            }

            BOOL known = FALSE;
            for (size_t i = 0; i < *count && !known; ++i) {
                known = (_wcsicmp((*items)[i].cFileName, fd.cFileName) == 0);
            }
            if (known) continue;

            fd.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY;
            FS_SET_TIME_UNKNOWN(fd.ftLastWriteTime);
            WIN32_FIND_DATAW* grown =
                (WIN32_FIND_DATAW*)realloc(*items, (*count + 1) * sizeof(WIN32_FIND_DATAW));
            if (!grown) {
                result = RESTIC_ERR_OUT_OF_MEMORY;
                break;
            }
            *items = grown;
            (*items)[(*count)++] = fd;
        }
        if (result != RESTIC_OK) break;
    }

    cJSON_Delete(root);
    return result;
}

ResticResult restic_list_directory(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const char* snapshot_id,
    const WCHAR* subpath_w,
    const ResticExecOptions* options,
    WIN32_FIND_DATAW** out_items,
    size_t* out_count,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    /* The snapshot ID goes on the command line unquoted: only hexadecimal IDs are accepted */
    if (!restic_exe || !repo_target || !password || !out_items || !out_count ||
        !is_hex_string(snapshot_id) || strlen(snapshot_id) > 64) {
        return RESTIC_ERR_INVALID_ARG;
    }

    char filter_utf8[MAX_UTF8_PATH] = {0};
    /* Total Commander limits a plugin path to 1023 characters, so the UTF-16 form of the UTF-8
       filter never needs more than MAX_WFX_PATH + 1 units (the UTF-8 buffer is the larger one) */
    WCHAR filter_w[MAX_WFX_PATH + 1] = {0};
    WCHAR snap_w[65] = {0};
    if (!restic_normalize_filter_path(subpath_w, filter_utf8, sizeof(filter_utf8)) ||
        MultiByteToWideChar(CP_UTF8, 0, filter_utf8, -1, filter_w, (int)_countof(filter_w)) <= 0) {
        return RESTIC_ERR_INVALID_ARG;
    }
    MultiByteToWideChar(CP_UTF8, 0, snapshot_id, -1, snap_w, (int)_countof(snap_w));

    WCHAR* quoted_filter = restic_quote_arg(filter_w);
    if (!quoted_filter) return RESTIC_ERR_OUT_OF_MEMORY;

    size_t args_chars = wcslen(L"ls --json --no-lock  ") + wcslen(snap_w) + wcslen(quoted_filter) + 1;
    WCHAR* args = (WCHAR*)malloc(args_chars * sizeof(WCHAR));
    if (!args) {
        free(quoted_filter);
        return RESTIC_ERR_OUT_OF_MEMORY;
    }
    swprintf_s(args, args_chars, L"ls --json --no-lock %ls %ls", snap_w, quoted_filter);
    free(quoted_filter);

    ResticCommandOutput cmd_out;
    ResticResult res = run_and_check(restic_exe, repo_target, password, args, options, &cmd_out,
                                     out_error_msg, err_capacity);
    free(args);
    if (res != RESTIC_OK) return res;

    res = restic_parse_ls_ndjson(cmd_out.output, filter_utf8, out_items, out_count);
    restic_free_command_output(&cmd_out);
    if (res != RESTIC_OK || strcmp(filter_utf8, "/") != 0) return res;

    /*
     * Restic quirk: `restic ls <snapshot> /` prints nothing for a snapshot whose root node is a
     * UNC volume (the Windows path functions of restic read "/\\host\share" as a volume of its
     * own), although the volume itself and everything below it can be listed and dumped. The
     * volumes are therefore taken from the snapshot's source paths. Best effort: a failure here
     * leaves the listing exactly as restic printed it.
     */
    WCHAR snapshots_args[160] = {0};
    swprintf_s(snapshots_args, _countof(snapshots_args), L"snapshots --json --no-lock %ls", snap_w);
    ResticCommandOutput snapshots_out;
    ResticResult snapshots_res =
        run_and_check(restic_exe, repo_target, password, snapshots_args, options, &snapshots_out, NULL, 0);
    if (snapshots_res == RESTIC_ERR_CANCELLED) {
        free(*out_items);
        *out_items = NULL;
        *out_count = 0;
        return snapshots_res;
    }
    if (snapshots_res == RESTIC_OK) {
        restic_add_unc_volumes(snapshots_out.output, out_items, out_count);
        restic_free_command_output(&snapshots_out);
    }
    return RESTIC_OK;
}

#define DUMP_CHUNK_BYTES (64u * 1024u)

/* State of one streaming extraction: data goes to a temporary file that replaces the target on success */
typedef struct {
    const WCHAR* final_path;
    WCHAR* part_path;        /* Heap copy: <target dir>\~rp<thread id>.tmp (short, to stay below MAX_PATH) */
    BOOL overwrite;
    HANDLE hLocal;           /* Handle of the temporary file (INVALID_HANDLE_VALUE until the first byte) */
    BOOL part_created;       /* TRUE while the temporary file exists on disk and must be cleaned up */
    ULONGLONG written;       /* Cumulative payload bytes written */
    ULONGLONG last_poll;     /* Tick of the last progress/cancel callback */
    ULONGLONG last_activity; /* Tick of the last byte received from Restic (inactivity timeout) */
    BOOL first_reported;     /* TRUE once the first payload chunk was reported to the progress callback */
    ResticDumpProgressProc progress_proc;
    void* progress_ctx;
    char* chunk;
} DumpState;

static BOOL is_unknown_time(const FILETIME* ft) {
    return ft->dwHighDateTime == 0xFFFFFFFF && ft->dwLowDateTime == 0xFFFFFFFE;
}

/* Builds "<dir of final_path>\~rp<tid>.tmp" on the heap. Returns NULL on failure. */
static WCHAR* make_partial_path(const WCHAR* final_path) {
    size_t len     = wcslen(final_path);
    size_t dir_len = 0;
    for (size_t i = 0; i < len; ++i) {
        if (final_path[i] == L'\\' || final_path[i] == L'/') dir_len = i + 1;
    }
    size_t cap  = dir_len + 32;
    WCHAR* part = (WCHAR*)malloc(cap * sizeof(WCHAR));
    if (!part) return NULL;
    wmemcpy(part, final_path, dir_len);
    swprintf_s(part + dir_len, cap - dir_len, L"~rp%lx.tmp", GetCurrentThreadId());
    return part;
}

/* Returns the open temporary file, creating it on first use. INVALID_HANDLE_VALUE on failure. */
static HANDLE dump_get_partial(DumpState* st) {
    if (st->hLocal != INVALID_HANDLE_VALUE) return st->hLocal;
    HANDLE h = CreateFileW(
        st->part_path,
        GENERIC_WRITE,
        FILE_SHARE_READ,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    st->hLocal       = h;
    st->part_created = TRUE;
    return h;
}

/*
 * Moves every byte available on Restic's stdout into the temporary file (opened lazily on the first
 * byte). The progress callback runs at most every CANCEL_POLL_MS so multi-GB transfers do not flood
 * Total Commander with UI updates.
 */
static ResticResult dump_drain_stdout(HANDLE out_pipe, DumpState* st, BOOL* out_eof) {
    while (!*out_eof) {
        DWORD avail = 0, got = 0;
        if (!PeekNamedPipe(out_pipe, NULL, 0, NULL, &avail, NULL)) {
            *out_eof = TRUE;
            break;
        }
        if (avail == 0) break;
        if (!ReadFile(
                out_pipe,
                st->chunk,
                avail < DUMP_CHUNK_BYTES ? avail : DUMP_CHUNK_BYTES,
                &got,
                NULL
            ) ||
            got == 0) {
            *out_eof = TRUE;
            break;
        }
        ULONGLONG now    = GetTickCount64();
        st->last_activity = now;
        HANDLE hf = dump_get_partial(st);
        if (hf == INVALID_HANDLE_VALUE) {
            return RESTIC_ERR_LOCAL_WRITE;
        }
        DWORD written = 0;
        if (!WriteFile(hf, st->chunk, got, &written, NULL) || written != got) {
            return RESTIC_ERR_LOCAL_WRITE;
        }
        st->written += written;
        if (st->progress_proc && (!st->first_reported || now - st->last_poll >= CANCEL_POLL_MS)) {
            st->first_reported = TRUE;
            st->last_poll = now;
            if (st->progress_proc(st->written, st->progress_ctx)) return RESTIC_ERR_CANCELLED;
        }
    }
    return RESTIC_OK;
}

/* Finalizes a successful transfer: applies the mtime and moves the temporary file over the target */
static ResticResult dump_commit(DumpState* st, const FILETIME* mtime) {
    HANDLE hf = dump_get_partial(st); /* Zero-byte file: nothing was streamed, create it now */
    if (hf == INVALID_HANDLE_VALUE) {
        return RESTIC_ERR_LOCAL_WRITE;
    }
    if (mtime != NULL && !is_unknown_time(mtime)) {
        SetFileTime(hf, NULL, NULL, mtime);
    }
    CloseHandle(hf);
    st->hLocal = INVALID_HANDLE_VALUE;

    DWORD flags = 0;
    if (st->overwrite) {
        DWORD attr = GetFileAttributesW(st->final_path);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY) != 0 &&
            (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            SetFileAttributesW(st->final_path, attr & ~FILE_ATTRIBUTE_READONLY);
        }
        flags = MOVEFILE_REPLACE_EXISTING;
    }
    if (!MoveFileExW(st->part_path, st->final_path, flags)) {
        return RESTIC_ERR_LOCAL_WRITE;
    }
    st->part_created = FALSE;
    return RESTIC_OK;
}

ResticResult restic_dump_file(
    const WCHAR* restic_exe,
    const WCHAR* repo_target,
    const WCHAR* password,
    const char* snapshot_id,
    const WCHAR* subpath_w,
    const WCHAR* local_dest_path,
    BOOL overwrite,
    const FILETIME* mtime,
    DWORD timeout_ms,
    ResticDumpProgressProc progress_proc,
    void* progress_ctx,
    WCHAR* out_error_msg,
    size_t err_capacity
) {
    if (out_error_msg && err_capacity > 0) out_error_msg[0] = L'\0';
    if (!restic_exe || !repo_target || !password || !snapshot_id || !subpath_w ||
        !local_dest_path || local_dest_path[0] == L'\0' || !is_hex_string(snapshot_id) ||
        strlen(snapshot_id) > 64) {
        return RESTIC_ERR_INVALID_ARG;
    }
    if (restic_exe[0] == L'\0' || wcspbrk(restic_exe, L"\\/:") == NULL) {
        return RESTIC_ERR_SPAWN_FAILED;
    }

    /* Fail fast, before contacting the repository, when the target cannot be replaced */
    DWORD existing = GetFileAttributesW(local_dest_path);
    if (existing != INVALID_FILE_ATTRIBUTES &&
        ((existing & FILE_ATTRIBUTE_DIRECTORY) != 0 || !overwrite)) {
        return RESTIC_ERR_LOCAL_WRITE;
    }

    char filter_utf8[MAX_UTF8_PATH] = {0};
    WCHAR filter_w[MAX_WFX_PATH + 1] = {0}; /* See restic_list_directory() for the sizing rule */
    WCHAR snap_w[65]                = {0};
    if (!restic_normalize_filter_path(subpath_w, filter_utf8, sizeof(filter_utf8)) ||
        strcmp(filter_utf8, "/") == 0 ||
        MultiByteToWideChar(CP_UTF8, 0, filter_utf8, -1, filter_w, (int)_countof(filter_w)) <= 0) {
        return RESTIC_ERR_INVALID_ARG;
    }
    MultiByteToWideChar(CP_UTF8, 0, snapshot_id, -1, snap_w, (int)_countof(snap_w));

    WCHAR* quoted_filter = restic_quote_arg(filter_w);
    if (!quoted_filter) return RESTIC_ERR_OUT_OF_MEMORY;

    size_t cmd_chars = wcslen(restic_exe) + wcslen(L"\"\" dump --no-lock  ") + wcslen(snap_w) +
                       wcslen(quoted_filter) + 4;
    if (cmd_chars > MAX_CMDLINE_CHARS) {
        free(quoted_filter);
        return RESTIC_ERR_INVALID_ARG;
    }
    WCHAR* cmd_line = (WCHAR*)malloc(cmd_chars * sizeof(WCHAR));
    if (!cmd_line) {
        free(quoted_filter);
        return RESTIC_ERR_OUT_OF_MEMORY;
    }
    swprintf_s(cmd_line, cmd_chars, L"\"%ls\" dump --no-lock %ls %ls", restic_exe, snap_w, quoted_filter);
    free(quoted_filter);

    DumpState st;
    memset(&st, 0, sizeof(st));
    st.final_path    = local_dest_path;
    st.overwrite     = overwrite;
    st.hLocal        = INVALID_HANDLE_VALUE;
    st.progress_proc = progress_proc;
    st.progress_ctx  = progress_ctx;
    st.part_path     = make_partial_path(local_dest_path);
    st.chunk         = (char*)malloc(DUMP_CHUNK_BYTES);

    size_t env_chars = 0;
    WCHAR* env_block = (st.part_path && st.chunk)
                           ? build_child_environment(repo_target, password, &env_chars)
                           : NULL;
    if (!env_block) {
        free(cmd_line);
        free(st.part_path);
        free(st.chunk);
        return RESTIC_ERR_OUT_OF_MEMORY;
    }

    HANDLE out_pipe = NULL, err_pipe = NULL;
    PROCESS_INFORMATION pi;
    BOOL spawned = spawn_hidden(cmd_line, env_block, &out_pipe, &err_pipe, &pi);
    SecureZeroMemory(env_block, env_chars * sizeof(WCHAR));
    free(env_block);
    free(cmd_line);
    if (!spawned) {
        free(st.part_path);
        free(st.chunk);
        return RESTIC_ERR_SPAWN_FAILED;
    }
    CloseHandle(pi.hThread);

    ByteBuf err         = {0};
    BOOL out_eof        = FALSE;
    BOOL err_eof        = FALSE;
    ResticResult result = RESTIC_ERR_OUT_OF_MEMORY;

    if (bytebuf_append(&err, "", 0)) {
        ULONGLONG start  = GetTickCount64();
        st.last_poll     = start;
        st.last_activity = start;
        result           = RESTIC_OK;

        for (;;) {
            ULONGLONG before_out = st.written;
            size_t before_err    = err.len;

            result = dump_drain_stdout(out_pipe, &st, &out_eof);
            if (result != RESTIC_OK) break;
            if (!drain_pipe(err_pipe, &err, &err_eof)) {
                result = RESTIC_ERR_OUT_OF_MEMORY;
                break;
            }

            if (st.written != before_out || err.len != before_err) {
                st.last_activity = GetTickCount64();
            } else if (WaitForSingleObject(pi.hProcess, IDLE_WAIT_MS) == WAIT_OBJECT_0) {
                result = dump_drain_stdout(out_pipe, &st, &out_eof);
                if (result == RESTIC_OK && !drain_pipe(err_pipe, &err, &err_eof)) {
                    result = RESTIC_ERR_OUT_OF_MEMORY;
                }
                break;
            }

            ULONGLONG now = GetTickCount64();
            /* Inactivity timeout: a slow but progressing multi-GB transfer is never aborted */
            if (timeout_ms != 0 && now - st.last_activity >= timeout_ms) {
                result = RESTIC_ERR_TIMEOUT;
                break;
            }
            if (progress_proc && now - st.last_poll >= CANCEL_POLL_MS) {
                st.last_poll = now;
                if (progress_proc(st.written, progress_ctx)) {
                    result = RESTIC_ERR_CANCELLED;
                    break;
                }
            }
        }
    }

    if (result == RESTIC_OK) {
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        if (exit_code != 0) {
            if (out_error_msg && err_capacity > 0) {
                ByteBuf empty_out = {0};
                build_error_message(&empty_out, &err, out_error_msg, err_capacity);
            }
            switch (exit_code) {
                case 10: result = RESTIC_ERR_REPO_NOT_FOUND; break;
                case 11: result = RESTIC_ERR_REPO_LOCKED; break;
                case 12: result = RESTIC_ERR_WRONG_PASSWORD; break;
                default:
                    if (err.data && (strstr(err.data, "not found in snapshot") != NULL ||
                                     strstr(err.data, "does not exist") != NULL)) {
                        result = RESTIC_ERR_PATH_NOT_FOUND;
                    } else {
                        result = RESTIC_ERR_CLI_FAILED;
                    }
                    break;
            }
        } else {
            result = dump_commit(&st, mtime);
        }
    } else {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }

    /* Any failure: discard the partial data. A pre-existing target file stays untouched. */
    if (st.hLocal != INVALID_HANDLE_VALUE) {
        CloseHandle(st.hLocal);
    }
    if (st.part_created) {
        DeleteFileW(st.part_path);
    }

    free(st.part_path);
    free(st.chunk);
    free(err.data);
    CloseHandle(out_pipe);
    CloseHandle(err_pipe);
    CloseHandle(pi.hProcess);
    return result;
}
