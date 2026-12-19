/*
 * filestore.c -- see filestore.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "putty.h"
#include "extras.h"
#include "filestore.h"

#define SESSIONS "Sessions"
#define HOSTKEYS "SshHostKeys"

struct setting {
    char *key, *value;
};

struct filestore {
    char *path;
    struct setting *items;
    size_t nitems, itemsize;
};

struct filestore_enum {
    HANDLE find;
    WIN32_FIND_DATAA data;
    bool have;
};

bool filestore_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        char buf[256];
        enabled = 0;
        if (ReadParameter("KiTTY", "savemode", buf)) {
            buf[strcspn(buf, " \t#;")] = '\0';
            enabled = !stricmp(buf, "dir");
        }
    }
    return enabled;
}

/* "<exe folder>\<leaf>" */
static char *beside_exe(const char *leaf)
{
    char exe[MAX_PATH + 1];
    DWORD len = GetModuleFileNameA(NULL, exe, MAX_PATH);
    char *b;
    if (len == 0 || len >= MAX_PATH)
        return dupstr(leaf);
    exe[len] = '\0';
    b = strrchr(exe, '\\');
    if (b)
        b[1] = '\0';
    return dupcat(exe, leaf);
}

static void encode(strbuf *out, const char *in, bool is_name)
{
    const char *p;
    for (p = in; *p; p++) {
        unsigned char c = *p;
        /* Windows drops a trailing dot from a file name, and a leading one
         * could make "." or ".." */
        bool dot = is_name && c == '.' && (p == in || !p[1]);
        if (c <= ' ' || c > '~' || strchr("\\*?%:|\"<>/", c) || dot)
            put_fmt(out, "%%%02X", c);
        else
            put_byte(out, c);
    }
}

static char *session_path(const char *sessionname)
{
    strbuf *sb = strbuf_new();
    char *leaf, *path;
    if (!sessionname || !*sessionname)
        sessionname = "Default Settings";
    encode(sb, sessionname, true);
    leaf = dupcat(SESSIONS "\\", sb->s);
    path = beside_exe(leaf);
    sfree(leaf);
    strbuf_free(sb);
    return path;
}

/* On failure returns NULL, with the reason in GetLastError(). */
static strbuf *read_file(const char *path)
{
    HANDLE h = CreateFileA(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    strbuf *sb;
    char buf[4096];
    DWORD got, err;

    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    sb = strbuf_new_nm();
    while (true) {
        if (!ReadFile(h, buf, sizeof(buf), &got, NULL)) {
            err = GetLastError();
            CloseHandle(h);
            strbuf_free(sb);
            SetLastError(err);
            return NULL;
        }
        if (!got)
            break;
        put_data(sb, buf, got);
    }
    CloseHandle(h);
    return sb;
}

/* Written to one side and moved into place, so that a failure part way
 * leaves the old file as it was. */
static char *write_file(const char *folder, const char *path, ptrlen data)
{
    char *dir = beside_exe(folder);
    char *tmpleaf = dupprintf("%s\\..\\putty-%lu.tmp", folder,
                              (unsigned long)GetCurrentProcessId());
    char *tmp = beside_exe(tmpleaf);
    char *msg = NULL;
    DWORD done = 0;
    HANDLE h;
    bool ok;

    CreateDirectoryA(dir, NULL);       /* normally there already */
    h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    ok = h != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD err = 0;
        ok = WriteFile(h, data.ptr, (DWORD)data.len, &done, NULL) &&
            done == data.len;
        if (!ok)
            err = GetLastError();
        CloseHandle(h);
        if (ok) {
            ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING |
                             MOVEFILE_WRITE_THROUGH);
            if (!ok)
                err = GetLastError();
        }
        if (!ok) {
            DeleteFileA(tmp);
            SetLastError(err);
        }
    }
    if (!ok)
        msg = dupprintf("Unable to write file\n%s\n%s", path,
                        win_strerror(GetLastError()));
    sfree(tmp);
    sfree(tmpleaf);
    sfree(dir);
    return msg;
}

static struct setting *find_setting(filestore *fs, const char *key)
{
    size_t i;
    for (i = 0; i < fs->nitems; i++)
        if (!stricmp(fs->items[i].key, key))
            return &fs->items[i];
    return NULL;
}

void filestore_set(filestore *fs, const char *key, const char *value)
{
    struct setting *s = find_setting(fs, key);
    if (s) {
        burnstr(s->value);
    } else {
        sgrowarray(fs->items, fs->itemsize, fs->nitems);
        s = &fs->items[fs->nitems++];
        s->key = dupstr(key);
    }
    s->value = dupstr(value);
}

char *filestore_get(filestore *fs, const char *key)
{
    struct setting *s = find_setting(fs, key);
    return s ? dupstr(s->value) : NULL;
}

filestore *filestore_open(const char *sessionname, bool create, char **errmsg)
{
    char *path = session_path(sessionname);
    strbuf *sb = read_file(path);
    filestore *fs;

    if (!sb) {
        DWORD err = GetLastError();
        bool missing = (err == ERROR_FILE_NOT_FOUND ||
                        err == ERROR_PATH_NOT_FOUND);
        if (!create || !missing) {
            if (errmsg && !missing)
                *errmsg = dupprintf("Unable to read file\n%s\n%s", path,
                                    win_strerror(err));
            sfree(path);
            return NULL;
        }
    }

    fs = snew(filestore);
    memset(fs, 0, sizeof(*fs));
    fs->path = path;

    if (sb) {
        char *line = sb->s;
        while (*line) {
            char *next = line + strcspn(line, "\r\n");
            char *value, *end;
            if (*next)
                *next++ = '\0';
            value = strchr(line, '\\');
            end = strrchr(line, '\\');
            if (value && value != line && end != value) {
                strbuf *dec = strbuf_new_nm();
                *value++ = '\0';
                *end = '\0';
                unescape_registry_key(value, dec);
                filestore_set(fs, line, dec->s);
                strbuf_free(dec);
            }
            line = next;
        }
        strbuf_free(sb);
    }
    return fs;
}

char *filestore_save(filestore *fs)
{
    strbuf *sb = strbuf_new_nm();
    size_t i;
    char *msg;
    for (i = 0; i < fs->nitems; i++) {
        put_fmt(sb, "%s\\", fs->items[i].key);
        encode(sb, fs->items[i].value, false);
        put_datapl(sb, PTRLEN_LITERAL("\\\n"));
    }
    msg = write_file(SESSIONS, fs->path, ptrlen_from_strbuf(sb));
    strbuf_free(sb);
    return msg;
}

void filestore_free(filestore *fs)
{
    size_t i;
    for (i = 0; i < fs->nitems; i++) {
        sfree(fs->items[i].key);
        burnstr(fs->items[i].value);
    }
    sfree(fs->items);
    sfree(fs->path);
    sfree(fs);
}

void filestore_delete(const char *sessionname)
{
    char *path = session_path(sessionname);
    if (!DeleteFileA(path) && GetLastError() != ERROR_FILE_NOT_FOUND &&
        GetLastError() != ERROR_PATH_NOT_FOUND)
        nonfatal("Unable to delete '%s': %s", path,
                 win_strerror(GetLastError()));
    sfree(path);
}

filestore_enum *filestore_enum_start(void)
{
    char *pattern = beside_exe(SESSIONS "\\*");
    filestore_enum *e = snew(filestore_enum);
    e->find = FindFirstFileA(pattern, &e->data);
    e->have = e->find != INVALID_HANDLE_VALUE;
    sfree(pattern);
    if (!e->have) {
        sfree(e);
        return NULL;
    }
    return e;
}

bool filestore_enum_next(filestore_enum *e, strbuf *sb)
{
    while (e->have) {
        bool dir = e->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        if (!dir)
            unescape_registry_key(e->data.cFileName, sb);
        e->have = FindNextFileA(e->find, &e->data);
        if (!dir)
            return true;
    }
    return false;
}

void filestore_enum_finish(filestore_enum *e)
{
    FindClose(e->find);
    sfree(e);
}

/* The host part of regname has been through escape_registry_key already, so
 * '%' stays as it is here; what is left to deal with is mainly the colon. */
static char *hostkey_path(const char *regname)
{
    strbuf *sb = strbuf_new();
    char *path;
    const char *p;
    put_fmt(sb, "%s\\", HOSTKEYS);
    for (p = regname; *p; p++) {
        if (strchr(":|\"<>/\\", *p))
            put_fmt(sb, "%%%02X", (unsigned char)*p);
        else
            put_byte(sb, *p);
    }
    path = beside_exe(sb->s);
    strbuf_free(sb);
    return path;
}

char *filestore_get_hostkey(const char *regname)
{
    char *path = hostkey_path(regname);
    strbuf *sb = read_file(path);
    sfree(path);
    if (!sb)
        return NULL;
    sb->s[strcspn(sb->s, "\r\n")] = '\0';
    {
        char *ret = dupstr(sb->s);
        strbuf_free(sb);
        return ret;
    }
}

char *filestore_put_hostkey(const char *regname, const char *key)
{
    char *path = hostkey_path(regname);
    char *msg = write_file(HOSTKEYS, path, ptrlen_from_asciz(key));
    sfree(path);
    return msg;
}
