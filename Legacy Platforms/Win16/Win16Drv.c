/* Build with Open Watcom: wcl -0 -bt=dos -ms -os -k8192 -fe=WIN16DRV.EXE Win16Drv.c */
#include <ctype.h>
#include <direct.h>
#include <dos.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PATH_SIZE 128
#define FILE_ATTRIBUTES (_A_RDONLY | _A_HIDDEN | _A_SYSTEM | _A_ARCH)

static const char signature[] = "WIN16D1";
static const char * const startup_names[] = {
    "CONFIG.SYS", "FDCONFIG.SYS", "AUTOEXEC.BAT", "FDAUTO.BAT"
};
static const char * const windows_ini_names[] = {
    "WIN.INI", "SYSTEM.INI", "SYSTEM.CB", "CONTROL.INI", "PROTOCOL.INI"
};

struct file {
    struct file *next;
    char *path;
};

/* The v1 archive uses little-endian DOS integers and fixed-size records. */
#pragma pack(1)
struct record {
    char path[PATH_SIZE];
    unsigned long size;
    unsigned date, time, attributes;
};
#pragma pack()

static char boot_drive;
static int dos_major;
static struct file *files;
static struct file **tail = &files;
static unsigned file_count;
static char buffer[4096];

static int problem(const char *message, const char *path)
{
    fprintf(stderr, "%s%s%s\n", message, path ? " " : "", path ? path : "");
    return 0;
}

static int join(char *path, const char *directory, const char *name)
{
    size_t length = strlen(directory);
    int separator = length && directory[length - 1] != '\\';

    if (length + separator + strlen(name) >= PATH_SIZE)
        return 0;
    strcpy(path, directory);
    if (separator)
        strcat(path, "\\");
    strcat(path, name);
    return 1;
}

static int valid_path(const char *path)
{
    const char *start, *end, *dot;
    size_t base;

    if (strlen(path) < 4 || !isalpha((unsigned char)path[0]) ||
        path[1] != ':' || path[2] != '\\')
        return 0;
    for (start = path + 3; ; start = end + 1) {
        end = start;
        dot = NULL;
        while (*end && *end != '\\') {
            if ((unsigned char)*end <= ' ' || strchr("\"*/:<>?[]|", *end))
                return 0;
            if (*end == '.') {
                if (dot)
                    return 0;
                dot = end;
            }
            ++end;
        }
        base = (dot ? dot : end) - start;
        if (base == 0 || base > 8 || (dot && (end - dot < 2 || end - dot > 4)))
            return 0;
        if ((base == 3 && (!strnicmp(start, "CON", 3) || !strnicmp(start, "AUX", 3) ||
                           !strnicmp(start, "NUL", 3) || !strnicmp(start, "PRN", 3))) ||
            (base == 4 && isdigit((unsigned char)start[3]) &&
             (!strnicmp(start, "COM", 3) || !strnicmp(start, "LPT", 3))) ||
            (base == 6 && !strnicmp(start, "CLOCK$", 6)))
            return 0;
        if (!*end)
            return 1;
    }
}

static int ordinary_file(const char *path, unsigned *attributes)
{
    return _dos_getfileattr(path, attributes) == 0 && !(*attributes & ~FILE_ATTRIBUTES);
}

static const char *extension(const char *path)
{
    const char *name = strrchr(path, '\\');
    const char *dot = strrchr(name ? name + 1 : path, '.');
    return dot ? dot : "";
}

static int startup_file(const char *path)
{
    unsigned i;
    if (toupper((unsigned char)path[0]) != boot_drive)
        return 0;
    for (i = 0; i < sizeof(startup_names) / sizeof(startup_names[0]); ++i)
        if (!stricmp(path + 3, startup_names[i]))
            return 1;
    return 0;
}

enum restore_phase { DRIVER_FILES, WINDOWS_SETTINGS, DOS_STARTUP };

static enum restore_phase file_phase(const char *path)
{
    const char *name = strrchr(path, '\\') + 1;
    unsigned i;

    if (startup_file(path))
        return DOS_STARTUP;
    for (i = 0; i < sizeof(windows_ini_names) / sizeof(windows_ini_names[0]); ++i)
        if (!stricmp(name, windows_ini_names[i]))
            return WINDOWS_SETTINGS;
    return DRIVER_FILES;
}

static int remember(const char *path)
{
    struct file *entry;
    for (entry = files; entry; entry = entry->next)
        if (!stricmp(entry->path, path))
            return 1;
    entry = malloc(sizeof(*entry) + strlen(path) + 1);
    if (!entry)
        return problem("Out of memory while collecting startup files.", NULL);
    entry->path = (char *)(entry + 1);
    strcpy(entry->path, path);
    entry->next = NULL;
    *tail = entry;
    tail = &entry->next;
    ++file_count;
    return 1;
}

static char *word(char **cursor, const char *delimiters)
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

static int expand(const char *token, char *output)
{
    char variable[PATH_SIZE];
    const char *end, *value;
    size_t length;
    size_t written = 0;

    while (*token) {
        value = token;
        length = 1;
        if (*token == '%') {
            end = strchr(++token, '%');
            if (!end || end == token || end - token >= sizeof(variable))
                return 0;
            memcpy(variable, token, end - token);
            variable[end - token] = '\0';
            value = getenv(strupr(variable));
            if (!value)
                return 0;
            length = strlen(value);
            token = end;
        }
        if (written + length >= PATH_SIZE)
            return 0;
        memcpy(output + written, value, length);
        written += length;
        ++token;
    }
    output[written] = '\0';
    return written != 0;
}

static int lookup(const char *directory, const char *name, int command, char *path)
{
    static const char * const suffixes[] = { ".COM", ".EXE", ".BAT" };
    char candidate[PATH_SIZE];
    char full[PATH_SIZE];
    size_t length;
    unsigned attributes, i;

    if (!join(candidate, directory, name))
        return 0;
    if (!_fullpath(full, candidate, sizeof(full)))
        return 0;
    if (!command || *extension(full)) {
        if (!valid_path(full) || !ordinary_file(full, &attributes))
            return 0;
        strcpy(path, full);
        return 1;
    }
    length = strlen(full);
    if (length + 4 >= sizeof(full))
        return 0;
    for (i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        strcpy(full + length, suffixes[i]);
        if (valid_path(full) && ordinary_file(full, &attributes)) {
            strcpy(path, full);
            return 1;
        }
    }
    return 0;
}

static int resolve(const char *token, int command, int search_path, char *path)
{
    char name[PATH_SIZE], directory[PATH_SIZE];
    const char *list, *end;
    char root[] = "C:\\";
    size_t length;

    if (!expand(token, name))
        return 0;
    root[0] = boot_drive;
    if (name[1] == ':') {
        root[0] = name[0];
        return lookup(root, name + 2 + (name[2] == '\\'), command, path);
    }
    if (lookup(root, name + (name[0] == '\\'), command, path))
        return 1;
    if (!search_path || strchr(name, '\\'))
        return 0;
    list = getenv("PATH");
    while (list && *list) {
        length = strcspn(list, ";");
        end = list + length;
        if (length && length < sizeof(directory)) {
            memcpy(directory, list, length);
            directory[length] = '\0';
            if (lookup(directory, name, command, path))
                return 1;
        }
        list = *end ? end + 1 : end;
    }
    return 0;
}

static char *skip_switches(char **cursor)
{
    char *token = word(cursor, " \t\r\n");
    while (*token == '/')
        token = word(cursor, " \t\r\n");
    return token;
}

static int collect_config(char *line)
{
    char path[PATH_SIZE];
    char *keyword, *token, *choices;
    int install;

    line += strspn(line, " \t!");
    choices = line + strspn(line, "0123456789?");
    if (choices > line && choices[-1] == '?')
        line = choices + strspn(choices, " \t!");
    keyword = word(&line, " \t=?\r\n");
    install = !stricmp(keyword, "INSTALL") || !stricmp(keyword, "INSTALLHIGH");
    if (!install && stricmp(keyword, "DEVICE") && stricmp(keyword, "DEVICEHIGH"))
        return 1;
    line += strspn(line, " \t=?");
    token = skip_switches(&line);
    if (!resolve(token, install, 0, path))
        return problem("Cannot find the driver referenced by CONFIG.SYS or FDCONFIG.SYS:", token);
    return remember(path);
}

static char *startup_command(char **line)
{
    char *token = word(line, " \t\r\n");
    char *comparison;

    if (stricmp(token, "IF"))
        return token;
    token = word(line, " \t\r\n");
    if (!stricmp(token, "NOT"))
        token = word(line, " \t\r\n");
    if (!stricmp(token, "EXIST") || !stricmp(token, "ERRORLEVEL")) {
        word(line, " \t\r\n");
        return word(line, " \t\r\n");
    }
    /* A simple string comparison can be quoted or a single token. */
    comparison = strstr(token, "==");
    if (comparison && comparison[2])
        return word(line, " \t\r\n");
    if (!strncmp(*line, "==", 2)) {
        *line += 2;
        word(line, " \t\r\n");
        return word(line, " \t\r\n");
    }
    return "";
}

static int collect_batch(char *line)
{
    char path[PATH_SIZE];
    char *token;
    const char *suffix;
    int explicit_command = 0;

    line += strspn(line, " \t@");
    token = startup_command(&line);
    if (!*token || *token == ':' || !stricmp(token, "REM"))
        return 1;
    while (!stricmp(token, "LH") || !stricmp(token, "LOADHIGH") ||
           !stricmp(token, "HILOAD") || !stricmp(token, "CALL")) {
        explicit_command = 1;
        token = skip_switches(&line);
    }
    if (resolve(token, 1, 1, path)) {
        suffix = extension(path);
        if (!stricmp(suffix, ".COM") || !stricmp(suffix, ".EXE") || !stricmp(suffix, ".BAT"))
            return remember(path);
    }
    if (explicit_command)
        fprintf(stderr, "Could not resolve startup command %s.\n", token);
    return 1;
}

static int collect_dos_files(void)
{
    struct file *entry;
    char path[] = "C:\\FDCONFIG.SYS";
    char line[512];
    FILE *input;
    unsigned i, attributes, error;
    int config, ok;
    char *start;

    path[0] = boot_drive;
    for (i = 0; i < sizeof(startup_names) / sizeof(startup_names[0]); ++i) {
        strcpy(path + 3, startup_names[i]);
        error = _dos_getfileattr(path, &attributes);
        if (error == 2)
            continue;
        if (error || (attributes & ~FILE_ATTRIBUTES))
            return problem("Cannot read startup file:", path);
        if (!remember(path))
            return 0;
    }
    for (entry = files; entry; entry = entry->next) {
        config = startup_file(entry->path) && !stricmp(extension(entry->path), ".SYS");
        if (!config && stricmp(extension(entry->path), ".BAT"))
            continue;
        input = fopen(entry->path, "rt");
        if (!input)
            return problem("Cannot open startup file:", entry->path);
        ok = 1;
        while (ok && fgets(line, sizeof(line), input)) {
            if (!strchr(line, '\n') && strlen(line) == sizeof(line) - 1) {
                ok = problem("Startup line is too long in:", entry->path);
                break;
            }
            start = line + strspn(line, " \t");
            ok = config ? collect_config(start) : collect_batch(start);
        }
        if (ferror(input))
            ok = problem("Cannot read startup file:", entry->path);
        fclose(input);
        if (!ok)
            return 0;
    }
    return 1;
}

static int windows_directory(const char *candidate, char *root)
{
    char path[PATH_SIZE];

    return _fullpath(root, candidate, PATH_SIZE) &&
           lookup(root, "WIN.INI", 0, path) &&
           (lookup(root, "WIN.COM", 0, path) || lookup(root, "WIN86.COM", 0, path) ||
            lookup(root, "WIN286.COM", 0, path) || lookup(root, "WIN386.COM", 0, path)) &&
           !lookup(root, "SYSTEM\\VMM32.VXD", 0, path);
}

static int find_windows(char *root)
{
    const char *candidate = getenv("WINDIR");
    const char *list = getenv("PATH");
    char directory[PATH_SIZE];
    char default_root[] = "C:\\WINDOWS";
    size_t length;

    if (windows_directory(".", root) ||
        (candidate && *candidate && windows_directory(candidate, root)))
        return 1;
    while (list && *list) {
        length = strcspn(list, ";");
        if (length && length < sizeof(directory)) {
            memcpy(directory, list, length);
            directory[length] = '\0';
            if (windows_directory(directory, root))
                return 1;
        }
        list += length;
        if (*list)
            ++list;
    }
    default_root[0] = boot_drive;
    if (windows_directory(default_root, root))
        return 1;
    default_root[0] = 'C';
    return boot_drive != 'C' && windows_directory(default_root, root);
}

static int windows_driver(const char *name, int libraries)
{
    static const char * const extensions[] = {
        ".DRV", ".386", ".VXD", ".SYS", ".DOS", ".NIF",
        ".FON", ".GRB", ".2GR", ".3GR", ".ACM", ".TSP"
    };
    const char *suffix = extension(name);
    unsigned i;

    if (libraries && !stricmp(suffix, ".DLL"))
        return 1;
    for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); ++i)
        if (!stricmp(suffix, extensions[i]))
            return 1;
    return 0;
}

static int scan_windows_drivers(const char *directory, int libraries)
{
    struct find_t entry;
    char path[PATH_SIZE];
    unsigned error, attributes;

    if (!join(path, directory, "*.*"))
        return problem("Windows driver directory path is too long:", directory);
    error = _dos_findfirst(path, FILE_ATTRIBUTES, &entry);
    while (!error) {
        if (windows_driver(entry.name, libraries) &&
            join(path, directory, entry.name) && valid_path(path) &&
            ordinary_file(path, &attributes) && !remember(path))
            return 0;
        error = _dos_findnext(&entry);
    }
    return error == 18 || error == 2 || error == 3 ||
           problem("Cannot list Windows drivers in:", directory);
}

struct windows_paths {
    char root[PATH_SIZE];
    char system[PATH_SIZE];
    char network[PATH_SIZE];
};

static int windows_reference(const struct windows_paths *windows, const char *token, int printer)
{
    char name[PATH_SIZE], path[PATH_SIZE], drive[] = "C:\\";
    size_t length;

    if (!*token || *token == '*' || !expand(token, name))
        return 1;
    if (printer && !*extension(name)) {
        length = strlen(name);
        if (length + 4 >= sizeof(name) || strchr(name, ':') == name + length - 1)
            return 1;
        strcat(name, ".DRV");
    }
    if (!windows_driver(name, 1))
        return 1;
    if (name[0] == '\\') {
        drive[0] = windows->root[0];
        if (lookup(drive, name + 1, 0, path))
            return remember(path);
    } else if (name[1] != ':' &&
               (lookup(windows->root, name, 0, path) ||
                lookup(windows->system, name, 0, path) ||
                (*windows->network && lookup(windows->network, name, 0, path)))) {
        return remember(path);
    } else if (resolve(name, 0, 1, path)) {
        return remember(path);
    }
    fprintf(stderr, "Could not resolve Windows driver %s.\n", token);
    return 1;
}

static void windows_network_directory(struct windows_paths *windows, char *value)
{
    char directory[PATH_SIZE], candidate[PATH_SIZE];
    char drive[] = "C:\\";
    char *token = word(&value, " \t;\r\n");

    if (!expand(token, directory))
        return;
    if (directory[1] == ':') {
        strcpy(candidate, directory);
    } else if (directory[0] == '\\') {
        drive[0] = windows->root[0];
        if (!join(candidate, drive, directory + 1))
            return;
    } else if (!join(candidate, windows->root, directory)) {
        return;
    }
    if (!_fullpath(windows->network, candidate, sizeof(windows->network)))
        windows->network[0] = '\0';
}

enum ini_section {
    INI_OTHER, INI_BOOT, INI_DRIVERS, INI_NETWORK, INI_PRINTERS, INI_WINDOWS
};

static enum ini_section windows_section(const char *name)
{
    if (!stricmp(name, "boot"))
        return INI_BOOT;
    if (!stricmp(name, "386enh") || !stricmp(name, "drivers") || !stricmp(name, "mci"))
        return INI_DRIVERS;
    if (!stricmp(name, "network drivers"))
        return INI_NETWORK;
    if (!stricmp(name, "devices") || !stricmp(name, "printerports"))
        return INI_PRINTERS;
    if (!stricmp(name, "windows"))
        return INI_WINDOWS;
    return INI_OTHER;
}

static int windows_ini(FILE *input, struct windows_paths *windows, int find_network)
{
    char line[1024];
    char *key, *value, *end, *token;
    enum ini_section section = INI_OTHER;
    int printer;

    while (fgets(line, sizeof(line), input)) {
        if (!strchr(line, '\n') && strlen(line) == sizeof(line) - 1)
            return problem("Windows INI line is too long.", NULL);
        key = line + strspn(line, " \t");
        if (*key == '[' && (end = strchr(key + 1, ']')) != NULL) {
            *end = '\0';
            section = windows_section(key + 1);
            continue;
        }
        if (section == INI_OTHER || *key == ';' || (value = strchr(key, '=')) == NULL)
            continue;
        end = value++;
        while (end > key && (end[-1] == ' ' || end[-1] == '\t'))
            --end;
        *end = '\0';
        if ((end = strchr(value, ';')) != NULL)
            *end = '\0';
        if (find_network) {
            if (section == INI_NETWORK && !stricmp(key, "devdir"))
                windows_network_directory(windows, value);
            continue;
        }
        printer = section == INI_PRINTERS;
        if (section == INI_WINDOWS) {
            if (stricmp(key, "device") || (value = strchr(value, ',')) == NULL)
                continue;
            ++value;
            printer = 1;
        }
        if ((section == INI_BOOT && (!stricmp(key, "shell") || !stricmp(key, "taskman.exe"))) ||
            (section == INI_NETWORK && !stricmp(key, "devdir")))
            continue;
        while (*(token = word(&value, " \t,\r\n"))) {
            if (!windows_reference(windows, token, printer))
                return 0;
            if (printer)
                break;
        }
    }
    return !ferror(input);
}

static int save_windows_ini(struct windows_paths *windows, const char *directory, const char *name)
{
    char path[PATH_SIZE];
    FILE *input;
    unsigned attributes, error;
    int ok;

    if (!join(path, directory, name) || !valid_path(path))
        return problem("Invalid Windows INI path:", directory);
    error = _dos_getfileattr(path, &attributes);
    if (error == 2 || error == 3)
        return 1;
    if (error || (attributes & ~FILE_ATTRIBUTES) || !(input = fopen(path, "rt")))
        return problem("Cannot open Windows INI file:", path);
    ok = remember(path);
    if (ok && !stricmp(name, "SYSTEM.INI"))
        ok = windows_ini(input, windows, 1) && fseek(input, 0, SEEK_SET) == 0;
    if (ok)
        ok = windows_ini(input, windows, 0);
    fclose(input);
    return ok || problem("Cannot read Windows INI file:", path);
}

static int collect_windows_files(void)
{
    static const char * const packed_drivers[] = {
        "WIN100.BIN", "WIN100.OVL", "WIN200.BIN", "WIN200.OVL", "WIN386.EXE"
    };
    static const char * const network_loaders[] = { "PROTMAN.EXE", "NETBIND.COM" };
    struct windows_paths windows;
    char path[PATH_SIZE];
    unsigned i;

    if (!find_windows(windows.root))
        return problem("Windows 1.x through 3.11 not found. Run from its Windows directory.", NULL);
    printf("Windows directory %s\n", windows.root);
    windows.network[0] = '\0';
    if (!join(windows.system, windows.root, "SYSTEM"))
        return problem("Windows system directory path is too long:", windows.root);
    for (i = 0; i < sizeof(packed_drivers) / sizeof(packed_drivers[0]); ++i)
        if ((lookup(windows.root, packed_drivers[i], 0, path) ||
             lookup(windows.system, packed_drivers[i], 0, path)) && !remember(path))
            return 0;
    for (i = 0; i < sizeof(windows_ini_names) / sizeof(windows_ini_names[0]); ++i)
        if (!save_windows_ini(&windows, windows.root, windows_ini_names[i]))
            return 0;
    if (*windows.network) {
        if (!save_windows_ini(&windows, windows.network, "PROTOCOL.INI") ||
            !scan_windows_drivers(windows.network, 0))
            return 0;
    }
    for (i = 0; i < sizeof(network_loaders) / sizeof(network_loaders[0]); ++i)
        if ((lookup(*windows.network ? windows.network : windows.root, network_loaders[i], 0, path) ||
             lookup(windows.system, network_loaders[i], 0, path)) && !remember(path))
            return 0;
    return scan_windows_drivers(windows.root, 0) && scan_windows_drivers(windows.system, 1);
}

static int make_parent_directories(char *path)
{
    char *separator;
    unsigned attributes;
    int ok;

    for (separator = path + 3; (separator = strchr(separator, '\\')) != NULL; ++separator) {
        *separator = '\0';
        ok = mkdir(path) == 0 ||
             (_dos_getfileattr(path, &attributes) == 0 && (attributes & _A_SUBDIR));
        *separator = '\\';
        if (!ok)
            return problem("Cannot create a parent directory for:", path);
    }
    return 1;
}

static FILE *create_file(const char *path)
{
    FILE *file;
    int handle, flags = O_WRONLY | O_CREAT | O_BINARY;
    unsigned attributes;

    /* DOS 2 supports ordinary create but has no create-new interrupt. */
    if (dos_major == 2) {
        if (_dos_getfileattr(path, &attributes) != 2)
            return NULL;
    } else {
        flags |= O_EXCL;
    }
    handle = open(path, flags, S_IREAD | S_IWRITE);
    if (handle < 0)
        return NULL;
    file = fdopen(handle, "wb");
    if (!file) {
        close(handle);
        remove(path);
    }
    return file;
}

static int transfer(FILE *input, FILE *output, unsigned long size)
{
    unsigned chunk;
    while (size) {
        chunk = size > sizeof(buffer) ? sizeof(buffer) : (unsigned)size;
        if (fread(buffer, 1, chunk, input) != chunk ||
            (output && fwrite(buffer, 1, chunk, output) != chunk))
            return 0;
        size -= chunk;
    }
    return 1;
}

static int write_record(FILE *archive, const char *path)
{
    struct record record;
    long size;
    FILE *input = fopen(path, "rb");
    int ok;

    if (!input)
        return problem("Cannot open:", path);
    memset(&record, 0, sizeof(record));
    strcpy(record.path, path);
    size = filelength(fileno(input));
    record.size = size;
    ok = size >= 0 && ordinary_file(path, &record.attributes) &&
         _dos_getftime(fileno(input), &record.date, &record.time) == 0 &&
         fwrite(&record, sizeof(record), 1, archive) == 1 &&
         transfer(input, archive, record.size);
    fclose(input);
    if (!ok)
        return problem("Cannot back up:", path);
    printf("Saved %s\n", path);
    return 1;
}

static int scratch_path(char *scratch, const char *path, char kind)
{
    unsigned i, attributes, error;
    char *name;

    strcpy(scratch, path);
    name = strrchr(scratch, '\\') + 1;
    if (name - scratch + 12 >= PATH_SIZE)
        return 0;
    for (i = 0; i < 256; ++i) {
        sprintf(name, "D%c%04X.TMP", kind, i);
        if (!stricmp(scratch, path))
            continue;
        error = _dos_getfileattr(scratch, &attributes);
        if (error == 2)
            return 1;
        if (error)
            break;
    }
    return 0;
}

static int backup(char *archive_path)
{
    FILE *archive;
    struct file *entry;
    char staged[PATH_SIZE];
    unsigned attributes;
    int ok;
    enum restore_phase phase;

    if (!collect_dos_files() || !collect_windows_files() || !make_parent_directories(archive_path))
        return 0;
    if (_dos_getfileattr(archive_path, &attributes) != 2 ||
        !scratch_path(staged, archive_path, 'B'))
        return problem("Cannot create a new backup at:", archive_path);
    archive = create_file(staged);
    if (!archive)
        return problem("Cannot create:", staged);

    ok = fwrite(signature, sizeof(signature), 1, archive) == 1 &&
         fputc(boot_drive, archive) != EOF &&
         fwrite(&file_count, sizeof(file_count), 1, archive) == 1;
    for (phase = DRIVER_FILES; ok && phase <= DOS_STARTUP; ++phase)
        for (entry = files; ok && entry; entry = entry->next)
            if (file_phase(entry->path) == phase)
                ok = write_record(archive, entry->path);
    if (fclose(archive) != 0)
        ok = 0;
    if (!ok || rename(staged, archive_path) != 0) {
        remove(staged);
        return problem("Backup failed:", archive_path);
    }
    printf("Backed up %u file(s) to %s\n", file_count, archive_path);
    return 1;
}

static int restore_record(FILE *archive, struct record *record)
{
    char staged[PATH_SIZE], previous[PATH_SIZE];
    unsigned old_attributes;
    int ok, had_previous;
    FILE *output;

    if (!make_parent_directories(record->path) || !scratch_path(staged, record->path, 'N'))
        return problem("Cannot stage:", record->path);
    output = create_file(staged);
    if (!output)
        return problem("Cannot create:", staged);
    ok = transfer(archive, output, record->size) && fflush(output) == 0 &&
         _dos_setftime(fileno(output), record->date, record->time) == 0;
    if (fclose(output) != 0)
        ok = 0;
    had_previous = ordinary_file(record->path, &old_attributes);
    if (ok && had_previous) {
        ok = scratch_path(previous, record->path, 'O') &&
             rename(record->path, previous) == 0;
    }
    if (ok) {
        if (rename(staged, record->path) != 0) {
            if (had_previous && rename(previous, record->path) != 0)
                problem("Previous file is still saved at:", previous);
            ok = 0;
        } else {
            if (had_previous) {
                _dos_setfileattr(previous, old_attributes & ~_A_RDONLY);
                if (remove(previous) != 0)
                    problem("Previous file is still saved at:", previous);
            }
            ok = _dos_setfileattr(record->path, record->attributes) == 0;
        }
    }
    if (!ok) {
        remove(staged);
        return problem("Cannot restore:", record->path);
    }
    printf("Restored %s\n", record->path);
    return 1;
}

static int read_records(FILE *archive, const char *archive_path, unsigned count, int apply)
{
    struct record record;
    unsigned i;
    enum restore_phase phase = DRIVER_FILES, current;

    for (i = 0; i < count; ++i) {
        if (fread(&record, sizeof(record), 1, archive) != 1 ||
            !memchr(record.path, '\0', sizeof(record.path)) ||
            !valid_path(record.path) || !stricmp(record.path, archive_path) ||
            (record.attributes & ~FILE_ATTRIBUTES))
            return problem("Invalid file record in backup:", archive_path);
        current = file_phase(record.path);
        if (current < phase)
            return problem("Invalid file record in backup:", archive_path);
        phase = current;
        if (apply) {
            if (!restore_record(archive, &record))
                return 0;
        } else if (!transfer(archive, NULL, record.size)) {
            return problem("Incomplete Win16 backup:", archive_path);
        }
    }
    if (fgetc(archive) != EOF || ferror(archive))
        return problem("Invalid end of Win16 backup:", archive_path);
    return 1;
}

static int restore(const char *archive_path)
{
    FILE *archive = fopen(archive_path, "rb");
    char header[sizeof(signature)];
    unsigned count;
    long start;
    int ok;

    if (!archive)
        return problem("Cannot open Win16 backup:", archive_path);
    ok = fread(header, sizeof(header), 1, archive) == 1 &&
         memcmp(header, signature, sizeof(header)) == 0 &&
         fgetc(archive) == boot_drive &&
         fread(&count, sizeof(count), 1, archive) == 1 && count != 0;
    if (!ok)
        problem("Invalid Win16 backup or different boot drive:", archive_path);
    start = ftell(archive);
    if (ok)
        ok = start >= 0 && read_records(archive, archive_path, count, 0) &&
             fseek(archive, start, SEEK_SET) == 0 &&
             read_records(archive, archive_path, count, 1);
    fclose(archive);
    if (ok)
        printf("Restored %u file(s). Restart DOS, then start Windows again.\n", count);
    return ok;
}

static int find_boot_drive(void)
{
    union REGS registers;
    const char *shell;

    memset(&registers, 0, sizeof(registers));
    registers.x.ax = 0x3000;
    intdos(&registers, &registers);
    dos_major = registers.h.al;
    if (dos_major >= 4) {
        memset(&registers, 0, sizeof(registers));
        registers.x.ax = 0x3305;
        intdos(&registers, &registers);
        if (registers.h.al == 0xff || registers.h.dl < 1 || registers.h.dl > 26)
            return problem("Cannot determine the DOS boot drive.", NULL);
        boot_drive = 'A' + registers.h.dl - 1;
        return 1;
    }

    shell = getenv("COMSPEC");
    if (dos_major < 2 || !shell || !isalpha((unsigned char)shell[0]) ||
        shell[1] != ':' || shell[2] != '\\')
        return problem("DOS 2 and 3 require COMSPEC to point to the shell on the boot drive.", NULL);
    boot_drive = toupper((unsigned char)shell[0]);
    return 1;
}

int main(int argc, char **argv)
{
    char directory[PATH_SIZE], archive_path[PATH_SIZE];

    if (argc != 3 || !*argv[2] ||
        (stricmp(argv[1], "-backup") && stricmp(argv[1], "-restore"))) {
        fprintf(stderr, "Usage: WIN16.BAT -backup directory\n"
                        "       WIN16.BAT -restore directory\n");
        return 1;
    }
    if (!find_boot_drive())
        return 1;
    if (!_fullpath(directory, argv[2], sizeof(directory)) ||
        !join(archive_path, directory, "WIN16.BAK") || !valid_path(archive_path)) {
        problem("Invalid backup directory. Use a DOS 8.3 path:", argv[2]);
        return 1;
    }
    if (!stricmp(argv[1], "-backup"))
        return backup(archive_path) ? 0 : 1;
    return restore(archive_path) ? 0 : 1;
}
