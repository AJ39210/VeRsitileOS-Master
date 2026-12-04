#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int main(void)
{
    wchar_t marker_path[1024];
    DWORD length = GetEnvironmentVariableW(
        L"VOS_WINDOWS_SMOKE_MARKER",
        marker_path,
        (DWORD)(sizeof(marker_path) / sizeof(marker_path[0])));
    if (!length || length >= sizeof(marker_path) / sizeof(marker_path[0]))
        return 1;

    HANDLE marker = CreateFileW(
        marker_path,
        GENERIC_WRITE,
        0,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL);
    if (marker == INVALID_HANDLE_VALUE)
        return 1;

    static const char contents[] = "started\n";
    DWORD written = 0;
    BOOL success = WriteFile(
        marker, contents, sizeof(contents) - 1, &written, NULL);
    CloseHandle(marker);
    return success && written == sizeof(contents) - 1 ? 0 : 1;
}
