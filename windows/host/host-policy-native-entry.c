/* Startup and Win32 ABI only. All policy and framing live in AOT Lisp. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

extern int64_t policy_native_main(void);

int64_t hp_os_read(HANDLE handle, void *bytes, uint64_t size) {
    DWORD count = 0;
#ifdef HP_NATIVE_TEST_IO_MAX
    if (size > HP_NATIVE_TEST_IO_MAX) size = HP_NATIVE_TEST_IO_MAX;
#endif
    if (ReadFile(handle, bytes, (DWORD)size, &count, NULL)) return count;
    return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
}

int64_t hp_os_write(HANDLE handle, const void *bytes, uint64_t size) {
    DWORD count = 0;
#ifdef HP_NATIVE_TEST_IO_MAX
    if (size > HP_NATIVE_TEST_IO_MAX) size = HP_NATIVE_TEST_IO_MAX;
#endif
    if (WriteFile(handle, bytes, (DWORD)size, &count, NULL)) return count;
    return -1;
}

#ifndef HP_NATIVE_NO_ENTRY
void mainCRTStartup(void) {
    ExitProcess((UINT)policy_native_main());
}
#endif
