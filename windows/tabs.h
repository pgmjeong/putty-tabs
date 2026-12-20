#ifndef PUTTY_WINDOWS_TABS_H
#define PUTTY_WINDOWS_TABS_H
/*----------------------------------------------------------------------------
 * tabs.h -- tabbed sessions
 *
 * Principle: one process runs as the "tab master" (a window hosting a
 * SysTabControl32). Every SSH/telnet/serial session runs in its own kitty.exe
 * process (as usual) but its terminal window is re-parented into the master
 * window, becoming one tab. This way the whole PuTTY terminal core is left
 * untouched.
 *
 * Activation: [KiTTY] TabSupport=yes in kitty.ini (or registry).
 * When enabled, any launch of kitty.exe that opens a session directly
 * (e.g. "kitty -load MySession", "kitty user@host", or the Open button of
 * the configuration box) is forwarded to a tab master which re-spawns it
 * embedded in a new tab. Each launch gets a master of its own, unless
 * -tabgroup names one to share or TabSupport=single keeps just one. The
 * master also has a "+" button (saved sessions menu), Ctrl+Tab switching,
 * middle/right click close and routes "Duplicate Session" from the tabs
 * into new tabs.
 *
 * Internal command line switches (added by the master, stripped at startup):
 *   -tabmaster            this instance becomes the tab host window
 *   -kittyembed 0xHEXHWND embed my terminal window into that master window
 *--------------------------------------------------------------------------*/

/* Modes for this kitty.exe process */
#define TABS_MODE_NONE   0   /* classic standalone window                  */
#define TABS_MODE_MASTER 1   /* this is the tab host                       */
#define TABS_MODE_CHILD  2   /* this session lives in a tab of the master  */

/* Conf comes from putty.h, which every user of this header has included */

/* Register the internal IPC messages. Called once at the very beginning
   of WinMain, before anything else looks at the command line. */
void TabsInit(void);

/* Scan the command line for -tabmaster / -kittyembed <hwnd>, set the mode
   and strip those tokens from the command line (replaced by spaces). */
void TabsParseCmdline(char *cmdline);

int TabsMode(void);
int TabsChildMode(void);
int TabsMasterMode(void);
int TabsEnabled(void);

/* Master entry point: create the tab host window and run a private message
   loop. Returns the process exit code. */
int TabMasterWinMain(HINSTANCE inst, int show);

/* Called in a normal (NONE mode) process, once the configuration is known.
   If tabs are enabled and the conf is launchable, forward the command line
   to the tab master (starting it if needed). Returns 1 when the caller must
   not open its own window (job done by the master). */
int TabsForwardToMasterIfRequired(const char *cmdline, Conf *conf);

/* Same as above but for a session started from the configuration box:
   there is no command line, so the live Conf is serialised into a shared
   memory block and handed over to the master. */
int TabsForwardConfAsSession(Conf *conf);

/* Mask a GWL_STYLE value for the embedded terminal: inside a tab the
   master owns the frame, so caption, border and sizing furniture are
   removed. Returns the value unchanged outside CHILD mode. */
LONG TabsMaskChildStyle( LONG style );

/* Called in CHILD mode before the terminal window is created: force off
   the options which do not behave well inside a tab (full screen, always
   on top, transparency, save window position...). */
void TabsFixupChildConf(Conf *conf);

/* Called in a CHILD mode process right after the terminal window has been
   created: converts it to a WS_CHILD window and attaches it to the master. */
void TabsEmbedMyself(HWND self);

/* Called from the embedded terminal when the user hits Ctrl+Tab (or
   Ctrl+Shift+Tab): ask the master to switch to the next/previous tab. */
void TabsSendSwitch(int delta);

/* Close the tab this embedded session is in (Ctrl+F4). */
void TabsCloseMyTab(void);

/* Called from SetNewIcon() in an embedded session: report the icon this
   session uses, so its tab label can show the same one. 'iconfile' is the
   session's icon file, empty when it uses one of the built in icons. */
void TabsPublishIcon(const char *iconfile);

/* Called by an embedded terminal when it receives the keyboard focus:
   selects its own tab, so that clicking a pane switches to it. */
void TabsSelectMyTab(void);

/* True when this terminal really has the keyboard focus, inside a tab as
   well as standalone. Use instead of GetForegroundWindow()==hwnd. */
int TabsTerminalHasFocus( HWND self );

/* Ask the master to spawn a new tab with these arguments (used for
   "Duplicate Session" from within an embedded window). 'conf' may be
   NULL; when it names a saved session, the tab takes that name as
   its label. 1 on success. */
int TabsRequestNewTab(const char *args, Conf *conf);

/* 0 when 'arg' is not one of the switches above, 1 when it stands alone,
   2 when the next word is its value. */
int TabsOwnSwitch(const char *arg);

#endif
