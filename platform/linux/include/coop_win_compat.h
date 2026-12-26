#pragma once
// The server's Linux build: what its sources and src/common use of <windows.h> and Winsock, on top of POSIX.
// Only tools/build-linux-server.sh puts this folder on the include path; a Windows build never sees it.
// The functions with a body of more than a line are in platform/linux/WinCompat.cpp. Paths come as Windows ones
// (wide, with backslashes): every function here that takes one turns it into a UTF-8 path with slashes.
#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

using BOOL = int;
using BYTE = unsigned char;
using UCHAR = unsigned char;
using WORD = unsigned short;
using USHORT = unsigned short;
using DWORD = unsigned int;  // 32 bits, as on Windows (unsigned long is 64 here)
using ULONG = unsigned int;
using UINT = unsigned int;
using LONG = int;
using u_long = unsigned long;  // ioctl(FIONBIO) takes an int: see ioctlsocket below
using HANDLE = void*;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define MAX_PATH 260

// ---- Winsock
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SOCKET_ERROR = -1;
#define WSAEWOULDBLOCK EWOULDBLOCK
#define WSAECONNREFUSED ECONNREFUSED
#define WSAECONNRESET ECONNRESET
#define WSAEINPROGRESS EINPROGRESS
#define WSAEINTR EINTR
#define WSAETIMEDOUT ETIMEDOUT
#define WSAEMSGSIZE EMSGSIZE
#define SD_SEND SHUT_WR
#define SD_BOTH SHUT_RDWR
#define SD_RECEIVE SHUT_RD
struct WSADATA {};
#define MAKEWORD(a, b) ((WORD)(((BYTE)(a)) | ((WORD)((BYTE)(b))) << 8))
inline int WSAStartup(WORD, WSADATA*) { return 0; }
inline int WSACleanup() { return 0; }
inline int WSAGetLastError() { return errno; }
inline int closesocket(SOCKET s) { return ::close(s); }
inline int ioctlsocket(SOCKET s, unsigned long request, u_long* arg) {
    int v = (int)*arg;
    int r = ::ioctl(s, request, &v);
    *arg = (u_long)v;
    return r;
}
// Windows reports an ICMP "port unreachable" as a failed recvfrom on an unconnected UDP socket unless this is turned
// off; Linux never does that for one.
#define SIO_UDP_CONNRESET 0x9800000C
#define SO_EXCLUSIVEADDRUSE SO_REUSEADDR  // a port is one listener's here anyway; this lets a restarted server bind at once
inline int WSAIoctl(SOCKET, DWORD, void*, DWORD, void*, DWORD, DWORD*, void*, void*) { return 0; }

// Winsock's select ignores its first argument and the sources pass 0: here it has to be the highest descriptor plus one.
inline int coop_select(fd_set* r, fd_set* w, fd_set* e, timeval* t) {
    int top = -1;
    for (int fd = FD_SETSIZE - 1; fd >= 0 && top < 0; --fd)
        if ((r && FD_ISSET(fd, r)) || (w && FD_ISSET(fd, w)) || (e && FD_ISSET(fd, e))) top = fd;
    return ::select(top + 1, r, w, e, t);
}
#define select(n, r, w, e, t) coop_select((r), (w), (e), (t))

// Winsock's lengths are int, POSIX's socklen_t (unsigned): overloads for the calls written with an int
inline ssize_t recvfrom(int s, void* buf, size_t len, int flags, sockaddr* from, int* fromLen) {
    socklen_t n = fromLen ? (socklen_t)*fromLen : 0;
    ssize_t r = ::recvfrom(s, buf, len, flags, from, fromLen ? &n : nullptr);
    if (fromLen) *fromLen = (int)n;
    return r;
}
inline int accept(int s, sockaddr* from, int* fromLen) {
    socklen_t n = fromLen ? (socklen_t)*fromLen : 0;
    int r = ::accept(s, from, fromLen ? &n : nullptr);
    if (fromLen) *fromLen = (int)n;
    return r;
}
inline int getsockname(int s, sockaddr* name, int* len) {
    socklen_t n = (socklen_t)*len;
    int r = ::getsockname(s, name, &n);
    *len = (int)n;
    return r;
}
inline int getpeername(int s, sockaddr* name, int* len) {
    socklen_t n = (socklen_t)*len;
    int r = ::getpeername(s, name, &n);
    *len = (int)n;
    return r;
}
inline int getsockopt(int s, int level, int name, char* value, int* len) {
    socklen_t n = (socklen_t)*len;
    int r = ::getsockopt(s, level, name, value, &n);
    *len = (int)n;
    return r;
}

// ---- time, threads' sleep, the process
inline void Sleep(DWORD ms) { ::usleep((useconds_t)ms * 1000); }
inline DWORD GetTickCount() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (DWORD)(ts.tv_sec * 1000ull + ts.tv_nsec / 1000000);
}
inline DWORD GetCurrentProcessId() { return (DWORD)::getpid(); }
inline DWORD GetLastError() { return (DWORD)errno; }

// ---- strings
inline int _stricmp(const char* a, const char* b) { return strcasecmp(a, b); }
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a, b, n); }
inline int _wcsicmp(const wchar_t* a, const wchar_t* b) { return wcscasecmp(a, b); }
inline DWORD CharLowerBuffW(wchar_t* s, DWORD n) {
    for (DWORD i = 0; i < n; ++i) s[i] = (wchar_t)towlower((wint_t)s[i]);
    return n;
}
#define CP_UTF8 65001
// wchar_t is UTF-32 here; the lengths are in units, as on Windows
int MultiByteToWideChar(UINT codePage, DWORD flags, const char* in, int inLen, wchar_t* out, int outLen);
int WideCharToMultiByte(UINT codePage, DWORD flags, const wchar_t* in, int inLen, char* out, int outLen, const char*, BOOL*);
// en-US: a new server.ini or coop.ini is written in English unless LANG names one of the mod's languages
WORD GetUserDefaultUILanguage();

// ---- calling conventions and the few types of <windows.h> the sources name
// __stdcall and __cdecl are emptied on the compiler's command line: headers that include nothing of Windows name them
#define WINAPI
#define CALLBACK
using LPCWSTR = const wchar_t*;
using LPWSTR = wchar_t*;
using PUCHAR = unsigned char*;
using HMODULE = void*;
using LONGLONG = long long;
union LARGE_INTEGER {
    struct {
        DWORD LowPart;
        LONG HighPart;
    };
    LONGLONG QuadPart;
};
struct FILETIME {
    DWORD dwLowDateTime, dwHighDateTime;
};
struct SYSTEMTIME {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
};
void GetSystemTimeAsFileTime(FILETIME* out);  // 100 ns units since 1601
void GetLocalTime(SYSTEMTIME* out);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* out);  // nanoseconds of CLOCK_MONOTONIC
BOOL QueryPerformanceCounter(LARGE_INTEGER* out);
DWORD GetCurrentThreadId();

// ---- files
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_TEMPORARY 0x100
#define FILE_FLAG_DELETE_ON_CLOSE 0x04000000
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define MOVEFILE_REPLACE_EXISTING 1
#define MOVEFILE_WRITE_THROUGH 8
HANDLE CreateFileW(const wchar_t* path, DWORD access, DWORD share, void*, DWORD creation, DWORD flags, HANDLE);
BOOL ReadFile(HANDLE h, void* buf, DWORD len, DWORD* read, void*);
BOOL WriteFile(HANDLE h, const void* buf, DWORD len, DWORD* written, void*);
BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER* size);
BOOL FlushFileBuffers(HANDLE h);
BOOL CloseHandle(HANDLE h);
BOOL DeleteFileW(const wchar_t* path);
BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD flags);
DWORD GetFileAttributesW(const wchar_t* path);
BOOL CreateDirectoryW(const wchar_t* path, void*);
FILE* _wfopen(const wchar_t* path, const wchar_t* mode);
// the program's own path, as "<its folder>/<its name>"
DWORD GetModuleFileNameW(HMODULE, wchar_t* out, DWORD size);
