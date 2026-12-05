#include "Win32Drv.h"
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COPY_ATTRIBUTES (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | \
                         FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE)
#define MAX_SETTING_SIZE (16UL * 1024 * 1024)

enum entry_type { END, FILE_DATA, SETTING };

/* All archive integers are little-endian and no structures contain pointers. */
struct header {
    char magic[8];
    DWORD platform, major, minor, build;
    char service_pack[128];
    char windows[MAX_PATH];
};

struct entry {
    DWORD kind, size, flags;
    FILETIME modified;
    char path[MAX_PATH];
    char value_name[512];
};

struct file {
    struct file *next;
    char path[MAX_PATH];
};

static const char magic[] = "W32DRV1";
static struct file *files;
static struct file **tail = &files;
static BYTE buffer[16384];

int failure(const char *message, const char *path, DWORD error)
{
    fprintf(stderr, "%s%s%s", message, path ? " " : "", path ? path : "");
    if (error)
        fprintf(stderr, " (Windows error %lu)", (unsigned long)error);
    fputc('\n', stderr);
    return 0;
}

int join_path(char *path, const char *folder, const char *name)
{
    size_t length = strlen(folder);
    int separator = length && folder[length - 1] != '\\';

    if (length + separator + strlen(name) >= MAX_PATH)
        return failure("Path is too long:", folder, 0);
    strcpy(path, folder);
    if (separator)
        strcat(path, "\\");
    strcat(path, name);
    return 1;
}

static int missing(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
           error == ERROR_INVALID_DRIVE || error == ERROR_NOT_READY;
}

static int absolute_path(const char *path)
{
    char canonical[MAX_PATH];
    const char *component, *end, *dot;
    size_t base;
    DWORD length;

    if (strlen(path) < 4 || !isalpha((unsigned char)path[0]) ||
        path[1] != ':' || path[2] != '\\' || strpbrk(path + 3, ":*/?<>|\""))
        return 0;
    for (component = path + 3; *component; component = end + 1) {
        end = component + strcspn(component, "\\");
        if (end == component || end[-1] == '.' || end[-1] == ' ')
            return 0;
        dot = component + strcspn(component, ".\\");
        base = dot - component;
        if ((base == 3 && (!strnicmp(component, "CON", 3) || !strnicmp(component, "NUL", 3) ||
                           !strnicmp(component, "PRN", 3) || !strnicmp(component, "AUX", 3))) ||
            (base == 4 && isdigit((unsigned char)component[3]) &&
             (!strnicmp(component, "COM", 3) || !strnicmp(component, "LPT", 3))) ||
            (base == 6 && !strnicmp(component, "CLOCK$", 6)))
            return 0;
        if (!*end)
            break;
    }
    length = GetFullPathNameA(path, sizeof(canonical), canonical, NULL);
    return length && length < sizeof(canonical) && !stricmp(path, canonical);
}

int add_file(const char *path)
{
    char full[MAX_PATH];
    struct file *file;
    DWORD attributes, error, length;

    length = GetFullPathNameA(path, sizeof(full), full, NULL);
    if (!length || length >= sizeof(full) || !absolute_path(full))
        return 1;
    attributes = GetFileAttributesA(full);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        error = GetLastError();
        return missing(error) || failure("Cannot inspect:", full, error);
    }
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (attributes & FILE_ATTRIBUTE_DEVICE))
        return 1;
    for (file = files; file; file = file->next)
        if (!stricmp(file->path, full))
            return 1;
    file = malloc(sizeof(*file));
    if (!file)
        return failure("Out of memory while collecting files.", NULL, 0);
    strcpy(file->path, full);
    file->next = NULL;
    *tail = file;
    tail = &file->next;
    return 1;
}

static int configuration_file(const char *path)
{
    const char *name = strrchr(path, '\\') + 1;
    return !stricmp(name, "SYSTEM.INI") || !stricmp(name, "WIN.INI") || !stricmp(name, "PROTOCOL.INI") ||
           !stricmp(name, "CONFIG.SYS") || !stricmp(name, "AUTOEXEC.BAT");
}

static int make_parents(char *path)
{
    char *part;
    DWORD attributes, error;

    for (part = path + 3; (part = strchr(part, '\\')) != NULL; ++part) {
        *part = '\0';
        if (!CreateDirectoryA(path, NULL)) {
            error = GetLastError();
            attributes = GetFileAttributesA(path);
            if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                *part = '\\';
                return failure("Cannot use a parent directory of:", path, error);
            }
        }
        *part = '\\';
    }
    return 1;
}

static int read_exact(HANDLE file, void *data, DWORD size)
{
    DWORD count;
    return ReadFile(file, data, size, &count, NULL) && count == size;
}

static int write_exact(HANDLE file, const void *data, DWORD size)
{
    DWORD count;
    return WriteFile(file, data, size, &count, NULL) && count == size;
}

static int transfer(HANDLE input, HANDLE output, DWORD size)
{
    DWORD chunk;
    while (size) {
        chunk = size < sizeof(buffer) ? size : sizeof(buffer);
        if (!read_exact(input, buffer, chunk) ||
            (output != INVALID_HANDLE_VALUE && !write_exact(output, buffer, chunk)))
            return 0;
        size -= chunk;
    }
    return 1;
}

static int temporary_file(const char *target, char *temp)
{
    char folder[MAX_PATH];
    char *last;

    strcpy(folder, target);
    last = strrchr(folder, '\\');
    if (last == folder + 2)
        ++last;
    *last = '\0';
    return GetTempFileNameA(folder, "W32", 0, temp) != 0;
}

static void describe_installation(const struct installation *os, struct header *header)
{
    memset(header, 0, sizeof(*header));
    memcpy(header->magic, magic, sizeof(magic));
    header->platform = os->version.dwPlatformId;
    header->major = os->version.dwMajorVersion;
    header->minor = os->version.dwMinorVersion;
    header->build = os->version.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS ?
                    LOWORD(os->version.dwBuildNumber) : os->version.dwBuildNumber;
    strcpy(header->service_pack, os->version.szCSDVersion);
    strcpy(header->windows, os->windows);
}

static int write_file(HANDLE archive, const char *path)
{
    struct entry entry;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE input;
    int ok;

    input = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (input == INVALID_HANDLE_VALUE)
        return failure("Cannot read installed file:", path, GetLastError());
    memset(&entry, 0, sizeof(entry));
    ok = GetFileInformationByHandle(input, &info) && !info.nFileSizeHigh &&
         !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    if (ok) {
        entry.kind = FILE_DATA;
        entry.size = info.nFileSizeLow;
        entry.flags = info.dwFileAttributes & COPY_ATTRIBUTES;
        entry.modified = info.ftLastWriteTime;
        strcpy(entry.path, path);
        ok = write_exact(archive, &entry, sizeof(entry)) && transfer(input, archive, entry.size);
    }
    CloseHandle(input);
    return ok || failure("Cannot archive file:", path, 0);
}

int write_setting(HANDLE archive, const char *key, const char *name,
                  DWORD type, const BYTE *value, DWORD size)
{
    struct entry entry;

    if (strlen(key) >= sizeof(entry.path) || strlen(name) >= sizeof(entry.value_name) ||
        size > MAX_SETTING_SIZE)
        return failure("Registry setting exceeds the archive limits:", key, 0);
    memset(&entry, 0, sizeof(entry));
    entry.kind = SETTING;
    entry.size = size;
    entry.flags = type;
    strcpy(entry.path, key);
    strcpy(entry.value_name, name);
    return (write_exact(archive, &entry, sizeof(entry)) &&
            (!size || write_exact(archive, value, size))) ||
           failure("Cannot archive driver settings:", key, 0);
}

static int backup(const struct installation *os, char *path)
{
    struct header header;
    struct entry end;
    struct file *file;
    char staged[MAX_PATH];
    HANDLE archive;
    unsigned long count = 0;
    int ok, settings;

    if (!make_parents(path))
        return 0;
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
        return failure("A backup already exists at:", path, 0);
    if (!collect_files(os) || !collect_settings(os, INVALID_HANDLE_VALUE))
        return 0;
    if (!files)
        return failure("No installed driver files found.", NULL, 0);
    if (!temporary_file(path, staged))
        return failure("Cannot create the backup:", path, GetLastError());
    archive = CreateFileA(staged, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, NULL);
    describe_installation(os, &header);
    ok = archive != INVALID_HANDLE_VALUE && write_exact(archive, &header, sizeof(header));
    for (settings = 0; ok && settings <= 1; ++settings) {
        for (file = files; ok && file; file = file->next) {
            if (configuration_file(file->path) == settings) {
                ok = write_file(archive, file->path);
                ++count;
            }
        }
    }
    memset(&end, 0, sizeof(end));
    if (ok)
        ok = collect_settings(os, archive) && write_exact(archive, &end, sizeof(end)) &&
             FlushFileBuffers(archive);
    if (archive != INVALID_HANDLE_VALUE)
        CloseHandle(archive);
    if (!ok || !MoveFileA(staged, path)) {
        DeleteFileA(staged);
        return failure("Cannot finish the driver backup:", path, 0);
    }
    printf("Backed up %lu files and driver settings to %s\n", count, path);
    return 1;
}

static int queue_win9x(const struct installation *os, const char *source, const char *target)
{
    char from[MAX_PATH], to[MAX_PATH], ini[MAX_PATH], queued[MAX_PATH];
    DWORD source_length = GetShortPathNameA(source, from, sizeof(from));
    DWORD target_length = GetShortPathNameA(target, to, sizeof(to));

    if (!source_length || source_length >= sizeof(from) || !target_length ||
        target_length >= sizeof(to) ||
        stricmp(strrchr(to, '\\') + 1, strrchr(target, '\\') + 1))
        return failure("Cannot schedule a locked file with this name on Windows 9x:", target, 0);
    if (!join_path(ini, os->windows, "WININIT.INI"))
        return 0;
    if (GetPrivateProfileStringA("Rename", to, "", queued, sizeof(queued), ini))
        return failure("A replacement is already queued. Restart Windows before retrying:", target, 0);
    return WritePrivateProfileStringA("Rename", to, from, ini) ||
           failure("Cannot update WININIT.INI for:", target, GetLastError());
}

/* Returns 1 for a replacement now, 2 for a replacement at reboot, or 0 on failure. */
static int replace_file(const struct installation *os, const char *source, const char *target)
{
    typedef BOOL (WINAPI *move_file_ex)(LPCSTR, LPCSTR, DWORD);
    move_file_ex move_ex;
    char previous[MAX_PATH];
    DWORD attributes, error, writable;

    if (MoveFileA(source, target))
        return 1;
    error = GetLastError();
    attributes = GetFileAttributesA(target);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return failure("Cannot replace:", target, error);
    if (attributes & FILE_ATTRIBUTE_READONLY) {
        writable = attributes & (COPY_ATTRIBUTES & ~FILE_ATTRIBUTE_READONLY);
        if (!SetFileAttributesA(target, writable ? writable : FILE_ATTRIBUTE_NORMAL))
            return failure("Cannot clear the read-only attribute on:", target, GetLastError());
    }

    if (os->version.dwPlatformId == VER_PLATFORM_WIN32_NT) {
        move_ex = (move_file_ex)GetProcAddress(GetModuleHandleA("KERNEL32.DLL"), "MoveFileExA");
        if (move_ex && move_ex(source, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return 1;
        if (move_ex && move_ex(source, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_DELAY_UNTIL_REBOOT))
            return 2;
    } else if (temporary_file(target, previous) && DeleteFileA(previous) &&
               MoveFileA(target, previous)) {
        if (MoveFileA(source, target)) {
            if (!DeleteFileA(previous))
                failure("Previous file is still saved at:", previous, GetLastError());
            return 1;
        }
        if (!MoveFileA(previous, target))
            return failure("Previous file is still saved at:", previous, GetLastError());
    } else if (queue_win9x(os, source, target)) {
        return 2;
    }
    if (attributes & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesA(target, attributes & COPY_ATTRIBUTES);
    return failure("Cannot replace driver file:", target, 0);
}

static int same_contents(const char *staged, const char *target, const struct entry *entry)
{
    BYTE other[sizeof(buffer)];
    HANDLE input, installed;
    BY_HANDLE_FILE_INFORMATION info;
    DWORD remaining = entry->size, chunk;
    int same;

    installed = CreateFileA(target, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (installed == INVALID_HANDLE_VALUE)
        return 0;
    input = CreateFileA(staged, GENERIC_READ, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    same = input != INVALID_HANDLE_VALUE && GetFileInformationByHandle(installed, &info) &&
           !info.nFileSizeHigh && info.nFileSizeLow == entry->size &&
           (info.dwFileAttributes & COPY_ATTRIBUTES) == entry->flags &&
           CompareFileTime(&info.ftLastWriteTime, &entry->modified) == 0;
    while (same && remaining) {
        chunk = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        same = read_exact(input, buffer, chunk) && read_exact(installed, other, chunk) &&
               memcmp(buffer, other, chunk) == 0;
        remaining -= chunk;
    }
    if (input != INVALID_HANDLE_VALUE)
        CloseHandle(input);
    CloseHandle(installed);
    return same;
}

static int restore_file(const struct installation *os, HANDLE archive, struct entry *entry,
                        unsigned long *queued)
{
    char staged[MAX_PATH];
    HANDLE file;
    DWORD attributes = entry->flags ? entry->flags : FILE_ATTRIBUTE_NORMAL;
    int ok, replaced;

    if (!make_parents(entry->path) || !temporary_file(entry->path, staged))
        return failure("Cannot stage:", entry->path, GetLastError());
    file = CreateFileA(staged, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    ok = file != INVALID_HANDLE_VALUE && transfer(archive, file, entry->size) &&
         SetFileTime(file, NULL, NULL, &entry->modified) && FlushFileBuffers(file);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    if (ok && same_contents(staged, entry->path, entry)) {
        DeleteFileA(staged);
        return 1;
    }
    ok = ok && SetFileAttributesA(staged, attributes);
    replaced = ok ? replace_file(os, staged, entry->path) : 0;
    if (!replaced) {
        SetFileAttributesA(staged, FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(staged);
        if (!ok)
            failure("Cannot write the staged copy of:", entry->path, 0);
        return 0;
    }
    *queued += replaced == 2;
    return 1;
}

static int registry_branch(const char *path, const char *branch)
{
    size_t length = strlen(branch);
    return !strnicmp(path, branch, length) && (!path[length] || path[length] == '\\');
}

static int valid_setting(const struct installation *os, const struct entry *entry)
{
    if (!memchr(entry->value_name, '\0', sizeof(entry->value_name)) ||
        entry->flags == REG_LINK || entry->size > MAX_SETTING_SIZE)
        return 0;
    if (os->version.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS)
        return registry_branch(entry->path, WIN9X_CLASS_KEY) || registry_branch(entry->path, VXD_KEY) ||
               registry_branch(entry->path, PRINT_KEY);
    return (registry_branch(entry->path, SERVICES_KEY) && strlen(entry->path) > strlen(SERVICES_KEY)) ||
           registry_branch(entry->path, NT_CLASS_KEY) || registry_branch(entry->path, VIDEO_KEY) ||
           registry_branch(entry->path, PRINT_KEY) || registry_branch(entry->path, DRIVERS32_KEY);
}

static int restore_setting(HANDLE archive, const struct entry *entry)
{
    BYTE *data = malloc(entry->size ? entry->size : 1);
    HKEY key;
    LONG status;

    if (!data)
        return failure("Cannot allocate memory for driver settings:", entry->path, 0);
    if (entry->size && !read_exact(archive, data, entry->size)) {
        free(data);
        return failure("Cannot read driver settings:", entry->path, 0);
    }
    status = RegCreateKeyExA(HKEY_LOCAL_MACHINE, entry->path, 0, NULL,
                            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &key, NULL);
    if (status == ERROR_SUCCESS) {
        status = RegSetValueExA(key, entry->value_name, 0, entry->flags, data, entry->size);
        RegCloseKey(key);
    }
    free(data);
    return status == ERROR_SUCCESS || failure("Cannot restore driver settings:", entry->path, status);
}

static int read_entries(const struct installation *os, HANDLE archive, const char *archive_path,
                        int apply, unsigned long *count, unsigned long *queued)
{
    struct entry entry;
    int settings = 0;
    DWORD extra;
    char last;

    *count = 0;
    while (read_exact(archive, &entry, sizeof(entry))) {
        if (entry.kind == END)
            return (*count && !entry.size && ReadFile(archive, &last, 1, &extra, NULL) && !extra) ||
                   failure("Invalid end of the Win32 backup:", archive_path, 0);
        if (!memchr(entry.path, '\0', sizeof(entry.path)))
            return failure("Invalid path in the Win32 backup:", archive_path, 0);
        if (entry.kind == FILE_DATA) {
            if (settings || (entry.flags & ~COPY_ATTRIBUTES) || !absolute_path(entry.path) ||
                !stricmp(entry.path, archive_path))
                return failure("Invalid file entry in the Win32 backup:", archive_path, 0);
            ++*count;
            if (apply && !restore_file(os, archive, &entry, queued))
                return 0;
        } else if (entry.kind == SETTING && valid_setting(os, &entry)) {
            settings = 1;
            if (apply && !restore_setting(archive, &entry))
                return 0;
        } else {
            return failure("Invalid registry entry in the Win32 backup:", archive_path, 0);
        }
        if (!apply && !transfer(archive, INVALID_HANDLE_VALUE, entry.size))
            break;
    }
    return failure("Incomplete Win32 backup:", archive_path, 0);
}

static int restore(const struct installation *os, const char *path)
{
    struct header original, current;
    unsigned long count, queued = 0;
    HANDLE archive;
    int ok;

    archive = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, NULL);
    if (archive == INVALID_HANDLE_VALUE)
        return failure("Cannot open the Win32 backup:", path, GetLastError());
    describe_installation(os, &current);
    ok = read_exact(archive, &original, sizeof(original)) &&
         memcmp(&original, &current, offsetof(struct header, windows)) == 0 &&
         memchr(original.windows, '\0', sizeof(original.windows)) &&
         !stricmp(original.windows, current.windows);
    if (!ok) {
        failure("Invalid backup or different Windows version or installation path:", path, 0);
    } else {
        ok = read_entries(os, archive, path, 0, &count, &queued) &&
             SetFilePointer(archive, sizeof(original), NULL, FILE_BEGIN) == sizeof(original) &&
             read_entries(os, archive, path, 1, &count, &queued);
    }
    CloseHandle(archive);
    if (queued)
        printf("%lu file replacements queued for restart.\n", queued);
    if (ok)
        printf("Restored %lu files and driver settings. Restart Windows.\n", count);
    return ok;
}

static int detect_windows(struct installation *os)
{
    OSVERSIONINFOA *version = &os->version;
    UINT root, system;

    memset(os, 0, sizeof(*os));
    version->dwOSVersionInfoSize = sizeof(*version);
    if (!GetVersionExA(version))
        return failure("Cannot detect the Windows version.", NULL, GetLastError());
    if (!((version->dwPlatformId == VER_PLATFORM_WIN32_WINDOWS &&
           version->dwMajorVersion == 4 &&
           (version->dwMinorVersion == 0 || version->dwMinorVersion == 10 ||
            version->dwMinorVersion == 90)) ||
          (version->dwPlatformId == VER_PLATFORM_WIN32_NT && version->dwMinorVersion == 0 &&
           (version->dwMajorVersion == 4 || version->dwMajorVersion == 5))))
        return failure("Run WIN32.BAT on Windows 95, 98, Me, NT 4.0, or 2000.", NULL, 0);
    root = GetWindowsDirectoryA(os->windows, sizeof(os->windows));
    system = GetSystemDirectoryA(os->system, sizeof(os->system));
    if (!root || root >= sizeof(os->windows) || !system || system >= sizeof(os->system))
        return failure("Cannot find the Windows installation.", NULL, 0);
    strcpy(os->boot, "C:\\");
    if (version->dwPlatformId == VER_PLATFORM_WIN32_WINDOWS &&
        GetFileAttributesA("C:\\IO.SYS") == INVALID_FILE_ATTRIBUTES)
        os->boot[0] = os->windows[0];
    return 1;
}

int main(int argc, char **argv)
{
    struct installation os;
    char folder[MAX_PATH], path[MAX_PATH];
    DWORD length;

    if (argc != 3 || !*argv[2] ||
        (stricmp(argv[1], "-backup") && stricmp(argv[1], "-restore"))) {
        fprintf(stderr, "Usage: WIN32.BAT -backup directory\n"
                        "       WIN32.BAT -restore directory\n");
        return 1;
    }
    if (!detect_windows(&os))
        return 1;
    length = GetFullPathNameA(argv[2], sizeof(folder), folder, NULL);
    if (!length || length >= sizeof(folder) || !join_path(path, folder, "WIN32.BAK") ||
        !absolute_path(path)) {
        failure("Use a local Windows directory:", argv[2], 0);
        return 1;
    }
    return (stricmp(argv[1], "-backup") ? restore(&os, path) : backup(&os, path)) ? 0 : 1;
}
