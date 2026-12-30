/*
 * Black-box smoke test of the built plugin DLL: it is loaded the way Total Commander loads it
 * (LoadLibrary + GetProcAddress) and driven through the exported WFX entry points only.
 * Requires the DLL of this architecture: build\x64\restic.wfx64 in a 64-bit build,
 * build\x86\restic.wfx in a 32-bit one (skipped when absent, as in AddressSanitizer runs).
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "version.h"

/* The DLL under test always has the architecture of this process, so the staged
   folder and the WFX file name (64-bit plugins end with `64`) follow the compiler. */
#ifdef _WIN64
#define PLUGIN_DIR  L"build\\x64"
#define PLUGIN_NAME L"restic.wfx64"
#else
#define PLUGIN_DIR  L"build\\x86"
#define PLUGIN_NAME L"restic.wfx"
#endif
#define PLUGIN_DLL  PLUGIN_DIR L"\\" PLUGIN_NAME
#define PLUGIN_INF  PLUGIN_DIR L"\\pluginst.inf"

static int g_tests_run    = 0;
static int g_tests_failed = 0;

#define EXPECT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        printf("[FAIL] %s:%d: %s\n", __FUNCTION__, __LINE__, (msg)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define EXPECT_WSTR_EQ(actual, expected, msg) do { \
    g_tests_run++; \
    if (wcscmp((actual), (expected)) != 0) { \
        printf("[FAIL] %s:%d: %s (expected '%ls', got '%ls')\n", \
               __FUNCTION__, __LINE__, (msg), (expected), (actual)); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

/* Local copies of the WFX constants and prototypes (the plugin is only reachable through GetProcAddress) */
#define RT_Password            2
#define RT_MsgOK               8
#define MSGTYPE_TRANSFERCOMPLETE 4
#define MSGTYPE_IMPORTANTERROR 6

#define FS_FILE_OK             0
#define FS_FILE_EXISTS         1
#define FS_FILE_NOTFOUND       2
#define FS_FILE_READERROR      3
#define FS_FILE_WRITEERROR     4
#define FS_FILE_USERABORT      5
#define FS_FILE_NOTSUPPORTED   6

/* Total Commander internal command channel used by the plugin to hand a file back to the Lister */
#define TC_WM_USER_CMD        1075 /* WM_USER + 51 */
#define TC_CM_LIST            903

/* Return codes of FsExecuteFile */
#define FS_EXEC_OK             0
#define FS_EXEC_ERROR          1
#define FS_EXEC_YOURSELF      (-1)

/* Prefix of the Markdown report the plugin writes into %TEMP% */
#define REPORT_TEMP_PREFIX     L"restic_stats_"

#define FS_COPYFLAGS_OVERWRITE 1
#define FS_COPYFLAGS_RESUME    2
#define FS_COPYFLAGS_MOVE      4

/* Content (custom columns) constants, same values as the plugin interface */
#define ft_nomorefields     0
#define ft_numeric_32       1
#define ft_numeric_64       2
#define ft_numeric_floating 3
#define ft_date             4
#define ft_time             5
#define ft_boolean          6
#define ft_multiplechoice   7
#define ft_string           8
#define ft_fulltext         9
#define ft_datetime        10
#define ft_nosuchfield     (-1)
#define ft_fieldempty      (-3)
#define ft_fileerror       (-2)

typedef struct {
    int size;
    DWORD PluginInterfaceVersionLow;
    DWORD PluginInterfaceVersionHi;
    char DefaultIniName[MAX_PATH];
} DefaultParams;

typedef struct {
    DWORD SizeLow;
    DWORD SizeHigh;
    FILETIME LastWriteTime;
    int Attr;
} RemoteInfo;

typedef int    (__stdcall *PFN_InitW)(int, void*, void*, void*);
typedef void   (__stdcall *PFN_GetDefRootName)(char*, int);
typedef void   (__stdcall *PFN_SetDefaultParams)(DefaultParams*);
typedef HANDLE (__stdcall *PFN_FindFirstW)(WCHAR*, WIN32_FIND_DATAW*);
typedef HANDLE (__stdcall *PFN_FindFirst)(char*, WIN32_FIND_DATAA*);
typedef BOOL   (__stdcall *PFN_FindNextW)(HANDLE, WIN32_FIND_DATAW*);
typedef int    (__stdcall *PFN_FindClose)(HANDLE);
typedef int    (__stdcall *PFN_GetFile)(char*, char*, int, RemoteInfo*);
typedef int    (__stdcall *PFN_GetFileW)(WCHAR*, WCHAR*, int, RemoteInfo*);
typedef int    (__stdcall *PFN_ExecuteFile)(HWND, char*, char*);
typedef int    (__stdcall *PFN_ExecuteFileW)(HWND, WCHAR*, WCHAR*);
typedef int    (__stdcall *PFN_ContentGetSupportedField)(int, char*, char*, int);
typedef int    (__stdcall *PFN_ContentGetValue)(char*, int, int, void*, int, int);
typedef int    (__stdcall *PFN_ContentGetSupportedFieldFlags)(int);
typedef int    (__stdcall *PFN_ContentGetDefaultSortOrder)(int);
typedef BOOL   (__stdcall *PFN_ContentGetDefaultView)(char*, char*, char*, char*, int);
typedef int    (__stdcall *PFN_ContentGetValueW)(WCHAR*, int, int, void*, int, int);
typedef BOOL   (__stdcall *PFN_ContentGetDefaultViewW)(WCHAR*, WCHAR*, WCHAR*, WCHAR*, int);
typedef void   (__stdcall *PFN_ContentStopGetValueW)(WCHAR*);
typedef void   (__stdcall *PFN_ContentStopGetValue)(char*);
typedef void   (__stdcall *PFN_ContentPluginUnloading)(void);

typedef struct {
    HMODULE module;
    PFN_InitW init_w;
    PFN_GetDefRootName get_root_name;
    PFN_SetDefaultParams set_default_params;
    PFN_FindFirstW find_first_w;
    PFN_FindFirst find_first;
    PFN_FindNextW find_next_w;
    PFN_FindClose find_close;
    PFN_GetFile get_file;
    PFN_GetFileW get_file_w;
    PFN_ExecuteFile execute_file;
    PFN_ExecuteFileW execute_file_w;
} Plugin;

static BOOL make_unique_dir(const WCHAR* tag, WCHAR* out, size_t cap) {
    WCHAR tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf_s(out, cap, L"%ls%ls_%lu", tmp, tag, GetCurrentProcessId());
    return CreateDirectoryW(out, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static BOOL write_file(const WCHAR* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written = 0, len = (DWORD)strlen(text);
    BOOL ok = (h != INVALID_HANDLE_VALUE) && WriteFile(h, text, len, &written, NULL) && written == len;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return ok;
}

/* Copies the DLL into dir (so DllMain resolves that directory as the plugin directory) and loads it */
static BOOL load_plugin_copy(const WCHAR* dir, Plugin* p) {
    WCHAR dest[MAX_PATH];
    memset(p, 0, sizeof(*p));
    swprintf_s(dest, MAX_PATH, L"%ls\\" PLUGIN_NAME, dir);
    if (!CopyFileW(PLUGIN_DLL, dest, FALSE)) return FALSE;
    p->module = LoadLibraryW(dest);
    if (!p->module) return FALSE;
    p->init_w            = (PFN_InitW)(void*)GetProcAddress(p->module, "FsInitW");
    p->get_root_name     = (PFN_GetDefRootName)(void*)GetProcAddress(p->module, "FsGetDefRootName");
    p->set_default_params = (PFN_SetDefaultParams)(void*)GetProcAddress(p->module, "FsSetDefaultParams");
    p->find_first_w      = (PFN_FindFirstW)(void*)GetProcAddress(p->module, "FsFindFirstW");
    p->find_first        = (PFN_FindFirst)(void*)GetProcAddress(p->module, "FsFindFirst");
    p->find_next_w       = (PFN_FindNextW)(void*)GetProcAddress(p->module, "FsFindNextW");
    p->find_close        = (PFN_FindClose)(void*)GetProcAddress(p->module, "FsFindClose");
    p->get_file          = (PFN_GetFile)(void*)GetProcAddress(p->module, "FsGetFile");
    p->get_file_w        = (PFN_GetFileW)(void*)GetProcAddress(p->module, "FsGetFileW");
    p->execute_file      = (PFN_ExecuteFile)(void*)GetProcAddress(p->module, "FsExecuteFile");
    p->execute_file_w    = (PFN_ExecuteFileW)(void*)GetProcAddress(p->module, "FsExecuteFileW");
    return TRUE;
}

static void unload_plugin_copy(Plugin* p, const WCHAR* dir) {
    WCHAR dest[MAX_PATH];
    if (p->module) FreeLibrary(p->module);
    p->module = NULL;
    swprintf_s(dest, MAX_PATH, L"%ls\\" PLUGIN_NAME, dir);
    DeleteFileW(dest);
}

/* Reads IMAGE_FILE_HEADER.Machine from a PE file without loading it */
static BOOL read_pe_machine(const WCHAR* path, WORD* machine) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;

    BOOL ok = FALSE;
    DWORD read = 0;
    unsigned char dos[0x40];
    if (ReadFile(file, dos, sizeof(dos), &read, NULL) && read == sizeof(dos) &&
        dos[0] == 'M' && dos[1] == 'Z') {
        const DWORD nt = (DWORD)dos[0x3C] | ((DWORD)dos[0x3D] << 8) |
                         ((DWORD)dos[0x3E] << 16) | ((DWORD)dos[0x3F] << 24);
        const LONG moved = SetFilePointer(file, (LONG)nt, NULL, FILE_BEGIN);
        unsigned char signature[6];
        if (nt != 0 && nt < 0x1000000u && moved == (LONG)nt &&
            ReadFile(file, signature, sizeof(signature), &read, NULL) && read == sizeof(signature) &&
            signature[0] == 'P' && signature[1] == 'E' && signature[2] == 0 && signature[3] == 0) {
            *machine = (WORD)(signature[4] | (signature[5] << 8));
            ok = TRUE;
        }
    }
    CloseHandle(file);
    return ok;
}

/*
 * The plugin is shipped for both architectures (build\x86\restic.wfx and build\x64\restic.wfx64):
 * each binary must really be a PE image of its own architecture and must follow the WFX naming
 * rule, otherwise Total Commander would try to load a 32-bit DLL into a 64-bit process.
 */
static void test_binary_architecture(void) {
    EXPECT_TRUE(GetFileAttributesW(PLUGIN_DLL) != INVALID_FILE_ATTRIBUTES,
                "The plugin DLL of this architecture is staged");

    WORD machine = 0;
    EXPECT_TRUE(read_pe_machine(PLUGIN_DLL, &machine), "The plugin file is a PE image (MZ + PE headers)");

    const WORD expected = (sizeof(void*) == 8) ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
    EXPECT_TRUE(machine == expected,
                "The DLL machine type matches the architecture of the Total Commander that loads it");
}

/* Value of a string entry of the raw VS_VERSION_INFO block (key and value are UTF-16, the value starts
   on the next 4-byte boundary after the key's terminator). Returns NULL when the key is absent. */
static const WCHAR* version_string_value(const BYTE* block, DWORD size, const WCHAR* key) {
    const size_t key_bytes = (wcslen(key) + 1) * sizeof(WCHAR);
    for (DWORD off = 0; block != NULL && off + key_bytes + sizeof(WCHAR) <= size; off += 2) {
        if (memcmp(block + off, key, key_bytes) == 0) {
            const DWORD value = (DWORD)((off + key_bytes + 3) & ~(size_t)3);
            return (value + sizeof(WCHAR) <= size) ? (const WCHAR*)(block + value) : NULL;
        }
    }
    return NULL;
}

/* Exact export surface: read-only + file extraction entry points present, write/delete/move absent */
static void test_export_surface(void) {
    HMODULE m = LoadLibraryW(PLUGIN_DLL);
    EXPECT_TRUE(m != NULL, "Plugin DLL loads");

    const char* required[] = {"FsInit", "FsInitW", "FsFindFirst", "FsFindFirstW", "FsFindNext",
                              "FsFindNextW", "FsFindClose", "FsGetDefRootName", "FsSetDefaultParams",
                              "FsGetFile", "FsGetFileW", "FsExecuteFile", "FsExecuteFileW",
                              "FsContentGetSupportedField",
                              "FsContentGetValue", "FsContentGetSupportedFieldFlags",
                              "FsContentGetDefaultSortOrder", "FsContentGetDefaultView",
                              "FsContentStopGetValue", "FsContentPluginUnloading",
                              "FsContentGetValueW", "FsContentGetDefaultViewW",
                              "FsContentStopGetValueW"};
    for (size_t i = 0; i < _countof(required); ++i) {
        FARPROC fn = GetProcAddress(m, required[i]);
        g_tests_run++;
        if (!fn) {
            printf("[FAIL] test_export_surface: missing export %s\n", required[i]);
            g_tests_failed++;
        }
    }

    /* Modification/deletion/move functions must NOT be exported: Total Commander would call them */
    const char* forbidden[] = {"FsPutFile", "FsPutFileW", "FsDeleteFile", "FsDeleteFileW",
                               "FsMkDir", "FsMkDirW", "FsRemoveDir", "FsRemoveDirW",
                               "FsRenMovFile", "FsRenMovFileW", "FsSetAttr", "FsSetTime",
                               "cJSON_Parse", "cJSON_Delete", "DllMain"};
    for (size_t i = 0; i < _countof(forbidden); ++i) {
        FARPROC fn = GetProcAddress(m, forbidden[i]);
        g_tests_run++;
        if (fn) {
            printf("[FAIL] test_export_surface: unexpected export %s\n", forbidden[i]);
            g_tests_failed++;
        }
    }

    /* Verify embedded plugin icon resource (ID 1, 5 frames: 16x16, 24x24, 32x32, 48x48, 256x256) */
    HRSRC hGroup = FindResourceW(m, MAKEINTRESOURCEW(1), (LPCWSTR)RT_GROUP_ICON);
    EXPECT_TRUE(hGroup != NULL && SizeofResource(m, hGroup) >= 6 + 5 * 14,
                "Embedded RT_GROUP_ICON #1 present with 5 icon frames");
    for (WORD id = 1; id <= 5; ++id) {
        HRSRC hIcon = FindResourceW(m, MAKEINTRESOURCEW(id), (LPCWSTR)RT_ICON);
        EXPECT_TRUE(hIcon != NULL && SizeofResource(m, hIcon) > 0, "Embedded RT_ICON frame present");
    }

    /* Verify embedded VS_VERSION_INFO resource (FileVersion, ProductName, VS_FIXEDFILEINFO signature) */
    HRSRC hVer = FindResourceW(m, MAKEINTRESOURCEW(VS_VERSION_INFO), (LPCWSTR)RT_VERSION);
    DWORD verSize = hVer ? SizeofResource(m, hVer) : 0;
    HGLOBAL hVerMem = hVer ? LoadResource(m, hVer) : NULL;
    const BYTE* verBytes = hVerMem ? (const BYTE*)LockResource(hVerMem) : NULL;
    EXPECT_TRUE(verBytes != NULL && verSize >= 92, "Embedded RT_VERSION (VS_VERSION_INFO) resource present");
    BOOL foundFixed = FALSE;
    DWORD expectedMS = ((DWORD)RESTIC_WFX_VER_MAJOR << 16) | (DWORD)RESTIC_WFX_VER_MINOR;
    DWORD expectedLS = ((DWORD)RESTIC_WFX_VER_PATCH << 16) | (DWORD)RESTIC_WFX_VER_BUILD;
    for (DWORD off = 0; verBytes && off + sizeof(VS_FIXEDFILEINFO) <= verSize; off += 4) {
        const VS_FIXEDFILEINFO* ffi = (const VS_FIXEDFILEINFO*)(verBytes + off);
        if (ffi->dwSignature == 0xFEEF04BDu) {
            foundFixed = (ffi->dwFileVersionMS == expectedMS && ffi->dwFileVersionLS == expectedLS &&
                          ffi->dwProductVersionMS == expectedMS && ffi->dwProductVersionLS == expectedLS &&
                          ffi->dwFileType == VFT_DLL);
            break;
        }
    }
    EXPECT_TRUE(foundFixed, "VS_FIXEDFILEINFO matches RESTIC_WFX_VERSION_CSV and VFT_DLL");

    /* The resource script names the file after the architecture it is built for */
    const WCHAR* original = version_string_value(verBytes, verSize, L"OriginalFilename");
    const WCHAR* internal = version_string_value(verBytes, verSize, L"InternalName");
    EXPECT_TRUE(original != NULL && wcscmp(original, PLUGIN_NAME) == 0,
                "VERSIONINFO OriginalFilename is the file name of this architecture (restic.wfx / restic.wfx64)");
    EXPECT_TRUE(internal != NULL && wcscmp(internal, PLUGIN_NAME) == 0,
                "VERSIONINFO InternalName is the file name of this architecture");

    /* Verify staged build\pluginst.inf manifest matches Total Commander auto-install specification */
    WCHAR infType[32] = {0}, infFile[64] = {0}, infVer[32] = {0};
    GetPrivateProfileStringW(L"plugininstall", L"type", L"", infType, _countof(infType), PLUGIN_INF);
    GetPrivateProfileStringW(L"plugininstall", L"file", L"", infFile, _countof(infFile), PLUGIN_INF);
    GetPrivateProfileStringW(L"plugininstall", L"version", L"", infVer, _countof(infVer), PLUGIN_INF);
    /* The manifest registers the base name: Total Commander appends 64 to the extension
       when it runs as a 64-bit process, so one installer serves both architectures */
    EXPECT_TRUE(wcscmp(infType, L"wfx") == 0 && wcscmp(infFile, L"restic.wfx") == 0 &&
                wcscmp(infVer, L"" RESTIC_WFX_PRODUCT_VER) == 0,
                "Staged pluginst.inf has valid [plugininstall] type, base file name, and version");

    FreeLibrary(m);
}

/* Scenario A: restic_plugin.ini sits next to the DLL (primary lookup) */
static void test_primary_ini_next_to_dll(void) {
    WCHAR dir[MAX_PATH], ini[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"restic_dll_primary", dir, MAX_PATH), "Create plugin directory");
    swprintf_s(ini, MAX_PATH, L"%ls\\restic_plugin.ini", dir);
    EXPECT_TRUE(write_file(ini, "[Repositories]\r\nAlpha=D:\\r1\r\nBeta=D:\\r2\r\n"), "Write INI");

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy");
    EXPECT_TRUE(p.init_w && p.get_root_name && p.set_default_params && p.find_first_w && p.find_next_w &&
                p.find_close && p.find_first, "Entry points resolved");

    char root_name[64] = {0};
    p.get_root_name(root_name, (int)sizeof(root_name));
    EXPECT_TRUE(strcmp(root_name, "Restic Backups") == 0, "Default root name");
    char tiny[5] = {'x', 'x', 'x', 'x', 'x'};
    p.get_root_name(tiny, (int)sizeof(tiny));
    EXPECT_TRUE(strcmp(tiny, "Rest") == 0, "Root name truncated and terminated for small buffers");

    EXPECT_TRUE(p.init_w(1, NULL, NULL, NULL) == 0, "FsInitW returns 0");

    WIN32_FIND_DATAW fd;
    HANDLE h = p.find_first_w(L"\\", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Root enumeration starts");
    EXPECT_WSTR_EQ(fd.cFileName, L"Alpha", "First alias");
    EXPECT_TRUE((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, "Alias is a directory");
    EXPECT_TRUE(p.find_next_w(h, &fd), "Second alias available");
    EXPECT_WSTR_EQ(fd.cFileName, L"Beta", "Second alias");
    EXPECT_TRUE(!p.find_next_w(h, &fd), "End of list");
    EXPECT_TRUE(p.find_close(h) == 0, "FsFindClose returns 0");

    /* Two simultaneous enumerations (both panels) keep independent state */
    WIN32_FIND_DATAW fd2;
    HANDLE h1 = p.find_first_w(L"\\", &fd);
    HANDLE h2 = p.find_first_w(L"\\", &fd2);
    EXPECT_TRUE(h1 != INVALID_HANDLE_VALUE && h2 != INVALID_HANDLE_VALUE && h1 != h2, "Two live handles");
    EXPECT_TRUE(p.find_next_w(h1, &fd), "Advance first handle");
    EXPECT_WSTR_EQ(fd.cFileName, L"Beta", "First handle advanced");
    EXPECT_TRUE(p.find_next_w(h2, &fd2), "Advance second handle");
    EXPECT_WSTR_EQ(fd2.cFileName, L"Beta", "Second handle independent");
    p.find_close(h1);
    p.find_close(h2);

    /* Unknown alias and the ANSI stub fail cleanly instead of crashing */
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(L"\\NoSuchAlias", &fd) == INVALID_HANDLE_VALUE, "Unknown alias refused");
    EXPECT_TRUE(GetLastError() == ERROR_PATH_NOT_FOUND, "Unknown alias sets ERROR_PATH_NOT_FOUND");
    WIN32_FIND_DATAA fda;
    char root_a[] = "\\";
    EXPECT_TRUE(p.find_first(root_a, &fda) == INVALID_HANDLE_VALUE, "ANSI stub refuses to enumerate");
    EXPECT_TRUE(p.find_close(INVALID_HANDLE_VALUE) == 0 && p.find_close(NULL) == 0, "FsFindClose tolerates invalid handles");

    unload_plugin_copy(&p, dir);
    DeleteFileW(ini);
    RemoveDirectoryW(dir);
}

/* Scenario B: no INI next to the DLL -> no file is auto-created; FsSetDefaultParams fallback directory is honored */
static void test_fallback_ini_from_default_params(void) {
    WCHAR dir[MAX_PATH], plug_ini[MAX_PATH], fb_dir[MAX_PATH], fb_ini[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"restic_dll_noini", dir, MAX_PATH) &&
                make_unique_dir(L"restic_dll_fallback", fb_dir, MAX_PATH), "Create directories");
    swprintf_s(plug_ini, MAX_PATH, L"%ls\\restic_plugin.ini", dir);
    swprintf_s(fb_ini, MAX_PATH, L"%ls\\restic_plugin.ini", fb_dir);
    DeleteFileW(plug_ini);
    DeleteFileW(fb_ini);

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy");
    EXPECT_TRUE(p.init_w && p.set_default_params && p.find_first_w && p.find_next_w && p.find_close,
                "Entry points resolved");

    DefaultParams dps;
    memset(&dps, 0, sizeof(dps));
    dps.size = (int)sizeof(dps);
    WideCharToMultiByte(CP_ACP, 0, fb_dir, -1, dps.DefaultIniName, (int)sizeof(dps.DefaultIniName), NULL, NULL);
    strcat_s(dps.DefaultIniName, sizeof(dps.DefaultIniName), "\\wincmd.ini");
    p.init_w(1, NULL, NULL, NULL);
    p.set_default_params(&dps);

    WIN32_FIND_DATAW fd;
    SetLastError(0);
    HANDLE h = p.find_first_w(L"\\", &fd);
    EXPECT_TRUE(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_NO_MORE_FILES,
                "Missing INI -> empty root");
    EXPECT_TRUE(GetFileAttributesW(plug_ini) == INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(fb_ini) == INVALID_FILE_ATTRIBUTES,
                "No INI file is auto-created on disk");

    /* Placing an INI in the fallback directory resolves it dynamically */
    EXPECT_TRUE(write_file(fb_ini, "[Repositories]\r\nOnlyOne=D:\\repo\r\n"), "Write fallback INI");
    h = p.find_first_w(L"\\", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Fallback INI is picked up without reloading the plugin");
    EXPECT_WSTR_EQ(fd.cFileName, L"OnlyOne", "Alias from fallback INI");
    EXPECT_TRUE(!p.find_next_w(h, &fd), "Single alias");
    p.find_close(h);

    unload_plugin_copy(&p, dir);
    DeleteFileW(fb_ini);
    RemoveDirectoryW(dir);
    RemoveDirectoryW(fb_dir);
}

/* Mock Total Commander callback state for Scenario C (end-to-end live navigation) */
#define FIXTURE_PASSWORD L"p@ss \"w0rd\" \u00fc %PATH% \u65e5\u672c"

static int   g_e2e_pwd_prompts      = 0;
static int   g_e2e_msg_dialogs      = 0;
static int   g_e2e_error_logs       = 0;
static int   g_e2e_transfer_logs    = 0;
static WCHAR g_e2e_last_transfer[512] = {0};
static int   g_e2e_progress_calls   = 0;
static BOOL  g_e2e_force_abort      = FALSE;
static BOOL  g_e2e_abort_after_start = FALSE; /* abort once the transfer reports progress above 0 % */
static int   g_e2e_pwd_mode         = 0; /* 0 = wrong once then correct, 1 = always correct, 2 = always wrong,
                                           3 = user submits an empty password, 4 = user cancels the dialog */
static WCHAR g_e2e_last_prompt[256] = {0};
static WCHAR g_e2e_last_msg[256]    = {0};
static WCHAR g_e2e_progress_target[512] = {0};
static int   g_e2e_progress_percent = -1;
static volatile LONG g_e2e_mt_failures = 0;

static int __stdcall e2e_progress_proc(int PluginNr, WCHAR* SourceName, WCHAR* TargetName, int PercentDone) {
    (void)PluginNr;
    (void)SourceName;
    if (TargetName) {
        wcsncpy_s(g_e2e_progress_target, _countof(g_e2e_progress_target), TargetName, _TRUNCATE);
    }
    g_e2e_progress_percent = PercentDone;
    g_e2e_progress_calls++;
    if (g_e2e_abort_after_start && PercentDone > 0) return 1;
    return g_e2e_force_abort ? 1 : 0;
}

static void __stdcall e2e_log_proc(int PluginNr, int MsgType, WCHAR* LogString) {
    (void)PluginNr;
    if (MsgType == MSGTYPE_IMPORTANTERROR && LogString) {
        g_e2e_error_logs++;
    } else if (MsgType == MSGTYPE_TRANSFERCOMPLETE && LogString) {
        g_e2e_transfer_logs++;
        wcsncpy_s(g_e2e_last_transfer, _countof(g_e2e_last_transfer), LogString, _TRUNCATE);
    }
}

static BOOL __stdcall e2e_request_proc(
    int PluginNr,
    int RequestType,
    WCHAR* CustomTitle,
    WCHAR* CustomText,
    WCHAR* ReturnedText,
    int maxlen
) {
    (void)PluginNr;
    (void)CustomTitle;
    if (RequestType == RT_Password) {
        g_e2e_pwd_prompts++;
        if (CustomText) {
            wcsncpy_s(g_e2e_last_prompt, _countof(g_e2e_last_prompt), CustomText, _TRUNCATE);
        }
        if (g_e2e_pwd_mode == 3) {
            ReturnedText[0] = L'\0';
            return TRUE;
        }
        if (g_e2e_pwd_mode == 4) {
            return FALSE;
        }
        if (g_e2e_pwd_mode == 0 && g_e2e_pwd_prompts == 1) {
            wcsncpy_s(ReturnedText, (size_t)maxlen, L"wrong_first_attempt", _TRUNCATE);
            return TRUE;
        }
        if (g_e2e_pwd_mode == 2) {
            wcsncpy_s(ReturnedText, (size_t)maxlen, L"always_wrong", _TRUNCATE);
            return TRUE;
        }
        wcsncpy_s(ReturnedText, (size_t)maxlen, FIXTURE_PASSWORD, _TRUNCATE);
        return TRUE;
    }
    if (RequestType == RT_MsgOK) {
        g_e2e_msg_dialogs++;
        if (CustomText) {
            wcsncpy_s(g_e2e_last_msg, _countof(g_e2e_last_msg), CustomText, _TRUNCATE);
        }
        return TRUE;
    }
    return FALSE;
}

/* Worker for the concurrency scenario: lists one repository a few times and counts failures */
typedef struct {
    const Plugin* plugin;
    const WCHAR*  path;
} MtJob;

static DWORD WINAPI mt_list_worker(LPVOID param) {
    const MtJob* job = (const MtJob*)param;
    for (int i = 0; i < 3; ++i) {
        WIN32_FIND_DATAW fd;
        HANDLE h = job->plugin->find_first_w((WCHAR*)job->path, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            InterlockedIncrement(&g_e2e_mt_failures);
            continue;
        }
        int entries = 1;
        while (job->plugin->find_next_w(h, &fd)) entries++;
        job->plugin->find_close(h);
        /* Fixture has two snapshots and the listing contains nothing else */
        if (entries != 2) InterlockedIncrement(&g_e2e_mt_failures);
    }
    return 0;
}

/*
 * Simulates Total Commander's native F5 copy of a directory: walks the remote tree via
 * FsFindFirstW/FsFindNextW/FsFindClose, creates local directories, and calls FsGetFileW for files.
 */
static BOOL tc_copy_folder_recursive(
    const Plugin* p,
    const WCHAR* remote_dir,
    const WCHAR* local_dir,
    int* out_dirs,
    int* out_files
) {
    if (!CreateDirectoryW(local_dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return FALSE;
    }
    (*out_dirs)++;

    WIN32_FIND_DATAW fd;
    HANDLE h = p->find_first_w((WCHAR*)remote_dir, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_NO_MORE_FILES; /* Empty directory is valid */
    }

    BOOL ok = TRUE;
    do {
        WCHAR r_child[MAX_PATH * 2], l_child[MAX_PATH * 2];
        swprintf_s(r_child, _countof(r_child), L"%ls\\%ls", remote_dir, fd.cFileName);
        swprintf_s(l_child, _countof(l_child), L"%ls\\%ls", local_dir, fd.cFileName);

        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!tc_copy_folder_recursive(p, r_child, l_child, out_dirs, out_files)) {
                ok = FALSE;
                break;
            }
        } else {
            RemoteInfo ri;
            ri.SizeLow       = fd.nFileSizeLow;
            ri.SizeHigh      = fd.nFileSizeHigh;
            ri.LastWriteTime = fd.ftLastWriteTime;
            ri.Attr          = (int)fd.dwFileAttributes;
            if (p->get_file_w(r_child, l_child, FS_COPYFLAGS_OVERWRITE, &ri) != FS_FILE_OK) {
                ok = FALSE;
                break;
            }
            (*out_files)++;
        }
    } while (p->find_next_w(h, &fd));

    p->find_close(h);
    return ok;
}

static BOOL verify_pattern_file(const WCHAR* path, DWORD size);

/* Reads a whole file and reports whether it contains `needle` (UTF-8 substring search) */
static BOOL file_contains_text(const WCHAR* path, const char* needle) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    LARGE_INTEGER size;
    BOOL found = FALSE;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (8LL * 1024 * 1024)) {
        char* buffer = (char*)malloc((size_t)size.QuadPart + 1);
        if (buffer != NULL) {
            DWORD got = 0;
            if (ReadFile(h, buffer, (DWORD)size.QuadPart, &got, NULL)) {
                buffer[got] = '\0';
                found = strstr(buffer, needle) != NULL;
            }
            free(buffer);
        }
    }
    CloseHandle(h);
    return found;
}

/* Enumerates a virtual directory: number of entries and whether an artificial one is hidden inside */
static BOOL listing_summary(const Plugin* p, const WCHAR* path, int* out_count,
                            BOOL* out_injected) {
    WIN32_FIND_DATAW fd;
    *out_count    = 0;
    *out_injected = FALSE;
    HANDLE h      = p->find_first_w((WCHAR*)path, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    do {
        (*out_count)++;
        if (wcsstr(fd.cFileName, L"restic_stats") != NULL) *out_injected = TRUE;
    } while (p->find_next_w(h, &fd));
    p->find_close(h);
    return TRUE;
}

/* Builds the %TEMP% path the plugin uses for the report of `leaf` (e.g. L"MainRepo.md") */
static BOOL report_path_for(const WCHAR* leaf, WCHAR* out, size_t capacity) {
    WCHAR temp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, temp) == 0) return FALSE;
    return swprintf_s(out, capacity, L"%ls%ls%ls", temp, REPORT_TEMP_PREFIX, leaf) > 0;
}

/* Reads the short snapshot ID out of "..._YYYY-MM-DD_HH-MM-SS_[<id>]" */
static BOOL snapshot_short_id_of(const WCHAR* snapshot_path, WCHAR* out, size_t capacity) {
    const WCHAR* open = wcsrchr(snapshot_path, L'[');
    if (open == NULL) return FALSE;
    const WCHAR* close = wcschr(open, L']');
    if (close == NULL || close == open + 1) return FALSE;
    const size_t length = (size_t)(close - open - 1);
    if (length + 1 > capacity) return FALSE;
    wmemcpy(out, open + 1, length);
    out[length] = L'\0';
    return TRUE;
}

/* Receives the cm_List request the plugin posts when F3 lands on a file */
typedef struct {
    int count;
    WPARAM last_command;
} ListRequestSink;

static ListRequestSink g_list_requests;

static LRESULT CALLBACK list_request_sink_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == TC_WM_USER_CMD) {
        ++g_list_requests.count;
        g_list_requests.last_command = wparam;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static HWND create_list_request_sink(void) {
    static const WCHAR class_name[] = L"ResticTestListRequestSink";
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = list_request_sink_proc;
    wc.hInstance     = instance;
    wc.lpszClassName = class_name;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return NULL;
    return CreateWindowExW(0, class_name, L"list request sink", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                           instance, NULL);
}

/* Dispatches everything the sink received and returns how many commands were counted */
static int drain_list_requests(HWND sink) {
    MSG msg;
    while (PeekMessageW(&msg, sink, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return g_list_requests.count;
}

/*
 * Statistics report: the listings are pure (no artificial file) and the report of a repository, a
 * snapshot or a subfolder is produced through FsExecuteFileW, which is what F3 (the injected
 * "properties" request of the wfx_status hooks), Alt+Enter and the typed "stats" command all end in.
 * RESTIC_WFX_NO_LISTER_GUI keeps the Lister windows away, so the assertions check the generated
 * Markdown files.
 */
static void test_e2e_stats_report(const Plugin* p, const WCHAR* dir, const WCHAR* snapshot_root,
                                  const WCHAR* data_path) {
    int count     = 0;
    BOOL injected = FALSE;

    EXPECT_TRUE(listing_summary(p, L"\\MainRepo", &count, &injected) && count == 2 && !injected,
                "The repository level lists exactly the two snapshots, no artificial entry");
    EXPECT_TRUE(listing_summary(p, snapshot_root, &count, &injected) && !injected,
                "The snapshot level lists no artificial entry");
    EXPECT_TRUE(listing_summary(p, data_path, &count, &injected) && !injected,
                "A snapshot subfolder lists no artificial entry");

    WCHAR snapshot_id[32] = {0};
    EXPECT_TRUE(snapshot_short_id_of(snapshot_root, snapshot_id, _countof(snapshot_id)),
                "The snapshot short ID is read from the folder name");

    WCHAR repo_report[MAX_PATH], snap_report[MAX_PATH], folder_report[MAX_PATH];
    WCHAR snap_leaf[MAX_PATH], folder_leaf[MAX_PATH];
    swprintf_s(snap_leaf, _countof(snap_leaf), L"MainRepo_%ls.md", snapshot_id);
    swprintf_s(folder_leaf, _countof(folder_leaf), L"MainRepo_%ls_%ls.md", snapshot_id, L"data");
    EXPECT_TRUE(report_path_for(L"MainRepo.md", repo_report, _countof(repo_report)) &&
                    report_path_for(snap_leaf, snap_report, _countof(snap_report)) &&
                    report_path_for(folder_leaf, folder_report, _countof(folder_report)),
                "The report paths in %TEMP% are computable");

    /* The Lister must never open a window during the tests */
    SetEnvironmentVariableW(L"RESTIC_WFX_NO_LISTER_GUI", L"1");
    DeleteFileW(repo_report);
    DeleteFileW(snap_report);
    DeleteFileW(folder_report);

    const int prompts_before = g_e2e_pwd_prompts;
    g_e2e_msg_dialogs        = 0;

    /* F3 on a repository ends up here: Total Commander sends the "properties" verb */
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"properties") == FS_EXEC_OK,
                "A report request on the repository is accepted");
    EXPECT_TRUE(file_contains_text(repo_report, "# Restic repository report"),
                "The repository report is written");
    EXPECT_TRUE(file_contains_text(repo_report, "## Snapshot history"),
                "...with the snapshot history");
    EXPECT_TRUE(file_contains_text(repo_report, "<!DOCTYPE html>") == FALSE,
                "...as Markdown, not HTML");

    /* Alt+Enter (Verb "properties") reaches the same report */
    DeleteFileW(folder_report);
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)data_path, L"properties") == FS_EXEC_OK,
                "Alt+Enter on a subfolder produces the report");
    EXPECT_TRUE(file_contains_text(folder_report, "# Restic folder report"),
                "...and writes the same document");
    DeleteFileW(snap_report);
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)snapshot_root, L"properties") == FS_EXEC_OK &&
                    file_contains_text(snap_report, "# Restic snapshot report"),
                "Alt+Enter on a snapshot produces the snapshot report");

    /* A user's own Alt+Enter on a file must not start a download: only the "properties" request
       produced from F3 by the keyboard hook is handed back to the viewer (cm_List), and the hook
       cannot run in this test process. The hand-back itself is covered in test_report.c. */
    WCHAR remote_readme[MAX_PATH * 2];
    swprintf_s(remote_readme, _countof(remote_readme), L"%ls\\readme.txt", data_path);
    HWND sink = create_list_request_sink();
    EXPECT_TRUE(sink != NULL, "The test can observe the internal command channel");
    g_list_requests.count        = 0;
    g_list_requests.last_command = 0;
    EXPECT_TRUE(p->execute_file_w(sink, remote_readme, L"properties") == FS_EXEC_OK,
                "Alt+Enter on a file is accepted without an error dialog");
    EXPECT_TRUE(drain_list_requests(sink) == 0 && g_list_requests.last_command == 0,
                "...and does not ask Total Commander to view (download) it");
    /* A folder must not produce that request either: it has its own report */
    g_list_requests.count = 0;
    EXPECT_TRUE(p->execute_file_w(sink, (WCHAR*)data_path, L"properties") == FS_EXEC_OK,
                "A folder report is still produced");
    EXPECT_TRUE(drain_list_requests(sink) == 0, "...and never asks for the native viewer");
    if (sink != NULL) DestroyWindow(sink);

    /* The typed command reaches it as well: RemoteName is the current directory */
    DeleteFileW(repo_report);
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"quote stats") == FS_EXEC_OK,
                "The \"quote stats\" verb produces the report");
    EXPECT_TRUE(file_contains_text(repo_report, "# Restic repository report"),
                "...for the repository of the panel");
    DeleteFileW(repo_report);
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"QUOTE   Stats  ") == FS_EXEC_OK &&
                    file_contains_text(repo_report, "# Restic repository report"),
                "...case and spacing do not matter");
    DeleteFileW(repo_report);
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"quote statsx") == FS_EXEC_ERROR &&
                    p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"quote stats now") == FS_EXEC_ERROR &&
                    p->execute_file_w(NULL, (WCHAR*)L"\\MainRepo", L"quote ls") == FS_EXEC_ERROR &&
                    GetFileAttributesW(repo_report) == INVALID_FILE_ATTRIBUTES,
                "Other command line verbs are not statistics requests");

    /* Everything else keeps Total Commander's normal behaviour */
    EXPECT_TRUE(p->execute_file_w(NULL, remote_readme, L"open") == FS_EXEC_YOURSELF,
                "Enter on a file lets Total Commander download and open it");
    /* Per the SDK FS_EXEC_OK also means "not applicable": no error message for these */
    g_list_requests.count = 0;
    EXPECT_TRUE(p->execute_file_w(NULL, remote_readme, L"properties") == FS_EXEC_OK &&
                    g_e2e_msg_dialogs == 0,
                "Alt+Enter on a file has nothing to show and is not an error");
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\", L"properties") == FS_EXEC_OK,
                "Properties of the plugin root (right click on the root) is not an error either");
    EXPECT_TRUE(p->execute_file_w(NULL, (WCHAR*)L"\\NoSuchRepo", L"properties") == FS_EXEC_ERROR,
                "An unknown repository is a real failure");
    EXPECT_TRUE(p->execute_file_w(NULL, NULL, L"properties") == FS_EXEC_ERROR,
                "NULL arguments are refused");
    EXPECT_TRUE(p->execute_file(NULL, (char*)"x", (char*)"open") == FS_EXEC_YOURSELF,
                "The ANSI entry point forwards \"open\"");
    EXPECT_TRUE(p->execute_file(NULL, (char*)"x", (char*)"properties") == FS_EXEC_ERROR,
                "The ANSI entry point cannot carry a Unicode report path");

    EXPECT_TRUE(g_e2e_pwd_prompts == prompts_before && g_e2e_msg_dialogs == 0,
                "Generating reports reuses the cached password without dialogs");

    DeleteFileW(repo_report);
    DeleteFileW(snap_report);
    DeleteFileW(folder_report);
    SetEnvironmentVariableW(L"RESTIC_WFX_NO_LISTER_GUI", NULL);
    (void)dir;
}

/* Exercises FsGetFileW (single file, overwrite protocol, move rejection, missing file) and recursive folder copy */
static void test_e2e_file_and_folder_extraction(const Plugin* p, const WCHAR* dir, const WCHAR* data_path) {
    WCHAR local_readme[MAX_PATH];
    swprintf_s(local_readme, _countof(local_readme), L"%ls\\extracted_readme.txt", dir);
    DeleteFileW(local_readme);

    WCHAR remote_readme[MAX_PATH * 2];
    swprintf_s(remote_readme, _countof(remote_readme), L"%ls\\readme.txt", data_path);

    RemoteInfo ri = {5, 0, {0x802D2000, 0x01D5EF01}, FILE_ATTRIBUTE_READONLY};
    g_e2e_progress_percent = -1;
    g_e2e_transfer_logs    = 0;
    g_e2e_last_transfer[0] = L'\0';
    EXPECT_TRUE(p->get_file_w(remote_readme, local_readme, 0, &ri) == FS_FILE_OK,
                "FsGetFileW extracts readme.txt");
    EXPECT_TRUE(g_e2e_progress_percent == 100, "FsGetFileW reports 100% completion to ProgressProcW");
    /* WFX SDK, LogProc: a completed download is logged as
       "Download complete: \\Filesystem\\dir1\\file1.txt -> c:\\localdir\\file1.txt" */
    EXPECT_TRUE(g_e2e_transfer_logs == 1, "FsGetFileW reports one MSGTYPE_TRANSFERCOMPLETE");
    EXPECT_TRUE(wcsncmp(g_e2e_last_transfer, L"Download complete: ", 19) == 0,
                "Transfer log starts with the documented prefix");
    EXPECT_TRUE(wcsstr(g_e2e_last_transfer, L" -> ") != NULL &&
                    wcsstr(g_e2e_last_transfer, L"readme.txt") != NULL,
                "Transfer log contains both names separated by \" -> \"");

    /* Calling FsGetFileW again without FS_COPYFLAGS_OVERWRITE returns FS_FILE_EXISTS (TC overwrite prompt) */
    EXPECT_TRUE(p->get_file_w(remote_readme, local_readme, 0, &ri) == FS_FILE_EXISTS,
                "Existing local file without OVERWRITE flag returns FS_FILE_EXISTS");
    /* With FS_COPYFLAGS_OVERWRITE it succeeds */
    EXPECT_TRUE(p->get_file_w(remote_readme, local_readme, FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_OK,
                "Existing local file with FS_COPYFLAGS_OVERWRITE is overwritten");

    /* Move (F6) and resume flags are rejected because snapshots are read-only */
    EXPECT_TRUE(p->get_file_w(remote_readme, local_readme, FS_COPYFLAGS_MOVE, &ri) == FS_FILE_NOTSUPPORTED,
                "FS_COPYFLAGS_MOVE returns FS_FILE_NOTSUPPORTED");
    EXPECT_TRUE(p->get_file_w(remote_readme, local_readme, FS_COPYFLAGS_RESUME, &ri) == FS_FILE_NOTSUPPORTED,
                "FS_COPYFLAGS_RESUME returns FS_FILE_NOTSUPPORTED");
    EXPECT_TRUE(p->get_file("a", "b", 0, &ri) == FS_FILE_NOTSUPPORTED,
                "ANSI FsGetFile stub returns FS_FILE_NOTSUPPORTED");

    /* Non-existent remote file -> FS_FILE_NOTFOUND */
    WCHAR remote_missing[MAX_PATH * 2], local_missing[MAX_PATH];
    swprintf_s(remote_missing, _countof(remote_missing), L"%ls\\no_such.txt", data_path);
    swprintf_s(local_missing, _countof(local_missing), L"%ls\\no_such.txt", dir);
    EXPECT_TRUE(p->get_file_w(remote_missing, local_missing, 0, &ri) == FS_FILE_NOTFOUND &&
                GetFileAttributesW(local_missing) == INVALID_FILE_ATTRIBUTES,
                "Missing snapshot file returns FS_FILE_NOTFOUND without creating local file");

    /* Recursive folder copy (simulating Total Commander copying the "sub" folder and all its contents) */
    WCHAR remote_sub[MAX_PATH * 2], local_sub[MAX_PATH];
    swprintf_s(remote_sub, _countof(remote_sub), L"%ls\\sub", data_path);
    swprintf_s(local_sub, _countof(local_sub), L"%ls\\copied_sub", dir);
    int copied_dirs = 0, copied_files = 0;
    EXPECT_TRUE(tc_copy_folder_recursive(p, remote_sub, local_sub, &copied_dirs, &copied_files),
                "Recursive folder copy via FsFindFirstW + FsGetFileW succeeds");
    EXPECT_TRUE(copied_dirs == 2 && copied_files == 3,
                "Copied 'sub', 'sub\\sub2', 'inner.txt', 'deep.txt' and 'binary.dat'");
    WCHAR deep_local[MAX_PATH], inner_local[MAX_PATH];
    swprintf_s(inner_local, _countof(inner_local), L"%ls\\inner.txt", local_sub);
    swprintf_s(deep_local, _countof(deep_local), L"%ls\\sub2\\deep.txt", local_sub);
    EXPECT_TRUE(GetFileAttributesW(inner_local) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW(deep_local) != INVALID_FILE_ATTRIBUTES,
                "Extracted nested files exist on disk");

    WCHAR binary_local[MAX_PATH];
    swprintf_s(binary_local, _countof(binary_local), L"%ls\\sub2\\binary.dat", local_sub);
    EXPECT_TRUE(verify_pattern_file(binary_local, 70000), "Binary file inside the copied folder is intact");
    DeleteFileW(binary_local);
    DeleteFileW(deep_local);
    DeleteFileW(inner_local);
    WCHAR sub2_local[MAX_PATH];
    swprintf_s(sub2_local, _countof(sub2_local), L"%ls\\sub2", local_sub);
    RemoveDirectoryW(sub2_local);
    RemoveDirectoryW(local_sub);
    DeleteFileW(local_readme);
}

/* Deterministic binary payload used by the fixture (0x00, 0x0A, 0x0D and 0x1A included) */
static unsigned char pattern_byte(unsigned long i) {
    return (unsigned char)((i * 7u + i / 251u) & 0xFFu);
}

static BOOL verify_pattern_file(const WCHAR* path, DWORD size) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = TRUE;
    DWORD pos = 0, got = 0;
    unsigned char buf[4096];
    while (ok && ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0) {
        for (DWORD i = 0; ok && i < got; ++i) ok = (buf[i] == pattern_byte(pos + i));
        pos += got;
    }
    CloseHandle(h);
    return ok && pos == size;
}

static BOOL file_has_text(const WCHAR* path, const char* text) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    char buf[64] = {0};
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, NULL) && got == strlen(text) && memcmp(buf, text, got) == 0;
    CloseHandle(h);
    return ok;
}

static int count_partial_files(const WCHAR* dir) {
    WCHAR pattern[MAX_PATH];
    swprintf_s(pattern, MAX_PATH, L"%ls\\~rp*.tmp", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do { n++; } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

/* Copies the first `segments` backslash-separated components of a virtual path ("\A\B\C", 2 -> "\A\B") */
static void virtual_path_prefix(const WCHAR* path, int segments, WCHAR* out, size_t cap) {
    size_t n = 0;
    int seen = 0;
    for (; path[n] != L'\0' && n + 1 < cap; ++n) {
        if (path[n] == L'\\' && ++seen > segments) break;
        out[n] = path[n];
    }
    out[n] = L'\0';
}

/* FsGetFileW edge cases: data fidelity, failure atomicity, argument validation, abort, password flows */
static void test_e2e_extraction_edge_cases(const Plugin* p, const WCHAR* dir, const WCHAR* data_path) {
    const int saved_prompts = g_e2e_pwd_prompts, saved_dialogs = g_e2e_msg_dialogs;
    const int saved_logs = g_e2e_error_logs, saved_mode = g_e2e_pwd_mode;
    RemoteInfo ri = {5, 0, {0x802D2000, 0x01D5EF01}, FILE_ATTRIBUTE_READONLY};
    WCHAR remote[MAX_PATH * 2], local[MAX_PATH], prefix[MAX_PATH * 2];

    /* Binary fidelity and mtime preservation */
    RemoteInfo ri_bin = {70000, 0, {0x802D2000, 0x01D5EF01}, 0};
    swprintf_s(remote, _countof(remote), L"%ls\\sub\\sub2\\binary.dat", data_path);
    swprintf_s(local, _countof(local), L"%ls\\bin.dat", dir);
    DeleteFileW(local);
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri_bin) == FS_FILE_OK && verify_pattern_file(local, 70000),
                "Binary file (0x00/0x0A/0x0D/0x1A) is extracted byte for byte");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    EXPECT_TRUE(GetFileAttributesExW(local, GetFileExInfoStandard, &fad) &&
                fad.ftLastWriteTime.dwLowDateTime == ri_bin.LastWriteTime.dwLowDateTime &&
                fad.ftLastWriteTime.dwHighDateTime == ri_bin.LastWriteTime.dwHighDateTime,
                "LastWriteTime from RemoteInfoStruct is applied to the extracted file");

    /* A failed overwrite must leave the previous file untouched */
    swprintf_s(remote, _countof(remote), L"%ls\\no_such.bin", data_path);
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_NOTFOUND &&
                verify_pattern_file(local, 70000), "Missing remote file does not destroy the existing local file");

    /* MOVE is refused even together with OVERWRITE and never touches the target */
    swprintf_s(remote, _countof(remote), L"%ls\\readme.txt", data_path);
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_MOVE | FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_NOTSUPPORTED &&
                verify_pattern_file(local, 70000), "MOVE|OVERWRITE -> FS_FILE_NOTSUPPORTED, target untouched");

    /* Local-side failures map to FS_FILE_WRITEERROR without popups */
    EXPECT_TRUE(p->get_file_w(remote, (WCHAR*)dir, FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_WRITEERROR,
                "A directory as LocalName -> FS_FILE_WRITEERROR");
    swprintf_s(local, _countof(local), L"%ls\\no_such_subdir\\x.txt", dir);
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_WRITEERROR,
                "Non-existent local directory -> FS_FILE_WRITEERROR");
    EXPECT_TRUE(g_e2e_msg_dialogs == saved_dialogs, "Local-side failures do not raise Restic error popups");

    /* RemoteInfoStruct variants */
    swprintf_s(local, _countof(local), L"%ls\\noinfo.txt", dir);
    DeleteFileW(local);
    EXPECT_TRUE(p->get_file_w(remote, local, 0, NULL) == FS_FILE_OK && file_has_text(local, "xxxxx"),
                "ri == NULL is tolerated");
    RemoteInfo ri_unknown = {5, 0, {0xFFFFFFFE, 0xFFFFFFFF}, 0};
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri_unknown) == FS_FILE_OK &&
                GetFileAttributesExW(local, GetFileExInfoStandard, &fad) &&
                fad.ftLastWriteTime.dwHighDateTime != 0xFFFFFFFF,
                "The 'unknown time' marker is not written to the file");
    RemoteInfo ri_dir = {0, 0, {0, 0}, FILE_ATTRIBUTE_DIRECTORY};
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri_dir) == FS_FILE_NOTSUPPORTED,
                "Directories are never extracted through FsGetFileW");
    SetFileAttributesW(local, FILE_ATTRIBUTE_READONLY);
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_EXISTS, "Read-only target reported as existing");
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_OK &&
                (GetFileAttributesW(local) & FILE_ATTRIBUTE_READONLY) == 0,
                "OVERWRITE replaces a read-only target");
    DeleteFileW(local);

    /* Invalid remote names never reach Restic */
    WCHAR* bad_remote[6];
    WCHAR snap_level[MAX_PATH * 2], alias_level[MAX_PATH * 2], no_alias[] = L"\\NoSuchAlias\\x\\y";
    virtual_path_prefix(data_path, 2, snap_level, _countof(snap_level));
    virtual_path_prefix(data_path, 1, alias_level, _countof(alias_level));
    swprintf_s(prefix, _countof(prefix), L"\\MainRepo\\not-a-snapshot\\file");
    bad_remote[0] = L"\\";
    bad_remote[1] = alias_level;
    bad_remote[2] = snap_level;
    bad_remote[3] = no_alias;
    bad_remote[4] = prefix;
    bad_remote[5] = L"";
    swprintf_s(local, _countof(local), L"%ls\\never.txt", dir);
    for (int i = 0; i < 6; ++i) {
        g_tests_run++;
        DeleteFileW(local);
        if (p->get_file_w(bad_remote[i], local, 0, &ri) != FS_FILE_NOTFOUND ||
            GetFileAttributesW(local) != INVALID_FILE_ATTRIBUTES) {
            printf("[FAIL] %s:%d: invalid remote name #%d must give FS_FILE_NOTFOUND\n", __FUNCTION__, __LINE__, i);
            g_tests_failed++;
        }
    }
    EXPECT_TRUE(p->get_file_w(NULL, local, 0, &ri) == FS_FILE_NOTFOUND &&
                p->get_file_w(remote, NULL, 0, &ri) == FS_FILE_NOTFOUND && g_e2e_pwd_prompts == saved_prompts,
                "NULL arguments are rejected without prompting");

    /* ESC: before the transfer, and in the middle of it (with and without an existing target) */
    swprintf_s(local, _countof(local), L"%ls\\esc.bin", dir);
    DeleteFileW(local);
    g_e2e_force_abort = TRUE;
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_USERABORT &&
                GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES, "ESC at the start -> FS_FILE_USERABORT");
    g_e2e_force_abort = FALSE;
    RemoteInfo ri_big = {100000, 0, {0x802D2000, 0x01D5EF01}, 0};
    swprintf_s(remote, _countof(remote), L"%ls\\big.bin", data_path);
    g_e2e_abort_after_start = TRUE;
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri_big) == FS_FILE_USERABORT &&
                GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES && count_partial_files(dir) == 0,
                "ESC in the middle of a transfer leaves neither target nor temporary file");
    swprintf_s(local, _countof(local), L"%ls\\bin.dat", dir);
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri_big) == FS_FILE_USERABORT &&
                verify_pattern_file(local, 70000) && count_partial_files(dir) == 0,
                "ESC during an overwrite keeps the previous file intact");
    g_e2e_abort_after_start = FALSE;
    DeleteFileW(local);

    /* Password flows on a repository whose password is not cached yet */
    swprintf_s(remote, _countof(remote), L"\\ExtractRepo%ls\\readme.txt", data_path + wcslen(L"\\MainRepo"));
    swprintf_s(local, _countof(local), L"%ls\\slot.txt", dir);
    g_e2e_pwd_mode = 4; /* user cancels the password dialog */
    g_e2e_pwd_prompts = 0;
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_USERABORT && g_e2e_pwd_prompts == 1 &&
                g_e2e_msg_dialogs == saved_dialogs, "Cancelled password dialog -> FS_FILE_USERABORT, no popup");
    g_e2e_pwd_mode = 2; /* wrong password three times */
    g_e2e_pwd_prompts = 0;
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_READERROR && g_e2e_pwd_prompts == 3 &&
                g_e2e_msg_dialogs == saved_dialogs + 1 && GetFileAttributesW(local) == INVALID_FILE_ATTRIBUTES,
                "Three wrong passwords -> FS_FILE_READERROR with one popup and no local file");
    g_e2e_pwd_mode = 0; /* wrong first, correct second */
    g_e2e_pwd_prompts = 0;
    EXPECT_TRUE(p->get_file_w(remote, local, 0, &ri) == FS_FILE_OK && g_e2e_pwd_prompts == 2 &&
                file_has_text(local, "xxxxx"), "Retry after a wrong password extracts the file");
    g_e2e_pwd_prompts = 0;
    EXPECT_TRUE(p->get_file_w(remote, local, FS_COPYFLAGS_OVERWRITE, &ri) == FS_FILE_OK && g_e2e_pwd_prompts == 0,
                "The validated password is cached for the next file of the same copy operation");
    DeleteFileW(local);

    EXPECT_TRUE(count_partial_files(dir) == 0, "No temporary files remain in the destination directory");
    g_e2e_pwd_prompts = saved_prompts;
    g_e2e_msg_dialogs = saved_dialogs;
    g_e2e_error_logs  = saved_logs;
    g_e2e_pwd_mode    = saved_mode;
}

/* Recursively descends the first directory at each depth until the fixture "data" directory is found */
static BOOL descend_to_fixture_data(
    const Plugin* p,
    const WCHAR* current_path,
    int depth,
    WCHAR* out_data_path,
    size_t out_cap
) {
    if (depth > 16) return FALSE;

    WIN32_FIND_DATAW fd;
    HANDLE h = p->find_first_w((WCHAR*)current_path, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;

    WCHAR first_dir[MAX_PATH] = {0};
    BOOL found_data = FALSE;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (wcscmp(fd.cFileName, L"data") == 0) {
                found_data = TRUE;
                break;
            }
            if (first_dir[0] == L'\0') {
                wcsncpy_s(first_dir, MAX_PATH, fd.cFileName, _TRUNCATE);
            }
        }
    } while (p->find_next_w(h, &fd));
    p->find_close(h);

    if (found_data) {
        swprintf_s(out_data_path, out_cap, L"%ls\\data", current_path);
        return TRUE;
    }
    if (first_dir[0] == L'\0') return FALSE;

    WCHAR next_path[MAX_PATH * 2];
    swprintf_s(next_path, _countof(next_path), L"%ls\\%ls", current_path, first_dir);
    return descend_to_fixture_data(p, next_path, depth + 1, out_data_path, out_cap);
}

/* Scenario C: full end-to-end navigation (Level 0 -> Level 1 -> Level 2+, password retry & session) */
/* Returns the FsContentGetSupportedField index of `name`, or -1 */
static int find_content_field(HMODULE module, const char* name) {
    PFN_ContentGetSupportedField get_field =
        (PFN_ContentGetSupportedField)(void*)GetProcAddress(module, "FsContentGetSupportedField");
    if (!get_field) return -1;
    for (int i = 0; i < 64; ++i) {
        char field_name[64] = {0};
        char units[64]      = {0};
        if (get_field(i, field_name, units, (int)sizeof(field_name)) == ft_nomorefields) break;
        if (strcmp(field_name, name) == 0) return i;
    }
    return -1;
}

/* After the Level 1 listing the custom columns are served from the statistics cache (no restic run) */
static void test_e2e_statistics_columns(const Plugin* p_in, WCHAR (*snap_names)[MAX_PATH]) {
    const Plugin p = *p_in;
    PFN_ContentGetValue get_value =
        (PFN_ContentGetValue)(void*)GetProcAddress(p.module, "FsContentGetValue");
    int f_host  = find_content_field(p.module, "hostname");
    int f_time  = find_content_field(p.module, "time");
    int f_files = find_content_field(p.module, "files");
    int f_sid   = find_content_field(p.module, "short_id");
    int f_sum   = find_content_field(p.module, "has_summary");
    EXPECT_TRUE(get_value && f_host >= 0 && f_time >= 0 && f_files >= 0 && f_sid >= 0 && f_sum >= 0,
                "Content fields resolve in the loaded plugin");

    for (size_t i = 0; i < 2; ++i) {
        WCHAR wide_path[MAX_PATH * 2];
        char ansi_path[MAX_PATH * 2] = {0};
        char deep_path[MAX_PATH * 2] = {0};
        swprintf_s(wide_path, _countof(wide_path), L"\\MainRepo\\%ls", snap_names[i]);
        WideCharToMultiByte(CP_ACP, 0, wide_path, -1, ansi_path, (int)sizeof(ansi_path), NULL, NULL);
        snprintf(deep_path, sizeof(deep_path), "%s\\D\\data\\readme.txt", ansi_path);

        char host[128] = {0};
        EXPECT_TRUE(get_value(ansi_path, f_host, 0, host, (int)sizeof(host), 0) == ft_string &&
                        host[0] != '\0',
                    "Snapshot folder exposes the host name recorded by Restic");
        char deep_host[128] = {0};
        EXPECT_TRUE(get_value(deep_path, f_host, 0, deep_host, (int)sizeof(deep_host), 0) == ft_string &&
                        strcmp(host, deep_host) == 0,
                    "A file inside the snapshot inherits the snapshot statistics");

        FILETIME when = {0, 0};
        EXPECT_TRUE(get_value(ansi_path, f_time, 0, &when, (int)sizeof(when), 0) == ft_datetime &&
                        (when.dwHighDateTime != 0 || when.dwLowDateTime != 0),
                    "Snapshot time is published as a FILETIME");

        char short_id[16] = {0};
        char expected_id[16] = {0};
        const WCHAR* open = wcschr(snap_names[i], L'[');
        EXPECT_TRUE(open != NULL, "Snapshot folder name carries the short ID");
        for (int c = 0; c < 8 && open[1 + c] != L']' && open[1 + c] != L'\0'; ++c) {
            expected_id[c] = (char)open[1 + c];
        }
        EXPECT_TRUE(get_value(ansi_path, f_sid, 0, short_id, (int)sizeof(short_id), 0) == ft_string &&
                        strcmp(short_id, expected_id) == 0,
                    "The cached record is the one of the folder (short ID matches)");

        LONGLONG files = -1;
        int files_type = get_value(ansi_path, f_files, 0, &files, (int)sizeof(files), 0);
        int has_sum    = 0;
        get_value(ansi_path, f_sum, 0, &has_sum, (int)sizeof(has_sum), 0);
        EXPECT_TRUE(has_sum ? (files_type == ft_numeric_64 && files > 0) : (files_type == ft_fieldempty),
                    "File count is published exactly when Restic stored a summary");
    }

    char other[128] = {0};
    char other_path[MAX_PATH * 2] = {0};
    WCHAR other_wide[MAX_PATH * 2];
    swprintf_s(other_wide, _countof(other_wide), L"\\SecondRepo\\%ls", snap_names[0]);
    WideCharToMultiByte(CP_ACP, 0, other_wide, -1, other_path, (int)sizeof(other_path), NULL, NULL);
    EXPECT_TRUE(get_value(other_path, f_host, 0, other, (int)sizeof(other), 0) == ft_fieldempty,
                "A repository that was never listed has no statistics until a snapshot folder is entered");
}

/*
 * Cold start: Total Commander can jump straight into a snapshot folder (address bar, Ctrl+D,
 * history) without ever listing \<Alias>. The plugin then runs one `restic snapshots --json`
 * after the directory listing succeeded, so the columns are filled anyway.
 */
static void test_e2e_cold_start_statistics(const Plugin* p_in, const WCHAR* snapshot_name) {
    const Plugin p = *p_in;
    PFN_ContentGetValue get_value =
        (PFN_ContentGetValue)(void*)GetProcAddress(p.module, "FsContentGetValue");
    int f_host = find_content_field(p.module, "hostname");
    EXPECT_TRUE(get_value && f_host >= 0, "Content fields resolve in the loaded plugin");

    char path_a[MAX_PATH * 2] = {0};
    char host[128] = {0};
    WCHAR path_w[MAX_PATH * 2];
    swprintf_s(path_w, _countof(path_w), L"\\ColdRepo\\%ls", snapshot_name);
    WideCharToMultiByte(CP_ACP, 0, path_w, -1, path_a, (int)sizeof(path_a), NULL, NULL);
    EXPECT_TRUE(get_value(path_a, f_host, 0, host, (int)sizeof(host), 0) == ft_fieldempty,
                "ColdRepo starts cold (no statistics before its level 2 is listed)");

    /* Enter the snapshot folder directly: the listing runs `restic ls`, the cache fill runs
       `restic snapshots` a second time with the password that just worked */
    g_e2e_pwd_mode    = 1;
    g_e2e_pwd_prompts = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = p.find_first_w(path_w, &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "A snapshot folder can be listed without listing its alias level");
    if (h != INVALID_HANDLE_VALUE) {
        p.find_close(h);
    }
    EXPECT_TRUE(g_e2e_pwd_prompts == 1, "Only the directory listing prompts; the statistics run reuses the password");

    host[0] = '\0';
    EXPECT_TRUE(get_value(path_a, f_host, 0, host, (int)sizeof(host), 0) == ft_string && host[0] != '\0',
                "Cold start fills the statistics cache of that repository");
}

/* Statistics are cached per alias: SecondRepo gets its own entry once it has been enumerated */
static void test_e2e_second_repo_columns(const Plugin* p_in, const WCHAR* snapshot_name) {
    const Plugin p = *p_in;
    PFN_ContentGetValue get_value =
        (PFN_ContentGetValue)(void*)GetProcAddress(p.module, "FsContentGetValue");
    int f_host = find_content_field(p.module, "hostname");
    char path_a[MAX_PATH * 2] = {0};
    WCHAR path_w[MAX_PATH * 2];
    char host[128] = {0};
    swprintf_s(path_w, _countof(path_w), L"\\SecondRepo\\%ls", snapshot_name);
    WideCharToMultiByte(CP_ACP, 0, path_w, -1, path_a, (int)sizeof(path_a), NULL, NULL);
    EXPECT_TRUE(get_value(path_a, f_host, 0, host, (int)sizeof(host), 0) == ft_string && host[0] != '\0',
                "Enumerating a second repository fills its own statistics entry");
}

/* Adds the optional UNC-share repository (created by test_restic_cli.exe) to the E2E INI text */
static BOOL append_unc_repo_to_ini(char* ini_text, size_t capacity, int* ini_len) {
    WCHAR repo_abs[MAX_PATH] = {0}, config_path[MAX_PATH] = {0};
    GetFullPathNameW(L"tmp\\test_fixture\\repo_unc", MAX_PATH, repo_abs, NULL);
    swprintf_s(config_path, _countof(config_path), L"%ls\\config", repo_abs);
    if (GetFileAttributesW(config_path) == INVALID_FILE_ATTRIBUTES) return FALSE;

    char repo_a[MAX_PATH] = {0};
    WideCharToMultiByte(CP_ACP, 0, repo_abs, -1, repo_a, sizeof(repo_a), NULL, NULL);
    *ini_len += snprintf(ini_text + *ini_len, capacity - (size_t)*ini_len, "UncRepo=%s\r\n", repo_a);
    return TRUE;
}

/*
 * A backup started from a network share has a root node named "\\host\share". It is shown as a
 * folder whose name uses full-width solidus characters and must navigate and extract through the
 * real entry points. The repository is created by test_restic_cli.exe (skipped when absent).
 */
static void test_e2e_unc_share(const Plugin* p_in) {
    const Plugin p = *p_in;
    WIN32_FIND_DATAW fd;
    WCHAR data_abs[MAX_PATH] = {0};
    GetFullPathNameW(L"tmp\\test_fixture\\data", MAX_PATH, data_abs, NULL);

    g_e2e_pwd_mode    = 1;
    g_e2e_pwd_prompts = 0;
    HANDLE h = p.find_first_w(L"\\UncRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "The UNC repository lists its snapshot");
    WCHAR snap[MAX_PATH] = {0};
    do {
        if (wcsstr(fd.cFileName, L"restic_stats") == NULL) {
            wcsncpy_s(snap, MAX_PATH, fd.cFileName, _TRUNCATE);
            break;
        }
    } while (p.find_next_w(h, &fd));
    p.find_close(h);

    WCHAR path[MAX_PATH * 4];
    swprintf_s(path, _countof(path), L"\\UncRepo\\%ls", snap);
    h = p.find_first_w(path, &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "The snapshot root of a UNC backup is not empty");
    WCHAR volume[MAX_PATH] = {0};
    do {
        if (wcsstr(fd.cFileName, L"restic_stats") == NULL) {
            wcsncpy_s(volume, MAX_PATH, fd.cFileName, _TRUNCATE);
            break;
        }
    } while (p.find_next_w(h, &fd));
    EXPECT_TRUE(volume[0] == 0xFF3C && volume[1] == 0xFF3C && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0,
                "The UNC volume is a folder named with full-width solidus characters");
    p.find_close(h);

    swprintf_s(path, _countof(path), L"\\UncRepo\\%ls\\%ls%ls", snap, volume, data_abs + 2);
    h = p.find_first_w(path, &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "The backed up directory below the UNC volume can be opened");
    BOOL saw_readme = FALSE;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L"readme.txt") == 0) saw_readme = TRUE;
        } while (p.find_next_w(h, &fd));
        p.find_close(h);
    }
    EXPECT_TRUE(saw_readme, "readme.txt is listed below the UNC volume");

    WCHAR remote[MAX_PATH * 4], local[MAX_PATH];
    swprintf_s(remote, _countof(remote), L"%ls\\readme.txt", path);
    GetFullPathNameW(L"tmp\\test_fixture\\unc_dll_readme.txt", MAX_PATH, local, NULL);
    DeleteFileW(local);
    RemoteInfo ri = {5, 0, {0, 0}, FILE_ATTRIBUTE_READONLY};
    EXPECT_TRUE(p.get_file_w(remote, local, 0, &ri) == FS_FILE_OK, "A file below the UNC volume is extracted");
    WIN32_FILE_ATTRIBUTE_DATA fad;
    EXPECT_TRUE(GetFileAttributesExW(local, GetFileExInfoStandard, &fad) && fad.nFileSizeLow == 5,
                "The extracted file has the original size");
    DeleteFileW(local);
}

static void test_live_end_to_end_navigation(void) {
    if (GetFileAttributesW(L"tmp\\restic.exe") == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(L"tmp\\test_fixture\\repo\\config") == INVALID_FILE_ATTRIBUTES) {
        printf("[SKIP] tmp\\restic.exe or tmp\\test_fixture\\repo not found: E2E DLL test skipped.\n");
        return;
    }

    WCHAR restic_abs[MAX_PATH] = {0}, repo_abs[MAX_PATH] = {0};
    GetFullPathNameW(L"tmp\\restic.exe", MAX_PATH, restic_abs, NULL);
    GetFullPathNameW(L"tmp\\test_fixture\\repo", MAX_PATH, repo_abs, NULL);

    WCHAR dir[MAX_PATH], ini[MAX_PATH];
    EXPECT_TRUE(make_unique_dir(L"restic_dll_e2e", dir, MAX_PATH), "Create E2E plugin directory");
    swprintf_s(ini, MAX_PATH, L"%ls\\restic_plugin.ini", dir);

    char restic_a[MAX_PATH] = {0}, repo_a[MAX_PATH] = {0}, ini_text[6144] = {0};
    WideCharToMultiByte(CP_ACP, 0, restic_abs, -1, restic_a, sizeof(restic_a), NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, repo_abs, -1, repo_a, sizeof(repo_a), NULL, NULL);
    char long_alias[256];
    memset(long_alias, 'L', 250);
    long_alias[250] = '\0';
    int ini_len = snprintf(
        ini_text,
        sizeof(ini_text),
        "[Settings]\r\nResticPath=%s\r\n[Repositories]\r\nMainRepo=%s\r\nSecondRepo=%s\r\nThirdRepo=%s\r\n"
        "ColdRepo=%s\r\nExtractRepo=%s\r\nMissingRepo=C:\\no_such_restic_repo_999\r\n%s=C:\\no_such_restic_repo_999\r\n",
        restic_a,
        repo_a,
        repo_a,
        repo_a,
        repo_a,
        repo_a,
        long_alias
    );
    for (int i = 1; i <= 10; ++i) { /* More aliases than session slots (8) */
        ini_len += snprintf(ini_text + ini_len, sizeof(ini_text) - (size_t)ini_len, "Slot%02d=%s\r\n", i, repo_a);
    }
    const BOOL have_unc = append_unc_repo_to_ini(ini_text, sizeof(ini_text), &ini_len);
    EXPECT_TRUE(ini_len > 0 && (size_t)ini_len < sizeof(ini_text), "E2E INI fits its buffer");
    EXPECT_TRUE(write_file(ini, ini_text), "Write E2E INI");

    Plugin p;
    EXPECT_TRUE(load_plugin_copy(dir, &p), "Load plugin copy for E2E");
    EXPECT_TRUE(p.init_w(42, (void*)e2e_progress_proc, (void*)e2e_log_proc, (void*)e2e_request_proc) == 0,
                "Register Total Commander callbacks");

    /* 1. Level 1 (\MainRepo): wrong password on first prompt -> automatic retry -> 2 snapshots listed */
    g_e2e_pwd_mode    = 0;
    g_e2e_pwd_prompts = 0;
    g_e2e_msg_dialogs = 0;
    g_e2e_error_logs  = 0;

    WIN32_FIND_DATAW fd;
    HANDLE h = p.find_first_w(L"\\MainRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Level 1 snapshot enumeration succeeds after password retry");
    EXPECT_TRUE(g_e2e_pwd_prompts == 2, "Prompted twice (initial + 1 retry after wrong password)");
    EXPECT_TRUE(wcsstr(g_e2e_last_prompt, L"Wrong password") != NULL, "Retry prompt tells the user the password was wrong");
    EXPECT_TRUE(g_e2e_msg_dialogs == 0, "No error dialog when retry succeeds");

    WCHAR latest_snap[MAX_PATH] = {0};
    WCHAR snap_names[2][MAX_PATH] = {{0}};
    size_t snap_count = 0;
    BOOL saw_artificial = FALSE;
    do {
        if (wcsstr(fd.cFileName, L"restic_stats") != NULL) saw_artificial = TRUE;
        if (snap_count < 2) wcsncpy_s(snap_names[snap_count], MAX_PATH, fd.cFileName, _TRUNCATE);
        snap_count++;
        wcsncpy_s(latest_snap, MAX_PATH, fd.cFileName, _TRUNCATE);
    } while (p.find_next_w(h, &fd));
    p.find_close(h);
    EXPECT_TRUE(snap_count == 2, "Both fixture snapshots returned at Level 1");
    EXPECT_TRUE(!saw_artificial, "The listing contains no artificial statistics entry");

    test_e2e_statistics_columns(&p, snap_names);
    test_e2e_cold_start_statistics(&p, snap_names[0]);

    /* 2. Level 2+ (\MainRepo\<snap>\...): session password cached in RAM (0 additional prompts) */
    g_e2e_pwd_prompts = 0;
    WCHAR snap_root[MAX_PATH * 2], data_path[MAX_PATH * 2];
    swprintf_s(snap_root, _countof(snap_root), L"\\MainRepo\\%ls", latest_snap);
    EXPECT_TRUE(descend_to_fixture_data(&p, snap_root, 0, data_path, _countof(data_path)),
                "Descend snapshot directory tree down to fixture data folder");

    test_e2e_stats_report(&p, dir, snap_root, data_path);

    h = p.find_first_w(data_path, &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "List data directory inside snapshot");
    BOOL saw_readme = FALSE, saw_empty_dir = FALSE;
    do {
        if (wcscmp(fd.cFileName, L"readme.txt") == 0 && fd.nFileSizeLow == 5) saw_readme = TRUE;
        if (wcscmp(fd.cFileName, L"empty_dir") == 0 && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            saw_empty_dir = TRUE;
        }
    } while (p.find_next_w(h, &fd));
    p.find_close(h);
    EXPECT_TRUE(saw_readme && saw_empty_dir, "data folder contains readme.txt (5 B) and empty_dir");

    /* Empty directory inside the snapshot: nothing to list */
    WCHAR empty_path[MAX_PATH * 2];
    swprintf_s(empty_path, _countof(empty_path), L"%ls\\empty_dir", data_path);
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(empty_path, &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_NO_MORE_FILES,
                "An empty snapshot directory is reported as empty");

    /* 2b. File extraction via FsGetFileW + recursive directory copy (as Total Commander does on F5) */
    test_e2e_file_and_folder_extraction(&p, dir, data_path);
    test_e2e_extraction_edge_cases(&p, dir, data_path);

    /* Non-existent directory inside snapshot -> ERROR_PATH_NOT_FOUND, no error popup */
    WCHAR missing_sub[MAX_PATH * 2];
    swprintf_s(missing_sub, _countof(missing_sub), L"%ls\\does_not_exist", data_path);
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(missing_sub, &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_PATH_NOT_FOUND, "Missing snapshot path returns ERROR_PATH_NOT_FOUND");
    EXPECT_TRUE(g_e2e_pwd_prompts == 0 && g_e2e_msg_dialogs == 0,
                "All navigations within MainRepo reused the cached RAM password with no popups");

    /* 3. Repositories keep independent sessions: SecondRepo prompts once, MainRepo is NOT asked again */
    g_e2e_pwd_mode = 1;
    h = p.find_first_w(L"\\SecondRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Level 1 on SecondRepo succeeds");
    p.find_close(h);
    EXPECT_TRUE(g_e2e_pwd_prompts == 1, "First visit of another repository prompts exactly once");
    h = p.find_first_w(L"\\MainRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Back to MainRepo");
    p.find_close(h);
    h = p.find_first_w(L"\\SecondRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "And again SecondRepo");
    p.find_close(h);
    EXPECT_TRUE(g_e2e_pwd_prompts == 1, "Alternating between two panels' repositories never re-prompts");

    test_e2e_second_repo_columns(&p, snap_names[0]);
    if (have_unc) {
        test_e2e_unc_share(&p);
    } else {
        printf("[SKIP] tmp\\test_fixture\\repo_unc not found: UNC share E2E skipped.\n");
    }

    /* 4. Exhausting all 3 password attempts returns ERROR_ACCESS_DENIED and shows an error dialog */
    g_e2e_pwd_mode    = 2;
    g_e2e_pwd_prompts = 0;
    g_e2e_msg_dialogs = 0;
    g_e2e_error_logs  = 0;
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(L"\\ThirdRepo", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_ACCESS_DENIED, "3 wrong passwords -> ERROR_ACCESS_DENIED");
    EXPECT_TRUE(g_e2e_pwd_prompts == 3, "Asked password 3 times before giving up");
    EXPECT_TRUE(g_e2e_msg_dialogs == 1 && g_e2e_error_logs == 1, "Notified user and log after password failure");
    /* A wrong password must not stay cached: the next visit prompts again (and succeeds now) */
    g_e2e_pwd_mode    = 1;
    g_e2e_pwd_prompts = 0;
    h = p.find_first_w(L"\\ThirdRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE && g_e2e_pwd_prompts == 1, "Rejected password was not cached");
    p.find_close(h);

    /* 4b. Empty password and cancelled dialog: ERROR_CANCELLED, no popup, nothing cached */
    g_e2e_msg_dialogs = 0;
    for (int mode = 3; mode <= 4; ++mode) {
        g_e2e_pwd_mode    = mode;
        g_e2e_pwd_prompts = 0;
        SetLastError(0);
        EXPECT_TRUE(p.find_first_w(L"\\Slot01", &fd) == INVALID_HANDLE_VALUE &&
                    GetLastError() == ERROR_CANCELLED, "Empty/cancelled password -> ERROR_CANCELLED");
        EXPECT_TRUE(g_e2e_pwd_prompts == 1 && g_e2e_msg_dialogs == 0, "Single prompt and no error dialog");
    }
    g_e2e_pwd_mode    = 1;
    g_e2e_pwd_prompts = 0;
    h = p.find_first_w(L"\\Slot01", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE && g_e2e_pwd_prompts == 1, "Nothing was cached after empty/cancelled input");
    p.find_close(h);

    /* 4c. Session table has 8 slots: visiting 10 repositories recycles the oldest ones */
    g_e2e_pwd_prompts = 0;
    for (int i = 2; i <= 10; ++i) {
        WCHAR slot_path[32];
        swprintf_s(slot_path, _countof(slot_path), L"\\Slot%02d", i);
        h = p.find_first_w(slot_path, &fd);
        EXPECT_TRUE(h != INVALID_HANDLE_VALUE, "Slot repository listed");
        p.find_close(h);
    }
    EXPECT_TRUE(g_e2e_pwd_prompts == 9, "Each new repository prompted once");
    g_e2e_pwd_prompts = 0;
    h = p.find_first_w(L"\\Slot10", &fd);
    p.find_close(h);
    EXPECT_TRUE(g_e2e_pwd_prompts == 0, "Most recent repository still cached");
    h = p.find_first_w(L"\\Slot01", &fd);
    p.find_close(h);
    EXPECT_TRUE(g_e2e_pwd_prompts == 1, "Oldest session was evicted and requires a new password (no crash, no corruption)");

    /* 5. Non-existent repository (\MissingRepo) -> exit code 10 -> ERROR_PATH_NOT_FOUND + dialog */
    g_e2e_pwd_mode    = 1;
    g_e2e_msg_dialogs = 0;
    g_e2e_error_logs  = 0;
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(L"\\MissingRepo", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_PATH_NOT_FOUND, "Missing repository returns ERROR_PATH_NOT_FOUND");
    EXPECT_TRUE(g_e2e_msg_dialogs == 1 && g_e2e_error_logs == 1, "Missing repository notifies user and log");
    /* Unvalidated password for a repository that failed to open is not kept */
    g_e2e_pwd_prompts = 0;
    p.find_first_w(L"\\MissingRepo", &fd);
    EXPECT_TRUE(g_e2e_pwd_prompts == 1, "Password of an unreachable repository is not cached");

    /* 5b. A 250-character alias plus a long Restic message must not overflow any message buffer */
    WCHAR long_path[300] = L"\\";
    for (int i = 0; i < 250; ++i) long_path[1 + i] = L'L';
    long_path[251] = L'\0';
    g_e2e_msg_dialogs = 0;
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(long_path, &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_PATH_NOT_FOUND && g_e2e_msg_dialogs == 1,
                "Very long alias is reported without crashing");

    /* 6. Pressing ESC in Total Commander (ProgressProc returns 1) cancels without error dialog */
    g_e2e_pwd_mode       = 1;
    g_e2e_force_abort    = TRUE;
    g_e2e_progress_calls = 0;
    g_e2e_msg_dialogs    = 0;
    g_e2e_progress_target[0] = L'\0';
    SetLastError(0);
    EXPECT_TRUE(p.find_first_w(L"\\SecondRepo", &fd) == INVALID_HANDLE_VALUE &&
                GetLastError() == ERROR_CANCELLED, "User abort via ProgressProc returns ERROR_CANCELLED");
    EXPECT_TRUE(g_e2e_progress_calls > 0 && g_e2e_msg_dialogs == 0,
                "ProgressProc was polled and no error dialog was shown on user cancel");
    EXPECT_TRUE(g_e2e_progress_percent == 0, "Progress is reported as indeterminate (0 %)");
    EXPECT_TRUE(wcsstr(g_e2e_progress_target, repo_abs) == NULL && wcsstr(g_e2e_progress_target, L"SecondRepo") != NULL,
                "Progress dialog shows the alias, never the repository URL (it may contain credentials)");
    g_e2e_force_abort = FALSE;
    /* ESC does not discard a valid password */
    g_e2e_pwd_prompts = 0;
    h = p.find_first_w(L"\\SecondRepo", &fd);
    EXPECT_TRUE(h != INVALID_HANDLE_VALUE && g_e2e_pwd_prompts == 0, "Password survives a user abort");
    p.find_close(h);

    /* 7. Concurrent listings from several threads (TC may call the plugin from worker threads) */
    {
        enum { THREADS = 6 };
        HANDLE threads[THREADS];
        MtJob jobs[THREADS];
        g_e2e_mt_failures = 0;
        for (int i = 0; i < THREADS; ++i) {
            jobs[i].plugin = &p;
            jobs[i].path   = (i % 2) ? L"\\MainRepo" : L"\\SecondRepo";
            threads[i]     = CreateThread(NULL, 0, mt_list_worker, &jobs[i], 0, NULL);
        }
        WaitForMultipleObjects(THREADS, threads, TRUE, 120000);
        for (int i = 0; i < THREADS; ++i) CloseHandle(threads[i]);
        EXPECT_TRUE(g_e2e_mt_failures == 0, "Concurrent listings all succeed (cached sessions, thread-safe)");
    }

    unload_plugin_copy(&p, dir);
    DeleteFileW(ini);
    RemoveDirectoryW(dir);
}

/* Custom columns surface: field enumeration, default view and empty values without cached data */
static void test_content_fields(void) {
    HMODULE m = LoadLibraryW(PLUGIN_DLL);
    EXPECT_TRUE(m != NULL, "Plugin DLL loads for the content-column tests");

    PFN_ContentGetSupportedField get_field =
        (PFN_ContentGetSupportedField)(void*)GetProcAddress(m, "FsContentGetSupportedField");
    PFN_ContentGetValue get_value =
        (PFN_ContentGetValue)(void*)GetProcAddress(m, "FsContentGetValue");
    PFN_ContentGetSupportedFieldFlags get_flags =
        (PFN_ContentGetSupportedFieldFlags)(void*)GetProcAddress(m, "FsContentGetSupportedFieldFlags");
    PFN_ContentGetDefaultSortOrder get_sort =
        (PFN_ContentGetDefaultSortOrder)(void*)GetProcAddress(m, "FsContentGetDefaultSortOrder");
    PFN_ContentGetDefaultView get_view =
        (PFN_ContentGetDefaultView)(void*)GetProcAddress(m, "FsContentGetDefaultView");
    PFN_ContentPluginUnloading unload =
        (PFN_ContentPluginUnloading)(void*)GetProcAddress(m, "FsContentPluginUnloading");
    EXPECT_TRUE(get_field && get_value && get_flags && get_sort && get_view && unload,
                "All content-column entry points resolve");

    /* Enumerate the fields: names must be unique and non-empty, types must be known */
    char names[64][64];
    int count = 0;
    int type  = 0;
    for (; count < 64; ++count) {
        char name[64] = {0};
        char units[64] = {0};
        type = get_field(count, name, units, (int)sizeof(name));
        if (type == ft_nomorefields) break;
        if (strlen(name) == 0) {
            printf("[FAIL] test_content_fields: empty field name at index %d\n", count);
            g_tests_failed++;
            FreeLibrary(m);
            return;
        }
        strncpy_s(names[count], sizeof(names[count]), name, _TRUNCATE);
    }
    g_tests_run++;
    if (count < 10) {
        printf("[FAIL] test_content_fields: only %d fields published\n", count);
        g_tests_failed++;
        FreeLibrary(m);
        return;
    }
    int unique = 1;
    for (int i = 0; i < count && unique; ++i) {
        for (int j = i + 1; j < count; ++j) {
            if (strcmp(names[i], names[j]) == 0) unique = 0;
        }
    }
    EXPECT_TRUE(unique, "Published field names are unique");

    EXPECT_TRUE(get_field(count, NULL, NULL, 0) == ft_nomorefields,
                "Enumeration terminates with ft_nomorefields");
    EXPECT_TRUE(get_field(-1, NULL, NULL, 0) == ft_nomorefields,
                "Negative field index terminates enumeration");
    EXPECT_TRUE(get_flags(-1) == 0 && get_flags(0) == 0,
                "No field is editable or substitutes a file property");

    /* The default view must reference our own fields and match the number of headers */
    /* Total Commander passes one maxlen for all four buffers: all of them must be that large */
    char view_contents[1024] = {0};
    char view_headers[1024]  = {0};
    char view_widths[1024]   = {0};
    char view_options[1024]  = {0};
    EXPECT_TRUE(get_view(view_contents, view_headers, view_widths, view_options,
                         (int)sizeof(view_contents)) != 0,
                "A default custom-columns view is published");
    /*
     * The plugin references its own fields with the "<fs>" self name ("[=<fs>.field]"), the form
     * Total Commander stores in wincmd.ini; hard-coding the display name would break whenever the
     * plugin is registered under a different one.
     */
    EXPECT_TRUE(strstr(view_contents, "[=<fs>.") != NULL,
                "Default view references the plugin content fields by self reference");
    EXPECT_TRUE(strstr(view_contents, "[=restic.") == NULL,
                "Default view does not hard-code a plugin name");
    int content_fields = 0;
    for (const char* p = view_contents; (p = strstr(p, "[=")) != NULL; ++p) ++content_fields;
    int headers = 1;
    for (const char* p = view_headers; (p = strstr(p, "\\n")) != NULL; ++p) ++headers;
    EXPECT_TRUE(content_fields == headers && content_fields >= 3,
                "Default view has one header per field");
    EXPECT_TRUE(strstr(view_widths, ",") != NULL && strstr(view_options, "|") != NULL,
                "Default view provides widths and options");

    /* Values: unknown field, unknown path and unknown snapshot all answer consistently */
    LONGLONG numeric = 0;
    EXPECT_TRUE(get_value(NULL, count, 0, &numeric, (int)sizeof(numeric), 0) == ft_nosuchfield,
                "Out-of-range field index returns ft_nosuchfield");
    EXPECT_TRUE(get_value(NULL, 0, 0, &numeric, (int)sizeof(numeric), 0) == ft_fieldempty,
                "Missing file name returns ft_fieldempty");
    EXPECT_TRUE(get_value("\\NoSuchRepo", 0, 0, &numeric, (int)sizeof(numeric), 0) == ft_fieldempty,
                "Alias row has no statistics");
    EXPECT_TRUE(get_value("\\NoSuchRepo\\2026-10-18_16-28-15_[deadbeef]", 0, 0, &numeric,
                          (int)sizeof(numeric), 0) == ft_fieldempty,
                "Unknown snapshot (no cached data) returns ft_fieldempty");
    EXPECT_TRUE(get_sort(0) == -1 && get_sort(1) == 1,
                "Date sorts descending by default, text ascending");

    unload();
    FreeLibrary(m);
}

/*
 * Unicode content entry points. Total Commander calls the W variants when they are exported
 * (falling back to the ANSI ones only when they are missing), so a Unicode plugin must provide
 * them; this test drives them exactly like Total Commander would and checks the wide text.
 */
static void test_content_unicode_entry_points(void) {
    HMODULE m = LoadLibraryW(PLUGIN_DLL);
    EXPECT_TRUE(m != NULL, "Plugin DLL loads for the Unicode content tests");

    PFN_ContentGetValueW get_value_w =
        (PFN_ContentGetValueW)(void*)GetProcAddress(m, "FsContentGetValueW");
    PFN_ContentGetDefaultViewW get_view_w =
        (PFN_ContentGetDefaultViewW)(void*)GetProcAddress(m, "FsContentGetDefaultViewW");
    PFN_ContentStopGetValueW stop_w =
        (PFN_ContentStopGetValueW)(void*)GetProcAddress(m, "FsContentStopGetValueW");
    PFN_ContentGetSupportedField get_field =
        (PFN_ContentGetSupportedField)(void*)GetProcAddress(m, "FsContentGetSupportedField");
    PFN_ContentPluginUnloading unload =
        (PFN_ContentPluginUnloading)(void*)GetProcAddress(m, "FsContentPluginUnloading");
    EXPECT_TRUE(get_value_w && get_view_w && stop_w && get_field && unload,
                "Unicode content entry points are exported");

    /* The default view is returned as wide text, separated by a literal backslash + n */
    WCHAR contents[512] = {0};
    WCHAR headers[512]  = {0};
    WCHAR widths[512]   = {0};
    WCHAR options[512]  = {0};
    EXPECT_TRUE(get_view_w(contents, headers, widths, options, (int)sizeof(contents)) != 0,
                "Unicode default view is published");
    EXPECT_TRUE(wcsstr(contents, L"[=<fs>.time]") != NULL, "Unicode default view lists the fields");
    EXPECT_TRUE(wcsstr(contents, L"\\n") != NULL, "Unicode default view keeps the literal separator");
    EXPECT_TRUE(wcsstr(headers, L"Date") != NULL && wcschr(widths, L',') != NULL &&
                    wcschr(options, L'|') != NULL,
                "Unicode default view provides headers, widths and options");

    /* Same answer as the ANSI entry point for a path with no cached data */
    LONGLONG numeric = 0;
    EXPECT_TRUE(get_value_w(L"\\NoSuchRepo\\2026-10-18_16-28-15_[deadbeef]", 0, 0, &numeric,
                            (int)sizeof(numeric), 0) == ft_fieldempty,
                "Unicode value of an unknown snapshot is empty");
    EXPECT_TRUE(get_value_w(NULL, 0, 0, &numeric, (int)sizeof(numeric), 0) == ft_fieldempty,
                "Unicode value rejects a NULL path");
    EXPECT_TRUE(get_value_w(L"\\RepoA", (int)1 << 20, 0, &numeric, (int)sizeof(numeric), 0) ==
                    ft_nosuchfield,
                "Unicode value rejects an out-of-range field index");
    EXPECT_TRUE(get_value_w(L"\\RepoA", 0, 0, NULL, (int)sizeof(numeric), 0) == ft_fileerror,
                "Unicode value rejects a NULL buffer");

    /* A wide buffer only large enough for one character must not be overrun */
    WCHAR tiny[2] = {0x1234, 0x5678};
    get_value_w(L"\\RepoA\\2026-10-18_16-28-15_[5e395062]", 1, 0, tiny, (int)sizeof(tiny), 0);
    g_tests_run++; /* Reaching this line without a crash is the assertion */

    stop_w(L"\\RepoA");
    stop_w(NULL);
    g_tests_run++; /* The no-op stop entry points must accept anything */

    unload();
    FreeLibrary(m);
}

int main(void) {
    printf("Running Restic WFX plugin DLL smoke tests...\n");
    if (GetFileAttributesW(PLUGIN_DLL) == INVALID_FILE_ATTRIBUTES) {
        printf("[SKIP] %ls not found: DLL smoke tests skipped.\n", PLUGIN_DLL);
        return 0;
    }

    test_export_surface();
    test_binary_architecture();
    test_content_fields();
    test_content_unicode_entry_points();
    test_primary_ini_next_to_dll();
    test_fallback_ini_from_default_params();
    test_live_end_to_end_navigation();

    if (g_tests_failed == 0) {
        printf("[PASS] All %d assertions succeeded.\n", g_tests_run);
        return 0;
    }
    printf("[FAIL] %d of %d assertions failed.\n", g_tests_failed, g_tests_run);
    return 1;
}
