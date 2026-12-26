// The Linux build's side of platform/linux/include/coop_win_compat.h.
#include "coop_win_compat.h"

#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>

namespace {

std::string Utf8(const wchar_t* s, int len = -1) {
    std::string out;
    for (int i = 0; len < 0 ? s[i] != 0 : i < len; ++i) {
        uint32_t c = (uint32_t)s[i];
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 0x3F));
        else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | ((c >> 6) & 0x3F)), out += (char)(0x80 | (c & 0x3F));
        else
            out += (char)(0xF0 | c >> 18), out += (char)(0x80 | ((c >> 12) & 0x3F)), out += (char)(0x80 | ((c >> 6) & 0x3F)),
                out += (char)(0x80 | (c & 0x3F));
    }
    return out;
}

std::wstring Wide(const char* s, int len) {
    std::wstring out;
    for (int i = 0; i < len;) {
        uint8_t b = (uint8_t)s[i];
        int more = b < 0x80 ? 0 : (b >> 5) == 6 ? 1 : (b >> 4) == 14 ? 2 : (b >> 3) == 30 ? 3 : -1;
        if (more < 0 || i + more >= len) {  // a stray or cut byte: U+FFFD, as Windows gives
            out += (wchar_t)0xFFFD;
            ++i;
            continue;
        }
        uint32_t c = more == 0 ? b : b & (0x3F >> more);
        bool bad = false;
        for (int k = 1; k <= more; ++k) {
            uint8_t t = (uint8_t)s[i + k];
            if ((t & 0xC0) != 0x80) bad = true;
            c = c << 6 | (t & 0x3F);
        }
        if (bad) {
            out += (wchar_t)0xFFFD;
            ++i;
            continue;
        }
        out += (wchar_t)c;
        i += more + 1;
    }
    return out;
}

// "C:\dir\file" has no meaning here; the sources only ever build paths from the program's folder or its arguments
std::string Path(const wchar_t* path) {
    std::string p = Utf8(path);
    for (char& c : p)
        if (c == '\\') c = '/';
    return p;
}

}  // namespace

int MultiByteToWideChar(UINT, DWORD, const char* in, int inLen, wchar_t* out, int outLen) {
    if (inLen < 0) inLen = (int)strlen(in) + 1;
    std::wstring w = Wide(in, inLen);
    if (!out || outLen == 0) return (int)w.size();
    if ((int)w.size() > outLen) return 0;
    wmemcpy(out, w.data(), w.size());
    return (int)w.size();
}

int WideCharToMultiByte(UINT, DWORD, const wchar_t* in, int inLen, char* out, int outLen, const char*, BOOL*) {
    if (inLen < 0) inLen = (int)wcslen(in) + 1;
    std::string u = Utf8(in, inLen);
    if (!out || outLen == 0) return (int)u.size();
    if ((int)u.size() > outLen) return 0;
    memcpy(out, u.data(), u.size());
    return (int)u.size();
}

WORD GetUserDefaultUILanguage() {
    // the primary language ids of Windows for the languages the mod speaks (common/lib/i18n)
    static const struct {
        const char* code;
        WORD id;
    } known[] = {{"ru", 0x19}, {"uk", 0x22}, {"pl", 0x15}, {"de", 0x07}, {"fr", 0x0C}, {"es", 0x0A},
                 {"pt", 0x16}, {"tr", 0x1F}, {"id", 0x21}, {"zh", 0x04}};
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"})
        if (const char* v = getenv(name); v && *v) {
            for (const auto& k : known)
                if (!strncmp(v, k.code, 2)) return (WORD)(0x0400 | k.id);
            break;
        }
    return 0x0409;
}

void GetSystemTimeAsFileTime(FILETIME* out) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t t = (uint64_t)ts.tv_sec * 10000000ull + (uint64_t)ts.tv_nsec / 100 + 116444736000000000ull;
    out->dwLowDateTime = (DWORD)t;
    out->dwHighDateTime = (DWORD)(t >> 32);
}

void GetLocalTime(SYSTEMTIME* out) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm local{};
    localtime_r(&ts.tv_sec, &local);
    out->wYear = (WORD)(local.tm_year + 1900), out->wMonth = (WORD)(local.tm_mon + 1), out->wDayOfWeek = (WORD)local.tm_wday;
    out->wDay = (WORD)local.tm_mday, out->wHour = (WORD)local.tm_hour, out->wMinute = (WORD)local.tm_min;
    out->wSecond = (WORD)local.tm_sec, out->wMilliseconds = (WORD)(ts.tv_nsec / 1000000);
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER* out) {
    out->QuadPart = 1000000000ll;
    return TRUE;
}

BOOL QueryPerformanceCounter(LARGE_INTEGER* out) {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    out->QuadPart = (LONGLONG)ts.tv_sec * 1000000000ll + ts.tv_nsec;
    return TRUE;
}

DWORD GetCurrentThreadId() { return (DWORD)syscall(SYS_gettid); }

// ---- files: a HANDLE is the descriptor plus one, so that neither 0 nor INVALID_HANDLE_VALUE is a file
namespace {
int Fd(HANDLE h) { return (int)(intptr_t)h - 1; }
}  // namespace

HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD, void*, DWORD creation, DWORD flags, HANDLE) {
    std::string p = Path(path);
    int mode = (access & GENERIC_WRITE) ? ((access & GENERIC_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (creation == CREATE_ALWAYS) mode |= O_CREAT | O_TRUNC;
    int fd = ::open(p.c_str(), mode | O_CLOEXEC, 0644);
    if (fd < 0) return INVALID_HANDLE_VALUE;
    if (flags & FILE_FLAG_DELETE_ON_CLOSE) ::unlink(p.c_str());
    return (HANDLE)(intptr_t)(fd + 1);
}

BOOL ReadFile(HANDLE h, void* buf, DWORD len, DWORD* read, void*) {
    DWORD got = 0;
    while (got < len) {
        ssize_t n = ::read(Fd(h), (char*)buf + got, len - got);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return FALSE;
        if (n == 0) break;
        got += (DWORD)n;
    }
    if (read) *read = got;
    return TRUE;
}

BOOL WriteFile(HANDLE h, const void* buf, DWORD len, DWORD* written, void*) {
    DWORD put = 0;
    while (put < len) {
        ssize_t n = ::write(Fd(h), (const char*)buf + put, len - put);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return FALSE;
        put += (DWORD)n;
    }
    if (written) *written = put;
    return TRUE;
}

BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER* size) {
    struct stat st {};
    if (fstat(Fd(h), &st) != 0) return FALSE;
    size->QuadPart = st.st_size;
    return TRUE;
}

BOOL FlushFileBuffers(HANDLE h) { return fsync(Fd(h)) == 0; }
BOOL CloseHandle(HANDLE h) { return h && h != INVALID_HANDLE_VALUE && ::close(Fd(h)) == 0; }
BOOL DeleteFileW(const wchar_t* path) { return ::unlink(Path(path).c_str()) == 0; }
BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD) { return ::rename(Path(from).c_str(), Path(to).c_str()) == 0; }

DWORD GetFileAttributesW(const wchar_t* path) {
    struct stat st {};
    if (stat(Path(path).c_str(), &st) != 0) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL CreateDirectoryW(const wchar_t* path, void*) { return ::mkdir(Path(path).c_str(), 0755) == 0; }

FILE* _wfopen(const wchar_t* path, const wchar_t* mode) { return fopen(Path(path).c_str(), Utf8(mode).c_str()); }

DWORD GetModuleFileNameW(HMODULE, wchar_t* out, DWORD size) {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    std::wstring w = Wide(buf, (int)n);
    if (w.size() >= size) return 0;
    wmemcpy(out, w.c_str(), w.size() + 1);
    return (DWORD)w.size();
}
