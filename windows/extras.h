#ifndef PUTTY_WINDOWS_EXTRAS_H
#define PUTTY_WINDOWS_EXTRAS_H
/*
 * extras.h -- the small services the local additions to this PuTTY lean
 * on: an ini file beside the executable, a crash report, and keeping a
 * stored password out of plain sight.
 *
 * None of this is PuTTY's own. It is kept in one place so that the next
 * PuTTY release can be taken with only this file, tabs.c and a handful of
 * marked call sites to carry over.
 */

/*
 * putty.ini, in the folder the executable is in.
 *
 * Reads  name=...  from  [section]  into 'value', which must have room
 * for 256 characters. Returns 1 when the key is there and not empty.
 * The section name "KiTTY" is also looked for as "PuTTY" and the other
 * way round, so an ini written for the KiTTY based build keeps working.
 */
int ReadParameter(const char *section, const char *name, char *value);

/* The section the options of this build live in. */
#define INIT_SECTION "KiTTY"

/* Write a report and a minidump if this process faults. */
void InstallCrashReport(void);

/* The folder those go in; 0 when none can be written. */
int CrashFolder(char *out, int len);

/*
 * A password kept in a saved session.
 *
 * password_protect() turns it into a string of hex digits that only the
 * Windows account that made it can turn back (DPAPI); it returns a newly
 * allocated string, or NULL when there is nothing to store.
 * password_unprotect() is the way back, and returns a newly allocated
 * empty string when the text is not one of ours or belongs to somebody
 * else. Free both with sfree(), after burning the plain one.
 */
char *password_protect(const char *plain);
char *password_unprotect(const char *stored);

/* [ConfigBox] height: how many lines the list of saved sessions shows in the
 * configuration box. The box grows by as much as the list does. Without the
 * setting this is CONFIG_LINES_STD, which gives the box its usual size. */
#define CONFIG_LINES_STD 7
int config_session_lines(void);

#endif
