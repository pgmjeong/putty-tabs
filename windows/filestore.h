/*
 * filestore.h: LOCAL addition. Saved sessions and SSH host keys kept in
 * files beside the executable instead of in the registry, when putty.ini
 * says savemode=dir. The layout is the one KiTTY uses:
 *
 *   Sessions\<name>                 one "Key\value\" line per setting
 *   SshHostKeys\<type>@<port>%3A<host>   just the key
 *
 * Names and values have awkward characters written as %XX.
 */
#ifndef PUTTY_WINDOWS_FILESTORE_H
#define PUTTY_WINDOWS_FILESTORE_H

typedef struct filestore filestore;
typedef struct filestore_enum filestore_enum;

bool filestore_enabled(void);

/* With create false, returns NULL if there is no such session. With create
 * true, a missing session gives an empty store, and NULL (with *errmsg set)
 * means that one exists but could not be read. */
filestore *filestore_open(const char *sessionname, bool create, char **errmsg);
char *filestore_get(filestore *fs, const char *key); /* NULL if absent */
void filestore_set(filestore *fs, const char *key, const char *value);
char *filestore_save(filestore *fs);   /* NULL, or an error message */
void filestore_free(filestore *fs);
void filestore_delete(const char *sessionname);

filestore_enum *filestore_enum_start(void);
bool filestore_enum_next(filestore_enum *e, strbuf *sb);
void filestore_enum_finish(filestore_enum *e);

/* 'regname' is what the registry value would have been called */
char *filestore_get_hostkey(const char *regname);
char *filestore_put_hostkey(const char *regname, const char *key);

#endif
