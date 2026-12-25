#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>
#include "diagnostics.h"

enum { LOG_LIMIT = 5 * 1024 * 1024, LOG_KEEP = 4 * 1024 * 1024 };

static int game_file(wchar_t *path, const wchar_t *name) {
    DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return 0;
    wchar_t *leaf = wcsrchr(path, L'\\');
    if (!leaf || (size_t)(leaf + 1 - path) + wcslen(name) >= MAX_PATH) return 0;
    wcscpy(leaf + 1, name);
    return 1;
}

/* Keep the newest complete lines. Replace the old log only after the new
   contents have been written successfully. The temporary file is transient. */
static int trim_log(HANDLE file, const wchar_t *path, LARGE_INTEGER size) {
    BYTE *data = malloc(LOG_KEEP);
    if (!data) { CloseHandle(file); return 0; }
    wchar_t temp[MAX_PATH];
    LARGE_INTEGER start;
    start.QuadPart = size.QuadPart - LOG_KEEP;
    DWORD read = 0;
    int ok = game_file(temp, L"SplitScreen.log.tmp") &&
        SetFilePointerEx(file, start, NULL, FILE_BEGIN) &&
        ReadFile(file, data, LOG_KEEP, &read, NULL) && read == LOG_KEEP;
    CloseHandle(file);
    if (!ok) { free(data); return 0; }
    BYTE *line = data;
    while (line < data + read && *line != '\n') ++line;
    if (line < data + read) ++line;
    DWORD length = (DWORD)(data + read - line), written = 0;
    HANDLE out = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    ok = out != INVALID_HANDLE_VALUE;
    if (ok) {
        ok = WriteFile(out, line, length, &written, NULL) && written == length &&
             FlushFileBuffers(out);
        CloseHandle(out);
        if (ok) ok = MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) DeleteFileW(temp);
    }
    free(data);
    return ok;
}

void split_log(const char *format, ...) {
    wchar_t path[MAX_PATH];
    if (!game_file(path, L"SplitScreen.log")) return;
    /* Serialize simultaneous US/EU modules and processes using this game folder. */
    uint64_t hash = 14695981039346656037ULL;
    for (const wchar_t *c = path; *c; ++c)
        hash = (hash ^ (unsigned)towlower(*c)) * 1099511628211ULL;
    wchar_t mutex_name[64];
    swprintf(mutex_name, 64, L"Local\\NFSU.SplitScreen.Log.%016llx", (unsigned long long)hash);
    HANDLE mutex = CreateMutexW(NULL, FALSE, mutex_name);
    if (!mutex) return;
    DWORD wait = WaitForSingleObject(mutex, 100);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) { CloseHandle(mutex); return; }

    char message[1024], line[1200];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof message, format, arguments);
    va_end(arguments);
    for (char *p = message; *p; ++p)
        if (*p == '\r' || *p == '\n') *p = ' ';
    SYSTEMTIME now;
    GetLocalTime(&now);
    int length = snprintf(line, sizeof line, "%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu] %s\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
        now.wMilliseconds, GetCurrentProcessId(), message);
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE && length > 0 && length < sizeof line) {
        LARGE_INTEGER size;
        if (!GetFileSizeEx(file, &size)) {
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        } else if (size.QuadPart + length > LOG_LIMIT) {
            int trimmed = trim_log(file, path, size);
            file = trimmed ? CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
        }
        if (file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER zero = {0};
            DWORD written;
            if (SetFilePointerEx(file, zero, NULL, FILE_END))
                WriteFile(file, line, (DWORD)length, &written, NULL);
        }
    }
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
}

void split_log_executable(void) {
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    BYTE *buffer = malloc(64 * 1024);
    BYTE digest[32];
    DWORD bytes;
    int ok = buffer && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0 &&
        BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) >= 0;
    while (ok) {
        if (!ReadFile(file, buffer, 64 * 1024, &bytes, NULL)) { ok = 0; break; }
        if (!bytes) break;
        ok = BCryptHashData(hash, buffer, bytes, 0) >= 0;
    }
    if (ok && BCryptFinishHash(hash, digest, sizeof digest, 0) >= 0) {
        char hex[65];
        for (unsigned i = 0; i < sizeof digest; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
        split_log("Speed.exe SHA-256=%s", hex);
    } else split_log("Cannot calculate executable SHA-256");
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    free(buffer);
    CloseHandle(file);
}
