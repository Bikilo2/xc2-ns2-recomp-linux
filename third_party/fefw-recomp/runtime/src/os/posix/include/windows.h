// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for <windows.h>: the subset of Win32 that the runtime uses, with LP64-correct types. The
// implementations are in src/os/posix/win32_shim.cpp. Only the simple, portable APIs live here; subsystems that
// cannot be emulated this way (guest memory, write watch, fibers, audio) have their own POSIX code.
#pragma once
#ifndef __linux__
#error "src/os/posix/include/windows.h is the Linux stand-in; do not put it on a Windows include path"
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <wchar.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <intrin.h>

#define WINAPI
#define APIENTRY
#define CALLBACK
#define NTAPI
#define WINBASEAPI
#define __stdcall
#define __cdecl
#define __fastcall
#define __forceinline inline __attribute__((always_inline))
#define _In_
#define _Out_
#define _Inout_
#define _In_opt_
#define _Out_opt_
#define FAR
#define NEAR
#define CONST const
#ifndef VOID
#define VOID void
#endif
#define MAX_PATH 260
#define MAXDWORD 0xFFFFFFFFu
#define INFINITE 0xFFFFFFFFu
#define TRUE 1
#define FALSE 0
#ifndef _countof
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#endif
#define UNREFERENCED_PARAMETER(p) (void)(p)
#define ZeroMemory(p, n) memset((p), 0, (n))
#define CopyMemory(d, s, n) memcpy((d), (s), (n))
#define MoveMemory(d, s, n) memmove((d), (s), (n))
#define FillMemory(d, n, v) memset((d), (v), (n))
#define RtlZeroMemory ZeroMemory
#define RtlCopyMemory CopyMemory
#define SecureZeroMemory(p, n) memset((p), 0, (n))
#define LOBYTE(w) ((BYTE)((w) & 0xff))
#define HIBYTE(w) ((BYTE)(((w) >> 8) & 0xff))
#define LOWORD(l) ((WORD)((l) & 0xffff))
#define HIWORD(l) ((WORD)(((l) >> 16) & 0xffff))
#define MAKELONG(a, b) ((LONG)(((WORD)(a)) | ((DWORD)((WORD)(b))) << 16))
#define MAKEWORD(a, b) ((WORD)(((BYTE)(a)) | ((WORD)((BYTE)(b))) << 8))

typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef int16_t SHORT;
typedef uint16_t USHORT;
typedef int INT;
typedef unsigned int UINT;
typedef char CHAR;
typedef wchar_t WCHAR;
typedef unsigned char UCHAR;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONG64;
typedef uint64_t ULONG64;
typedef uint64_t DWORD64;
typedef int64_t INT64;
typedef uint64_t UINT64;
typedef int32_t INT32;
typedef uint32_t UINT32;
typedef float FLOAT;
typedef void* PVOID;
typedef void* LPVOID;
typedef const void* LPCVOID;
typedef void* HANDLE;
typedef HANDLE* PHANDLE;
typedef void* HMODULE;
typedef void* HINSTANCE;
typedef void* HWND;
typedef void* HMONITOR;
typedef void* HDC;
typedef void* HICON;
typedef void* HCURSOR;
typedef void* HKEY;
typedef void* HLOCAL;
typedef void* HGLOBAL;
typedef intptr_t INT_PTR;
typedef uintptr_t UINT_PTR;
typedef intptr_t LONG_PTR;
typedef uintptr_t ULONG_PTR;
typedef ULONG_PTR DWORD_PTR;
typedef size_t SIZE_T;
typedef intptr_t SSIZE_T;
typedef UINT_PTR WPARAM;
typedef LONG_PTR LPARAM;
typedef LONG_PTR LRESULT;
typedef long HRESULT;   // `long`, as Windows declares it (and as the Streamline headers redeclare it); 64-bit here, so tests of the sign go through int32_t
typedef LONG NTSTATUS;
typedef BOOL* LPBOOL;
typedef BYTE* LPBYTE;
typedef DWORD* LPDWORD;
typedef DWORD* PDWORD;
typedef ULONG* PULONG;
typedef LONG* PLONG;
typedef WORD* PWORD;
typedef char* LPSTR;
typedef const char* LPCSTR;
typedef wchar_t* LPWSTR;
typedef const wchar_t* LPCWSTR;
typedef wchar_t* PWSTR;
typedef const wchar_t* PCWSTR;
typedef char* PSTR;
typedef const char* PCSTR;
typedef ULONG_PTR* PULONG_PTR;
typedef SIZE_T* PSIZE_T;
typedef DWORD64* PDWORD64;
typedef WORD ATOM;
typedef BYTE BOOLEAN;
typedef long long LONGLONG_T;

#define HRESULT_FROM_WIN32(x) ((int32_t)(x) <= 0 ? (HRESULT)(int32_t)(x) : (HRESULT)(int32_t)(((x) & 0x0000FFFF) | 0x80070000))
#define SUCCEEDED(hr) (((int32_t)(hr)) >= 0)
#define FAILED(hr) (((int32_t)(hr)) < 0)
#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_FAIL ((HRESULT)(int32_t)0x80004005u)
#define E_NOTIMPL ((HRESULT)(int32_t)0x80004001u)
#define E_INVALIDARG ((HRESULT)(int32_t)0x80070057u)
#define E_OUTOFMEMORY ((HRESULT)(int32_t)0x8007000Eu)
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0)

typedef union _LARGE_INTEGER {
    struct { DWORD LowPart; LONG HighPart; };
    struct { DWORD LowPart; LONG HighPart; } u;
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;
typedef union _ULARGE_INTEGER {
    struct { DWORD LowPart; DWORD HighPart; };
    struct { DWORD LowPart; DWORD HighPart; } u;
    ULONGLONG QuadPart;
} ULARGE_INTEGER, *PULARGE_INTEGER;
typedef struct _FILETIME { DWORD dwLowDateTime; DWORD dwHighDateTime; } FILETIME, *LPFILETIME;
typedef struct _SYSTEMTIME {
    WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
} SYSTEMTIME, *LPSYSTEMTIME;
typedef struct _POINT { LONG x, y; } POINT, *LPPOINT;
typedef struct _RECT { LONG left, top, right, bottom; } RECT, *LPRECT;
typedef struct _SECURITY_ATTRIBUTES { DWORD nLength; LPVOID lpSecurityDescriptor; BOOL bInheritHandle; } SECURITY_ATTRIBUTES, *LPSECURITY_ATTRIBUTES;
typedef struct _OVERLAPPED {
    ULONG_PTR Internal, InternalHigh;
    union { struct { DWORD Offset, OffsetHigh; }; PVOID Pointer; };
    HANDLE hEvent;
} OVERLAPPED, *LPOVERLAPPED;

// ---- last error -------------------------------------------------------------------------------------------------
#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_ALREADY_EXISTS 183
#define ERROR_NOT_SUPPORTED 50
#define ERROR_IO_PENDING 997
#define ERROR_NOACCESS 998
#define ERROR_MORE_DATA 234
#define ERROR_NOT_FOUND 1168
#define ERROR_TIMEOUT 1460
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define WAIT_FAILED 0xFFFFFFFFu
#define WAIT_ABANDONED 0x80
#define STILL_ACTIVE 259
#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define INVALID_SET_FILE_POINTER ((DWORD)-1)
extern "C++" {
DWORD GetLastError();
void SetLastError(DWORD);
BOOL CloseHandle(HANDLE);
BOOL DuplicateHandle(HANDLE srcProc, HANDLE src, HANDLE dstProc, HANDLE* dst, DWORD access, BOOL inherit, DWORD options);
DWORD WaitForSingleObject(HANDLE, DWORD ms);
DWORD WaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL all, DWORD ms);
}
#define DUPLICATE_SAME_ACCESS 2

// ---- time -------------------------------------------------------------------------------------------------------
extern "C++" {
BOOL QueryPerformanceCounter(LARGE_INTEGER*);
BOOL QueryPerformanceFrequency(LARGE_INTEGER*);
ULONGLONG GetTickCount64();
DWORD GetTickCount();
void GetSystemTimeAsFileTime(FILETIME*);
void GetSystemTimePreciseAsFileTime(FILETIME*);
void GetLocalTime(SYSTEMTIME*);
void GetSystemTime(SYSTEMTIME*);
BOOL FileTimeToSystemTime(const FILETIME*, SYSTEMTIME*);
BOOL GetThreadTimes(HANDLE, FILETIME* create, FILETIME* exit, FILETIME* kernel, FILETIME* user);
BOOL GetProcessTimes(HANDLE, FILETIME* create, FILETIME* exit, FILETIME* kernel, FILETIME* user);
void Sleep(DWORD ms);
BOOL SwitchToThread();
}

// ---- synchronisation --------------------------------------------------------------------------------------------
typedef struct _RTL_SRWLOCK { volatile uint32_t state; volatile uint32_t waiters; } SRWLOCK, *PSRWLOCK;
typedef struct _RTL_CONDITION_VARIABLE { volatile uint32_t seq; uint32_t pad; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define SRWLOCK_INIT {0, 0}
#define CONDITION_VARIABLE_INIT {0, 0}
#define CONDITION_VARIABLE_LOCKMODE_SHARED 1
extern "C++" {
void InitializeSRWLock(SRWLOCK*);
void AcquireSRWLockExclusive(SRWLOCK*);
void ReleaseSRWLockExclusive(SRWLOCK*);
void AcquireSRWLockShared(SRWLOCK*);
void ReleaseSRWLockShared(SRWLOCK*);
BOOLEAN TryAcquireSRWLockExclusive(SRWLOCK*);
BOOLEAN TryAcquireSRWLockShared(SRWLOCK*);
void InitializeConditionVariable(CONDITION_VARIABLE*);
BOOL SleepConditionVariableSRW(CONDITION_VARIABLE*, SRWLOCK*, DWORD ms, ULONG flags);
void WakeConditionVariable(CONDITION_VARIABLE*);
void WakeAllConditionVariable(CONDITION_VARIABLE*);
HANDLE CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manual, BOOL initial, LPCSTR name);
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL manual, BOOL initial, LPCWSTR name);
HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES, LONG initial, LONG max, LPCSTR name);
HANDLE CreateSemaphoreW(LPSECURITY_ATTRIBUTES, LONG initial, LONG max, LPCWSTR name);
HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL initialOwner, LPCSTR name);
HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES, BOOL initialOwner, LPCWSTR name);
BOOL SetEvent(HANDLE);
BOOL ResetEvent(HANDLE);
BOOL ReleaseSemaphore(HANDLE, LONG count, LONG* prev);
BOOL ReleaseMutex(HANDLE);
HANDLE CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR name, DWORD flags, DWORD access);
BOOL SetWaitableTimer(HANDLE, const LARGE_INTEGER* due, LONG period, void* routine, LPVOID arg, BOOL resume);
BOOL CancelWaitableTimer(HANDLE);
}
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 2
#define CREATE_WAITABLE_TIMER_MANUAL_RESET 1
#define TIMER_ALL_ACCESS 0x1F0003
#define TIMER_MODIFY_STATE 2
#define SYNCHRONIZE 0x100000
#define EVENT_ALL_ACCESS 0x1F0003
#define EVENT_MODIFY_STATE 2
#define CreateEvent CreateEventA
#define CreateSemaphore CreateSemaphoreA
#define CreateMutex CreateMutexA
#define MAXIMUM_WAIT_OBJECTS 64
static inline LONG InterlockedIncrement(volatile LONG* p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG InterlockedDecrement(volatile LONG* p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG InterlockedExchange(volatile LONG* p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline LONG InterlockedExchangeAdd(volatile LONG* p, LONG v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
static inline LONG InterlockedCompareExchange(volatile LONG* p, LONG x, LONG c) {
    __atomic_compare_exchange_n(p, &c, x, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
static inline LONG64 InterlockedIncrement64(volatile LONG64* p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedExchange64(volatile LONG64* p, LONG64 v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedExchangeAdd64(volatile LONG64* p, LONG64 v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedCompareExchange64(volatile LONG64* p, LONG64 x, LONG64 c) {
    __atomic_compare_exchange_n(p, &c, x, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }

// ---- threads and process ----------------------------------------------------------------------------------------
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID);
typedef void (*LPFIBER_START_ROUTINE)(LPVOID);
#define THREAD_PRIORITY_IDLE (-15)
#define THREAD_PRIORITY_LOWEST (-2)
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_TIME_CRITICAL 15
#define THREAD_PRIORITY_ERROR_RETURN 0x7FFFFFFF
#define NORMAL_PRIORITY_CLASS 0x20
#define ABOVE_NORMAL_PRIORITY_CLASS 0x8000
#define HIGH_PRIORITY_CLASS 0x80
#define REALTIME_PRIORITY_CLASS 0x100
#define IDLE_PRIORITY_CLASS 0x40
#define BELOW_NORMAL_PRIORITY_CLASS 0x4000
#define CREATE_SUSPENDED 4
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x10000
#define PROCESS_ALL_ACCESS 0x1FFFFF
#define PROCESS_QUERY_INFORMATION 0x400
#define PROCESS_VM_READ 0x10
#define THREAD_ALL_ACCESS 0x1FFFFF
#define THREAD_SUSPEND_RESUME 2
#define THREAD_GET_CONTEXT 8
#define THREAD_QUERY_INFORMATION 0x40
#define THREAD_SET_INFORMATION 0x20
typedef struct _GROUP_AFFINITY { ULONG_PTR Mask; WORD Group; WORD Reserved[3]; } GROUP_AFFINITY, *PGROUP_AFFINITY;
typedef struct _SYSTEM_INFO {
    WORD wProcessorArchitecture, wReserved;
    DWORD dwPageSize;
    LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
    DWORD_PTR dwActiveProcessorMask;
    DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
    WORD wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO, *LPSYSTEM_INFO;
typedef struct _MEMORYSTATUSEX {
    DWORD dwLength, dwMemoryLoad;
    ULONGLONG ullTotalPhys, ullAvailPhys, ullTotalPageFile, ullAvailPageFile, ullTotalVirtual, ullAvailVirtual, ullAvailExtendedVirtual;
} MEMORYSTATUSEX, *LPMEMORYSTATUSEX;
#define PROCESSOR_ARCHITECTURE_AMD64 9
extern "C++" {
HANDLE CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T stack, LPTHREAD_START_ROUTINE, LPVOID arg, DWORD flags, DWORD* id);
HANDLE GetCurrentProcess();
HANDLE GetCurrentThread();
DWORD GetCurrentProcessId();
DWORD GetCurrentThreadId();
DWORD GetThreadId(HANDLE);
DWORD GetProcessId(HANDLE);
HANDLE OpenThread(DWORD access, BOOL inherit, DWORD id);
HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD id);
BOOL SetThreadPriority(HANDLE, int);
int GetThreadPriority(HANDLE);
BOOL SetThreadPriorityBoost(HANDLE, BOOL disable);
BOOL SetPriorityClass(HANDLE, DWORD);
DWORD GetPriorityClass(HANDLE);
DWORD_PTR SetThreadAffinityMask(HANDLE, DWORD_PTR);
BOOL SetThreadGroupAffinity(HANDLE, const GROUP_AFFINITY*, GROUP_AFFINITY* prev);
BOOL GetThreadGroupAffinity(HANDLE, GROUP_AFFINITY*);
BOOL GetProcessAffinityMask(HANDLE, DWORD_PTR* proc, DWORD_PTR* sys);
HRESULT SetThreadDescription(HANDLE, PCWSTR);
DWORD ResumeThread(HANDLE);
DWORD SuspendThread(HANDLE);
BOOL TerminateProcess(HANDLE, UINT code);
BOOL TerminateThread(HANDLE, DWORD code);
BOOL GetExitCodeProcess(HANDLE, DWORD*);
BOOL GetExitCodeThread(HANDLE, DWORD*);
[[noreturn]] void ExitProcess(UINT);
[[noreturn]] void ExitThread(DWORD);
void GetSystemInfo(SYSTEM_INFO*);
void GetNativeSystemInfo(SYSTEM_INFO*);
BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX*);
DWORD GetProcessHandleCount_(HANDLE);
BOOL GetProcessHandleCount(HANDLE, DWORD*);
void GetCurrentThreadStackLimits(PULONG_PTR low, PULONG_PTR high);
BOOL IsDebuggerPresent();
void OutputDebugStringA(LPCSTR);
void OutputDebugStringW(LPCWSTR);
}

// ---- virtual memory ---------------------------------------------------------------------------------------------
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define MEM_DECOMMIT 0x4000
#define MEM_RELEASE 0x8000
#define MEM_FREE 0x10000
#define MEM_PRIVATE 0x20000
#define MEM_MAPPED 0x40000
#define MEM_IMAGE 0x1000000
#define MEM_RESET 0x80000
#define MEM_WRITE_WATCH 0x200000
#define MEM_TOP_DOWN 0x100000
#define MEM_COALESCE_PLACEHOLDERS 1
#define MEM_PRESERVE_PLACEHOLDER 2
#define WRITE_WATCH_FLAG_RESET 1
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_GUARD 0x100
#define SEC_COMMIT 0x8000000
#define SEC_RESERVE 0x4000000
#define FILE_MAP_ALL_ACCESS 0xF001F
#define FILE_MAP_READ 4
#define FILE_MAP_WRITE 2
#define FILE_MAP_COPY 1
typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID BaseAddress, AllocationBase;
    DWORD AllocationProtect;
    WORD PartitionId;
    SIZE_T RegionSize;
    DWORD State, Protect, Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;
extern "C++" {
LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD protect);
BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type);
BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD prot, DWORD* old);
SIZE_T VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION*, SIZE_T len);
UINT GetWriteWatch(DWORD flags, PVOID base, SIZE_T size, PVOID* addrs, ULONG_PTR* count, DWORD* granularity);
UINT ResetWriteWatch(LPVOID base, SIZE_T size);
HANDLE CreateFileMappingW(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD prot, DWORD hi, DWORD lo, LPCWSTR name);
HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES, DWORD prot, DWORD hi, DWORD lo, LPCSTR name);
LPVOID MapViewOfFileEx(HANDLE mapping, DWORD access, DWORD hi, DWORD lo, SIZE_T bytes, LPVOID base);
LPVOID MapViewOfFile(HANDLE mapping, DWORD access, DWORD hi, DWORD lo, SIZE_T bytes);
BOOL UnmapViewOfFile(LPCVOID);
BOOL FlushViewOfFile(LPCVOID, SIZE_T);
BOOL FlushFileBuffers(HANDLE);
}
#define CreateFileMapping CreateFileMappingA

// ---- files ------------------------------------------------------------------------------------------------------
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define GENERIC_EXECUTE 0x20000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SHARE_DELETE 4
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define FILE_ATTRIBUTE_READONLY 1
#define FILE_ATTRIBUTE_HIDDEN 2
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_FLAG_OVERLAPPED 0x40000000
#define FILE_FLAG_SEQUENTIAL_SCAN 0x08000000
#define FILE_FLAG_RANDOM_ACCESS 0x10000000
#define FILE_FLAG_NO_BUFFERING 0x20000000
#define FILE_FLAG_WRITE_THROUGH 0x80000000u
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000
#define FILE_BEGIN 0
#define FILE_CURRENT 1
#define FILE_END 2
#define FILE_TYPE_DISK 1
typedef struct _BY_HANDLE_FILE_INFORMATION {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD dwVolumeSerialNumber, nFileSizeHigh, nFileSizeLow, nNumberOfLinks, nFileIndexHigh, nFileIndexLow;
} BY_HANDLE_FILE_INFORMATION;
typedef struct _WIN32_FIND_DATAA {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; CHAR cFileName[MAX_PATH]; CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA;
typedef struct _WIN32_FIND_DATAW {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; WCHAR cFileName[MAX_PATH]; WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW;
extern "C++" {
HANDLE CreateFileA(LPCSTR, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disp, DWORD flags, HANDLE tmpl);
HANDLE CreateFileW(LPCWSTR, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES, DWORD disp, DWORD flags, HANDLE tmpl);
BOOL ReadFile(HANDLE, LPVOID, DWORD n, DWORD* got, LPOVERLAPPED);
BOOL WriteFile(HANDLE, LPCVOID, DWORD n, DWORD* put, LPOVERLAPPED);
BOOL GetOverlappedResult(HANDLE, LPOVERLAPPED, DWORD* n, BOOL wait);
BOOL SetFilePointerEx(HANDLE, LARGE_INTEGER dist, LARGE_INTEGER* newPos, DWORD method);
DWORD SetFilePointer(HANDLE, LONG lo, LONG* hi, DWORD method);
BOOL GetFileSizeEx(HANDLE, LARGE_INTEGER*);
DWORD GetFileSize(HANDLE, DWORD* hi);
BOOL SetEndOfFile(HANDLE);
BOOL GetFileTime(HANDLE, FILETIME*, FILETIME*, FILETIME*);
BOOL GetFileInformationByHandle(HANDLE, BY_HANDLE_FILE_INFORMATION*);
DWORD GetFileType(HANDLE);
DWORD GetFileAttributesA(LPCSTR);
DWORD GetFileAttributesW(LPCWSTR);
BOOL DeleteFileA(LPCSTR);
BOOL DeleteFileW(LPCWSTR);
BOOL MoveFileExA(LPCSTR, LPCSTR, DWORD flags);
BOOL MoveFileExW(LPCWSTR, LPCWSTR, DWORD flags);
BOOL CopyFileA(LPCSTR, LPCSTR, BOOL failIfExists);
BOOL CopyFileW(LPCWSTR, LPCWSTR, BOOL failIfExists);
BOOL CreateDirectoryA(LPCSTR, LPSECURITY_ATTRIBUTES);
BOOL CreateDirectoryW(LPCWSTR, LPSECURITY_ATTRIBUTES);
BOOL RemoveDirectoryA(LPCSTR);
BOOL RemoveDirectoryW(LPCWSTR);
HANDLE FindFirstFileA(LPCSTR, WIN32_FIND_DATAA*);
HANDLE FindFirstFileW(LPCWSTR, WIN32_FIND_DATAW*);
BOOL FindNextFileA(HANDLE, WIN32_FIND_DATAA*);
BOOL FindNextFileW(HANDLE, WIN32_FIND_DATAW*);
BOOL FindClose(HANDLE);
DWORD GetTempPathA(DWORD n, LPSTR buf);
DWORD GetTempPathW(DWORD n, LPWSTR buf);
DWORD GetCurrentDirectoryA(DWORD n, LPSTR buf);
DWORD GetCurrentDirectoryW(DWORD n, LPWSTR buf);
BOOL SetCurrentDirectoryA(LPCSTR);
BOOL SetCurrentDirectoryW(LPCWSTR);
DWORD GetFullPathNameA(LPCSTR, DWORD n, LPSTR buf, LPSTR* part);
DWORD GetFullPathNameW(LPCWSTR, DWORD n, LPWSTR buf, LPWSTR* part);
DWORD GetEnvironmentVariableA(LPCSTR, LPSTR buf, DWORD n);
DWORD GetEnvironmentVariableW(LPCWSTR, LPWSTR buf, DWORD n);
BOOL SetEnvironmentVariableA(LPCSTR, LPCSTR);
BOOL SetEnvironmentVariableW(LPCWSTR, LPCWSTR);
BOOL GetDiskFreeSpaceExA(LPCSTR, ULARGE_INTEGER* avail, ULARGE_INTEGER* total, ULARGE_INTEGER* freeb);
BOOL GetDiskFreeSpaceExW(LPCWSTR, ULARGE_INTEGER* avail, ULARGE_INTEGER* total, ULARGE_INTEGER* freeb);
}
#define MOVEFILE_REPLACE_EXISTING 1
#define MOVEFILE_COPY_ALLOWED 2
#define GetFileAttributes GetFileAttributesA
#define CreateFile CreateFileA
#define DeleteFile DeleteFileA
#define CreateDirectory CreateDirectoryA
#define GetTempPath GetTempPathA

// ---- modules and strings ----------------------------------------------------------------------------------------
typedef int (*FARPROC)();
#define CP_ACP 0
#define CP_UTF8 65001
#define WC_ERR_INVALID_CHARS 0x80
#define MB_ERR_INVALID_CHARS 8
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
extern "C++" {
HMODULE LoadLibraryA(LPCSTR);
HMODULE LoadLibraryW(LPCWSTR);
HMODULE LoadLibraryExA(LPCSTR, HANDLE, DWORD);
HMODULE LoadLibraryExW(LPCWSTR, HANDLE, DWORD);
BOOL FreeLibrary(HMODULE);
FARPROC GetProcAddress(HMODULE, LPCSTR);
HMODULE GetModuleHandleA(LPCSTR);
HMODULE GetModuleHandleW(LPCWSTR);
DWORD GetModuleFileNameA(HMODULE, LPSTR, DWORD);
DWORD GetModuleFileNameW(HMODULE, LPWSTR, DWORD);
int WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR w, int nw, LPSTR out, int nout, LPCSTR def, BOOL* used);
int MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR s, int ns, LPWSTR out, int nout);
}
#define LoadLibrary LoadLibraryA
#define GetModuleHandle GetModuleHandleA
#define GetModuleFileName GetModuleFileNameA

// ---- structured exceptions (emulated on POSIX signals by win32_shim.cpp) ----------------------------------------
#define EXCEPTION_MAXIMUM_PARAMETERS 15
#define EXCEPTION_NONCONTINUABLE 1
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
#define EXCEPTION_ACCESS_VIOLATION ((DWORD)0xC0000005)
#define EXCEPTION_IN_PAGE_ERROR ((DWORD)0xC0000006)
#define EXCEPTION_ILLEGAL_INSTRUCTION ((DWORD)0xC000001D)
#define EXCEPTION_ARRAY_BOUNDS_EXCEEDED ((DWORD)0xC000008C)
#define EXCEPTION_INT_DIVIDE_BY_ZERO ((DWORD)0xC0000094)
#define EXCEPTION_FLT_DIVIDE_BY_ZERO ((DWORD)0xC000008E)
#define EXCEPTION_STACK_OVERFLOW ((DWORD)0xC00000FD)
#define EXCEPTION_BREAKPOINT ((DWORD)0x80000003)
#define EXCEPTION_SINGLE_STEP ((DWORD)0x80000004)
#define EXCEPTION_DATATYPE_MISALIGNMENT ((DWORD)0x80000002)
#define EXCEPTION_PRIV_INSTRUCTION ((DWORD)0xC0000096)
#define STATUS_ACCESS_VIOLATION EXCEPTION_ACCESS_VIOLATION
#define STATUS_STACK_OVERFLOW EXCEPTION_STACK_OVERFLOW
#define STATUS_BREAKPOINT EXCEPTION_BREAKPOINT
#define STATUS_ILLEGAL_INSTRUCTION EXCEPTION_ILLEGAL_INSTRUCTION
#define CONTEXT_AMD64 0x100000
#define CONTEXT_CONTROL (CONTEXT_AMD64 | 1)
#define CONTEXT_INTEGER (CONTEXT_AMD64 | 2)
#define CONTEXT_SEGMENTS (CONTEXT_AMD64 | 4)
#define CONTEXT_FLOATING_POINT (CONTEXT_AMD64 | 8)
#define CONTEXT_FULL (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)
#define CONTEXT_ALL (CONTEXT_FULL | CONTEXT_SEGMENTS)
// Not binary compatible with the Windows CONTEXT; only the general registers the diagnostics read and a handler may change.
typedef struct alignas(16) _CONTEXT {
    DWORD ContextFlags, MxCsr;
    DWORD64 Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi, R8, R9, R10, R11, R12, R13, R14, R15, Rip;
    DWORD EFlags;
} CONTEXT, *PCONTEXT;
typedef struct _EXCEPTION_RECORD {
    DWORD ExceptionCode, ExceptionFlags;
    struct _EXCEPTION_RECORD* ExceptionRecord;
    PVOID ExceptionAddress;
    DWORD NumberParameters;
    ULONG_PTR ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS];
} EXCEPTION_RECORD, *PEXCEPTION_RECORD;
typedef struct _EXCEPTION_POINTERS { PEXCEPTION_RECORD ExceptionRecord; PCONTEXT ContextRecord; } EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;
typedef LONG (*PVECTORED_EXCEPTION_HANDLER)(PEXCEPTION_POINTERS);
typedef LONG (*LPTOP_LEVEL_EXCEPTION_FILTER)(PEXCEPTION_POINTERS);
#define UNW_FLAG_NHANDLER 0
extern "C++" {
PVOID AddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER);
ULONG RemoveVectoredExceptionHandler(PVOID);
LPTOP_LEVEL_EXCEPTION_FILTER SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER);
UINT SetErrorMode(UINT);
BOOL IsBadReadPtr(const void*, UINT_PTR);
BOOL IsBadWritePtr(void*, UINT_PTR);
BOOL ReadProcessMemory(HANDLE, LPCVOID, LPVOID, SIZE_T, SIZE_T*);
BOOL WriteProcessMemory(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*);
BOOL GetThreadContext(HANDLE, CONTEXT*);
BOOL SetThreadContext(HANDLE, const CONTEXT*);
void RtlCaptureContext(CONTEXT*);
USHORT RtlCaptureStackBackTrace(ULONG skip, ULONG n, PVOID* frames, ULONG* hash);
BOOL QueryThreadCycleTime(HANDLE, ULONG64*);
BOOL QueryProcessCycleTime(HANDLE, ULONG64*);
}
#define SEM_FAILCRITICALERRORS 1
#define SEM_NOGPFAULTERRORBOX 2
#define SEM_NOALIGNMENTFAULTEXCEPT 4
#define SEM_NOOPENFILEERRORBOX 0x8000

// ---- fibers (core/fiber_hle.cpp supplies the POSIX implementation) ----------------------------------------------
extern "C++" {
LPVOID ConvertThreadToFiber(LPVOID);
LPVOID ConvertThreadToFiberEx(LPVOID, DWORD flags);
BOOL ConvertFiberToThread();
LPVOID CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE, LPVOID);
LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE, LPVOID);
void DeleteFiber(LPVOID);
void SwitchToFiber(LPVOID);
LPVOID GetCurrentFiber();
}
#define FIBER_FLAG_FLOAT_SWITCH 1

// ---- processors, system info ------------------------------------------------------------------------------------
typedef struct _PROCESSOR_NUMBER { WORD Group; BYTE Number; BYTE Reserved; } PROCESSOR_NUMBER, *PPROCESSOR_NUMBER;
typedef enum _LOGICAL_PROCESSOR_RELATIONSHIP { RelationProcessorCore = 0, RelationNumaNode = 1, RelationCache = 2, RelationProcessorPackage = 3, RelationGroup = 4, RelationAll = 0xffff } LOGICAL_PROCESSOR_RELATIONSHIP;
typedef struct _PROCESSOR_RELATIONSHIP {
    BYTE Flags, EfficiencyClass, Reserved[20];
    WORD GroupCount;
    GROUP_AFFINITY GroupMask[1];
} PROCESSOR_RELATIONSHIP;
typedef struct _SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX {
    LOGICAL_PROCESSOR_RELATIONSHIP Relationship;
    DWORD Size;
    union { PROCESSOR_RELATIONSHIP Processor; };
} SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, *PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX;
#define LTP_PC_SMT 1
extern "C++" {
BOOL GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, DWORD* len);
DWORD GetCurrentProcessorNumber();
void GetCurrentProcessorNumberEx(PROCESSOR_NUMBER*);
DWORD GetActiveProcessorCount(WORD group);
}
#define ALL_PROCESSOR_GROUPS 0xffff

// ---- languages, registry, time zones ----------------------------------------------------------------------------
typedef WORD LANGID;
#define PRIMARYLANGID(l) ((WORD)(l) & 0x3ff)
#define SUBLANGID(l) ((WORD)(l) >> 10)
#define LANG_ENGLISH 0x09
#define LANG_JAPANESE 0x11
#define LANG_FRENCH 0x0c
#define LANG_GERMAN 0x07
#define LANG_ITALIAN 0x10
#define LANG_SPANISH 0x0a
#define LANG_KOREAN 0x12
#define LANG_DUTCH 0x13
#define LANG_PORTUGUESE 0x16
#define LANG_RUSSIAN 0x19
#define LANG_CHINESE 0x04
#define SUBLANG_ENGLISH_US 1
#define SUBLANG_ENGLISH_CAN 4
#define SUBLANG_FRENCH_CANADIAN 3
#define SUBLANG_SPANISH 1
#define SUBLANG_SPANISH_MODERN 3
#define SUBLANG_PORTUGUESE_BRAZILIAN 1
#define SUBLANG_CHINESE_TRADITIONAL 1
#define SUBLANG_CHINESE_HONGKONG 3
#define SUBLANG_CHINESE_MACAU 5
#define HKEY_LOCAL_MACHINE ((HKEY)(ULONG_PTR)0x80000002)
#define HKEY_CURRENT_USER ((HKEY)(ULONG_PTR)0x80000001)
#define RRF_RT_REG_SZ 2
#define RRF_RT_REG_DWORD 0x10
typedef struct _TIME_ZONE_INFORMATION { LONG Bias; } TIME_ZONE_INFORMATION;
extern "C++" {
LANGID GetUserDefaultUILanguage();
LANGID GetUserDefaultLangID();
LONG RegGetValueA(HKEY, LPCSTR sub, LPCSTR value, DWORD flags, DWORD* type, PVOID data, DWORD* len);
BOOL SystemTimeToTzSpecificLocalTime(const TIME_ZONE_INFORMATION*, const SYSTEMTIME* utc, SYSTEMTIME* local);
}

// ---- file attributes ex -----------------------------------------------------------------------------------------
typedef enum _GET_FILEEX_INFO_LEVELS { GetFileExInfoStandard = 0 } GET_FILEEX_INFO_LEVELS;
typedef struct _WIN32_FILE_ATTRIBUTE_DATA {
    DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA, *LPWIN32_FILE_ATTRIBUTE_DATA;
#define MOVEFILE_WRITE_THROUGH 8
#define ERROR_HANDLE_EOF 38
#define PAGE_EXECUTE_WRITECOPY 0x80
extern "C++" {
BOOL GetFileAttributesExA(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
BOOL GetFileAttributesExW(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
}
#define _wfopen(p, m) nxrt_posix_wfopen((p), (m))
#include <stdio.h>
FILE* nxrt_posix_wfopen(const wchar_t* path, const wchar_t* mode);

// ---- smaller additions ------------------------------------------------------------------------------------------
extern "C++" {
[[noreturn]] void RaiseException_noreturn_(DWORD);
void RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR* args);
BOOL SetThreadStackGuarantee(ULONG* size);
BOOL GetThreadIdealProcessorEx(HANDLE, PROCESSOR_NUMBER*);
BOOL SetThreadIdealProcessorEx(HANDLE, PROCESSOR_NUMBER*, PROCESSOR_NUMBER* prev);
DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file);
UINT GetPrivateProfileIntA(LPCSTR section, LPCSTR key, INT def, LPCSTR file);
LONG CompareFileTime(const FILETIME*, const FILETIME*);
DWORD GetGuiResources(HANDLE, DWORD flags);
BOOL GetModuleHandleExA(DWORD flags, LPCSTR name_or_addr, HMODULE* out);
}
#define GR_GDIOBJECTS 0
#define GR_USEROBJECTS 1
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 2
#define BCRYPT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define RPC_E_CHANGED_MODE ((HRESULT)(int32_t)0x80010106u)
#define SW_HIDE 0
#define SW_SHOWNORMAL 1

// ---- narrow overloads of the wide file APIs -------------------------------------------------------------------------
// std::filesystem::path::c_str() is a UTF-8 const char* here, so the runtime's CreateFileW(path.c_str(), ...) calls land on these.
static inline HANDLE CreateFileW(const char* n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD d, DWORD f, HANDLE t) { return CreateFileA(n, a, s, sa, d, f, t); }
static inline DWORD GetFileAttributesW(const char* n) { return GetFileAttributesA(n); }
static inline BOOL GetFileAttributesExW(const char* n, GET_FILEEX_INFO_LEVELS l, LPVOID o) { return GetFileAttributesExA(n, l, o); }
static inline BOOL DeleteFileW(const char* n) { return DeleteFileA(n); }
static inline BOOL MoveFileExW(const char* a, const char* b, DWORD f) { return MoveFileExA(a, b, f); }
static inline BOOL CopyFileW(const char* a, const char* b, BOOL f) { return CopyFileA(a, b, f); }
static inline BOOL CreateDirectoryW(const char* n, LPSECURITY_ATTRIBUTES a) { return CreateDirectoryA(n, a); }
static inline BOOL RemoveDirectoryW(const char* n) { return RemoveDirectoryA(n); }

// ---- process creation and misc (tests and tools) ----------------------------------------------------------------
#define SetWaitableTimerEx(h, due, period, routine, arg, ctx, delay) SetWaitableTimer((h), (due), (period), (routine), (arg), FALSE)
extern "C++" {
BOOL GetSystemTimes(FILETIME* idle, FILETIME* kernel, FILETIME* user);
UINT GetTempFileNameA(LPCSTR dir, LPCSTR prefix, UINT unique, LPSTR out);
}

typedef struct _STARTUPINFOA { DWORD cb; LPSTR lpReserved, lpDesktop, lpTitle; DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags; WORD wShowWindow, cbReserved2; LPBYTE lpReserved2; HANDLE hStdInput, hStdOutput, hStdError; } STARTUPINFOA, *LPSTARTUPINFOA;
typedef struct _PROCESS_INFORMATION { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION, *LPPROCESS_INFORMATION;
#define CREATE_NO_WINDOW 0x08000000
extern "C++" {
BOOL CreateProcessA(LPCSTR app, LPSTR cmdline, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL inherit, DWORD flags, LPVOID env, LPCSTR dir, LPSTARTUPINFOA, LPPROCESS_INFORMATION);
}

// ---- virtual keys and the keyboard poll (src/gfx/input_sdl_linux.cpp answers from SDL's keyboard state) -----------------------------
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F4 0x73
#define VK_F5 0x74
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F10 0x79
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_OEM_PLUS 0xBB
#define VK_OEM_MINUS 0xBD
#define VK_OEM_4 0xDB   // [
#define VK_OEM_6 0xDD   // ]
typedef char* LPCH;
extern "C" {
LPCH GetEnvironmentStringsA();
BOOL FreeEnvironmentStringsA(LPCH);
SHORT GetAsyncKeyState(int vk);
HWND GetForegroundWindow();
}
