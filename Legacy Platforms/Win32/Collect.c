#include "Win32Drv.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum file_group { DRIVER_FILES, INF_FILES, ALL_FILES };

static int win9x(const struct installation *os)
{
    return os->version.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS;
}

static const char *extension(const char *path)
{
    const char *name = strrchr(path, '\\');
    const char *dot = strrchr(name ? name + 1 : path, '.');
    return dot ? dot : "";
}

static int driver_file(const char *path)
{
    static const char * const extensions[] = {
        ".SYS", ".DRV", ".VXD", ".386", ".PDR", ".MPD", ".MIN", ".ACM", ".TSP",
        ".GPD", ".PPD", ".OEM", ".NIF", ".INF", ".PNF", ".CAT"
    };
    const char *suffix = extension(path);
    unsigned i;

    for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i)
        if (!stricmp(suffix, extensions[i]))
            return 1;
    return 0;
}

static int try_file(const char *folder, const char *name, int *found)
{
    char path[MAX_PATH];
    DWORD attributes, error;

    if (!join_path(path, folder, name))
        return 0;
    attributes = GetFileAttributesA(path);
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        if (!(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            *found = 1;
            return add_file(path);
        }
    } else {
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND &&
            error != ERROR_INVALID_NAME && error != ERROR_INVALID_DRIVE && error != ERROR_NOT_READY)
            return failure("Cannot inspect a referenced driver:", path, error);
    }
    return 1;
}

static int reference(const struct installation *os, const char *token, int display)
{
    static const char * const folders[] = {
        "System32\\Drivers", "System\\IOSUBSYS", "System\\VMM32", "INF", "INF\\OTHER"
    };
    char name[MAX_PATH], folder[MAX_PATH], path[MAX_PATH], root[4];
    const char *suffix;
    DWORD length;
    unsigned i;
    int found = 0;

    if (!*token || *token == '*' || strlen(token) >= sizeof(name))
        return 1;
    if (!strnicmp(token, "\\??\\", 4))
        token += 4;
    if (!strnicmp(token, "\\SystemRoot\\", 12)) {
        if (!join_path(name, os->windows, token + 12))
            return 0;
    } else {
        length = ExpandEnvironmentStringsA(token, name, sizeof(name));
        if (!length || length > sizeof(name))
            return 1;
    }
    if (!*name || strpbrk(name, "*?%<>|\""))
        return 1;
    suffix = extension(name);
    if (display && !*suffix) {
        if (strlen(name) + 4 >= sizeof(name))
            return 1;
        strcat(name, ".DLL");
        suffix = extension(name);
    }
    if (!driver_file(name) && stricmp(suffix, ".DLL") && stricmp(suffix, ".EXE") &&
        stricmp(suffix, ".COM") && stricmp(suffix, ".BAT") && stricmp(suffix, ".FON"))
        return 1;
    if (name[1] == ':' || name[0] == '\\') {
        if (name[0] == '\\' && name[1] != '\\') {
            memcpy(root, os->windows, 3);
            root[3] = '\0';
            if (!join_path(path, root, name + 1))
                return 0;
            return add_file(path);
        }
        return name[1] != ':' || name[2] != '\\' || add_file(name);
    }
    if (!try_file(os->system, name, &found) || !try_file(os->windows, name, &found))
        return 0;
    if (!join_path(folder, os->system, "Drivers") || !try_file(folder, name, &found))
        return 0;
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); ++i)
        if (!join_path(folder, os->windows, folders[i]) || !try_file(folder, name, &found))
            return 0;
    if (!found) {
        length = SearchPathA(NULL, name, NULL, sizeof(path), path, NULL);
        if (length && length < sizeof(path))
            return add_file(path);
    }
    return 1;
}

static char *next_token(char **cursor, const char *delimiters)
{
    char *start = *cursor + strspn(*cursor, delimiters);
    int quoted = *start == '"';
    char *end;

    if (quoted)
        ++start;
    end = start + strcspn(start, quoted ? "\"" : delimiters);
    *cursor = *end ? end + 1 : end;
    *end = '\0';
    return start;
}

static int inf_references(const struct installation *os, const char *path)
{
    char line[2048];
    char *cursor, *token, *comment;
    FILE *file = fopen(path, "rt");
    int ok = 1;

    if (!file)
        return failure("Cannot read OEM INF:", path, 0);
    while (ok && fgets(line, sizeof(line), file)) {
        cursor = line + strspn(line, " \t");
        if (*cursor == '[' || *cursor == ';')
            continue;
        comment = strchr(cursor, ';');
        if (comment)
            *comment = '\0';
        while (ok && *(token = next_token(&cursor, " \t,=\r\n")))
            ok = reference(os, token, 0);
    }
    ok = ok && !ferror(file);
    fclose(file);
    return ok || failure("Cannot read driver references in:", path, 0);
}

static int scan_directory(const struct installation *os, const char *directory,
                          enum file_group group, int recursive, int oem)
{
    WIN32_FIND_DATAA entry;
    char path[MAX_PATH];
    HANDLE search;
    DWORD error;
    const char *suffix;
    int ok = 1;

    if (!join_path(path, directory, "*"))
        return 0;
    search = FindFirstFileA(path, &entry);
    if (search == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
               failure("Cannot list driver files in:", directory, error);
    }
    do {
        if (!strcmp(entry.cFileName, ".") || !strcmp(entry.cFileName, "..") ||
            (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        if (!(ok = join_path(path, directory, entry.cFileName)))
            break;
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive && stricmp(entry.cFileName, "etc"))
                ok = scan_directory(os, path, group, 1, oem || !stricmp(entry.cFileName, "OTHER"));
            continue;
        }
        suffix = extension(entry.cFileName);
        if (group == ALL_FILES || (group == DRIVER_FILES && driver_file(entry.cFileName)) ||
            (group == INF_FILES &&
             (!stricmp(suffix, ".INF") || !stricmp(suffix, ".PNF") || !stricmp(suffix, ".CAT")))) {
            ok = add_file(path);
            if (ok && !stricmp(suffix, ".INF") && (oem || !strnicmp(entry.cFileName, "OEM", 3)))
                ok = inf_references(os, path);
        }
    } while (ok && FindNextFileA(search, &entry));
    error = GetLastError();
    FindClose(search);
    return ok && (error == ERROR_NO_MORE_FILES || failure("Cannot finish listing:", directory, error));
}

static int scan_child(const struct installation *os, const char *root, const char *child,
                      enum file_group group, int recursive)
{
    char path[MAX_PATH];
    return join_path(path, root, child) && scan_directory(os, path, group, recursive, 0);
}

enum startup_type { CONFIG_SYS, AUTOEXEC_BAT, SYSTEM_INI };

static int find_dos_command(const char *boot, const char *name, char *path)
{
    static const char * const extensions[] = { ".COM", ".EXE", ".BAT" };
    char expanded[MAX_PATH];
    unsigned i;
    DWORD length = ExpandEnvironmentStringsA(name, expanded, sizeof(expanded));

    if (!length || length > sizeof(expanded))
        return 0;
    for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i) {
        length = SearchPathA(boot, expanded, extensions[i], MAX_PATH, path, NULL);
        if (length && length < MAX_PATH)
            return 1;
    }
    for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i) {
        length = SearchPathA(NULL, expanded, extensions[i], MAX_PATH, path, NULL);
        if (length && length < MAX_PATH)
            return 1;
    }
    return 0;
}

static int startup_files(const struct installation *os, const char *folder, const char *name,
                         enum startup_type type)
{
    char path[MAX_PATH], line[1024], command[MAX_PATH];
    char *cursor, *word;
    DWORD attributes, error;
    FILE *file;
    int ok = 1, driver_directive, ini_driver_section = 0;

    if (!join_path(path, folder, name) || !add_file(path))
        return 0;
    attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    file = fopen(path, "rt");
    if (!file)
        return failure("Cannot open startup settings:", path, 0);
    while (ok && fgets(line, sizeof(line), file)) {
        cursor = line + strspn(line, " \t@");
        word = next_token(&cursor, " \t=\r\n");
        if (!*word || *word == ';' || *word == ':' || !stricmp(word, "REM"))
            continue;
        if (type == SYSTEM_INI && *word == '[') {
            ini_driver_section = !stricmp(word, "[drivers]") || !stricmp(word, "[drivers32]") ||
                                 !stricmp(word, "[mci]");
            continue;
        }
        if (type == AUTOEXEC_BAT) {
            if (!stricmp(word, "LH") || !stricmp(word, "LOADHIGH") || !stricmp(word, "CALL")) {
                do {
                    word = next_token(&cursor, " \t\r\n");
                } while (*word == '/');
            }
            if (!*word || strpbrk(word, "*?<>|"))
                continue;
            if (!*extension(word)) {
                if (!find_dos_command(folder, word, command))
                    continue;
                word = command;
            }
            driver_directive = 1;
        } else {
            driver_directive = !stricmp(word, "device") || !stricmp(word, "devicehigh") ||
                               !stricmp(word, "install") || !stricmp(word, "installhigh");
            if (type == SYSTEM_INI)
                driver_directive = driver_directive || ini_driver_section ||
                                   driver_file(word) || !stricmp(word, "drivers");
            cursor += strspn(cursor, " \t=");
            do {
                word = next_token(&cursor, " \t\r\n");
            } while (driver_directive && *word == '/');
        }
        if (driver_directive && *word) {
            if (word[1] != ':' && word[0] != '\\') {
                int found = 0;
                ok = try_file(folder, word, &found);
                if (!ok || found)
                    continue;
            } else if (type != SYSTEM_INI && word[0] == '\\' && word[1] != '\\') {
                int found = 0;
                ok = try_file(os->boot, word + 1, &found);
                if (!ok || found)
                    continue;
            }
            ok = reference(os, word, 0);
        }
    }
    ok = ok && !ferror(file);
    fclose(file);
    return ok;
}

int collect_files(const struct installation *os)
{
    char path[MAX_PATH];

    if (!scan_directory(os, os->system, DRIVER_FILES, 0, 0) ||
        !scan_child(os, os->system, "Drivers", ALL_FILES, 1) ||
        !scan_child(os, os->system, "Spool\\Drivers", ALL_FILES, 1) ||
        !scan_child(os, os->windows, "INF", INF_FILES, 1))
        return 0;
    if (!win9x(os))
        return 1;
    return scan_directory(os, os->windows, DRIVER_FILES, 0, 0) &&
           scan_child(os, os->system, "IOSUBSYS", ALL_FILES, 1) &&
           scan_child(os, os->system, "VMM32", ALL_FILES, 1) &&
           scan_child(os, os->windows, "System32\\Drivers", ALL_FILES, 1) &&
           join_path(path, os->windows, "WIN.INI") && add_file(path) &&
           join_path(path, os->windows, "PROTOCOL.INI") && add_file(path) &&
           startup_files(os, os->windows, "SYSTEM.INI", SYSTEM_INI) &&
           startup_files(os, os->boot, "CONFIG.SYS", CONFIG_SYS) &&
           startup_files(os, os->boot, "AUTOEXEC.BAT", AUTOEXEC_BAT);
}

static int driver_value(const struct installation *os, const char *key,
                        const char *name, char *value, DWORD type)
{
    static const char * const names[] = {
        "ImagePath", "StaticVxD", "PortDriver", "NTMPDriver", "Driver", "DriverPath",
        "InstalledDisplayDrivers", "UserModeDriverName", "DllName", "InfPath", "ServiceDll",
        "Configuration File", "Data File", "Help File", "Dependent Files"
    };
    unsigned i;
    char *cursor, *token;
    int display = !stricmp(name, "InstalledDisplayDrivers");

    if (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ)
        return 1;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (!stricmp(name, names[i]))
            break;
    if (i == sizeof(names) / sizeof(names[0]) && stricmp(key, DRIVERS32_KEY))
        return 1;
    if (type == REG_MULTI_SZ) {
        while (*value) {
            if (!reference(os, value, display))
                return 0;
            value += strlen(value) + 1;
        }
        return 1;
    }
    cursor = value + strspn(value, " \t");
    /* An unquoted ImagePath can contain spaces in a directory name. */
    if (*cursor != '"' && strchr(cursor, '\\') && *extension(cursor)) {
        if (driver_file(cursor) || !stricmp(extension(cursor), ".DLL"))
            return reference(os, cursor, display);
    }
    while (*(token = next_token(&cursor, " ,\t\r\n")))
        if (!reference(os, token, display))
            return 0;
    return 1;
}

static int registry_tree(const struct installation *os, HKEY key, const char *path,
                         HANDLE archive, int skip_enum)
{
    BYTE *value;
    char name[512], child_path[MAX_PATH];
    HKEY child;
    DWORD max_value, index, length, size, type;
    LONG status;
    int ok = 1;

    status = RegQueryInfoKeyA(key, NULL, NULL, NULL, NULL, NULL, NULL,
                              NULL, NULL, &max_value, NULL, NULL);
    if (status != ERROR_SUCCESS || max_value > 16UL * 1024 * 1024)
        return failure("Cannot read driver registry key:", path, status);
    value = malloc(max_value + 2);
    if (!value)
        return failure("Out of memory reading driver settings:", path, 0);
    for (index = 0; ok; ++index) {
        size = max_value;
        length = sizeof(name);
        status = RegEnumValueA(key, index, name, &length, NULL, &type, value, &size);
        if (status != ERROR_SUCCESS)
            break;
        if (type == REG_LINK)
            continue;
        value[size] = value[size + 1] = 0;
        ok = archive == INVALID_HANDLE_VALUE ? driver_value(os, path, name, (char *)value, type) :
             write_setting(archive, path, name, type, value, size);
    }
    free(value);
    if (!ok)
        return 0;
    if (status != ERROR_NO_MORE_ITEMS)
        return failure("Cannot enumerate driver settings:", path, status);
    for (index = 0; ok; ++index) {
        status = RegEnumKeyA(key, index, name, sizeof(name));
        if (status != ERROR_SUCCESS)
            break;
        if (skip_enum && !stricmp(name, "Enum"))
            continue;
        if (!join_path(child_path, path, name))
            return 0;
        status = RegOpenKeyExA(key, name, 0, KEY_READ, &child);
        if (status != ERROR_SUCCESS)
            return failure("Cannot open driver settings:", child_path, status);
        ok = registry_tree(os, child, child_path, archive, 0);
        RegCloseKey(child);
    }
    return ok && (status == ERROR_NO_MORE_ITEMS || failure("Cannot enumerate driver keys:", path, status));
}

static int collect_branch(const struct installation *os, const char *path, HANDLE archive)
{
    HKEY key;
    LONG status = RegOpenKeyExA(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key);
    int ok;

    if (status == ERROR_FILE_NOT_FOUND)
        return 1;
    if (status != ERROR_SUCCESS)
        return failure("Cannot open the driver registry branch:", path, status);
    ok = registry_tree(os, key, path, archive, 0);
    RegCloseKey(key);
    return ok;
}

static int collect_services(const struct installation *os, HANDLE archive)
{
    HKEY services, key;
    char name[256], path[MAX_PATH];
    DWORD index, type, value, size;
    LONG status, type_status;
    int ok = 1;

    status = RegOpenKeyExA(HKEY_LOCAL_MACHINE, SERVICES_KEY, 0, KEY_READ, &services);
    if (status != ERROR_SUCCESS)
        return failure("Cannot open the Windows services registry key.", NULL, status);
    for (index = 0; ok; ++index) {
        status = RegEnumKeyA(services, index, name, sizeof(name));
        if (status != ERROR_SUCCESS)
            break;
        status = RegOpenKeyExA(services, name, 0, KEY_READ, &key);
        if (status != ERROR_SUCCESS)
            break;
        size = sizeof(value);
        type_status = RegQueryValueExA(key, "Type", NULL, &type, (BYTE *)&value, &size);
        if (type_status == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(value) &&
            (value & (SERVICE_KERNEL_DRIVER | SERVICE_FILE_SYSTEM_DRIVER | SERVICE_RECOGNIZER_DRIVER)))
            ok = join_path(path, SERVICES_KEY, name) && registry_tree(os, key, path, archive, 1);
        RegCloseKey(key);
    }
    RegCloseKey(services);
    return ok && (status == ERROR_NO_MORE_ITEMS || failure("Cannot enumerate driver services.", NULL, status));
}

int collect_settings(const struct installation *os, HANDLE archive)
{
    if (win9x(os))
        return collect_branch(os, WIN9X_CLASS_KEY, archive) && collect_branch(os, VXD_KEY, archive) &&
               collect_branch(os, PRINT_KEY, archive);
    return collect_services(os, archive) && collect_branch(os, NT_CLASS_KEY, archive) &&
           collect_branch(os, VIDEO_KEY, archive) && collect_branch(os, PRINT_KEY, archive) &&
           collect_branch(os, DRIVERS32_KEY, archive);
}
