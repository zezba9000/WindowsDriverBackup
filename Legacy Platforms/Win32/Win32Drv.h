#ifndef WIN32DRV_H
#define WIN32DRV_H

#include <windows.h>

#define SERVICES_KEY "System\\CurrentControlSet\\Services"
#define NT_CLASS_KEY "System\\CurrentControlSet\\Control\\Class"
#define WIN9X_CLASS_KEY SERVICES_KEY "\\Class"
#define VXD_KEY SERVICES_KEY "\\VxD"
#define VIDEO_KEY "System\\CurrentControlSet\\Control\\Video"
#define PRINT_KEY "System\\CurrentControlSet\\Control\\Print\\Environments"
#define DRIVERS32_KEY "Software\\Microsoft\\Windows NT\\CurrentVersion\\Drivers32"

struct installation {
    OSVERSIONINFOA version;
    char windows[MAX_PATH];
    char system[MAX_PATH];
    char boot[MAX_PATH];
};

int failure(const char *message, const char *path, DWORD error);
int join_path(char *path, const char *folder, const char *name);
int add_file(const char *path);
int write_setting(HANDLE archive, const char *key, const char *name,
                  DWORD type, const BYTE *value, DWORD size);
int collect_files(const struct installation *os);
int collect_settings(const struct installation *os, HANDLE archive);

#endif
