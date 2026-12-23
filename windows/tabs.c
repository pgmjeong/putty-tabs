/*----------------------------------------------------------------------------
 * tabs.c -- tabbed sessions. See tabs.h for the design.
 *
 * Written against a KiTTY tree and moved here; the window class, message
 * and switch names still say so, and are kept because the batch files
 * and the two halves of the hand-off know them by those names.
 *--------------------------------------------------------------------------*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "putty.h"
#include <windows.h>
#include <commctrl.h>
#include <psapi.h>

#include "storage.h"
#include "extras.h"
#include "tabs.h"

/* Vista metric; this translation unit is built against _WIN32_WINNT 0x0501 */
#ifndef SM_CXPADDEDBORDER
#define SM_CXPADDEDBORDER 92
#endif

#define TAB_MASTER_CLASS  "KiTTYTabMasterWindow"
#define MAX_TABS          64
#define POLL_TIMER_MS     800

/* SysTabControl32 has no close-button style (0x0040 is TCS_HOTTRACK), so
   the tabs are owner-drawn and the cross is painted and hit-tested here. */
#define TABS_TAB_ID     8    /* child id of the tab control              */
#define TAB_CLOSE_W    16    /* width reserved at the right of a label   */

/* ------------------------------------------------------------------ */
/* IPC messages (registered, process wide)                            */
/* ------------------------------------------------------------------ */
static UINT RM_NEW_TAB   = 0 ;   /* WM_COPYDATA payload: args for kitty.exe   */
static UINT RM_EMBED     = 0 ;   /* wParam=pid  lParam=hwnd of term window    */
static UINT RM_SWITCH    = 0 ;   /* wParam=pid  lParam=one of TABS_SWITCH_*  */
static UINT RM_ADOPT     = 0 ;   /* WM_COPYDATA payload: a TabParcel          */
static UINT RM_HOVER     = 0 ;   /* wParam=1 over, 0 gone  lParam=screen x,y  */
static UINT RM_ICON      = 0 ;   /* WM_COPYDATA payload: this tab's icon      */

/* lParam values accepted by RM_SWITCH. The direct-index form is biased so
   that tab 0 is reachable too (the old "index+1" form started at 2 and made
   the first tab unreachable). */
#define TABS_SWITCH_NEXT     (+1)
#define TABS_SWITCH_PREV     (-1)
#define TABS_SWITCH_CLOSE    (-10)
#define TABS_SWITCH_SELF     (-20)   /* "my pane was clicked, select me" */
#define TABS_SWITCH_INDEX    (100)   /* + index */

/* ------------------------------------------------------------------ */
/* Global state                                                        */
/* ------------------------------------------------------------------ */
static int   g_tabsMode       = TABS_MODE_NONE ;
static HWND  g_masterHwnd     = NULL ;       /* child mode */
static HWND  g_selfHwnd       = NULL ;       /* child mode: our terminal */
static int   g_tabsEnabled    = -1 ;         /* ini cache  */

/* master only */
static HWND  g_hMaster   = NULL ;
static HWND  g_hTab      = NULL ;
static HWND  g_hPlus     = NULL ;
static int   g_titlebar  = 0 ;      /* tabs live in the title bar itself */
static int   g_capHot    = 0 ;      /* 0 none, 1 minimise, 2 maximise, 3 close */
static int   g_hotTab    = -1 ;     /* tab under the pointer, -1 for none */
static int   g_hotClose  = 0 ;      /* ... and the pointer is on its cross */
static int   g_hotPlus   = 0 ;      /* the pointer is on the "+" */
static int   g_icons     = 1 ;      /* draw the program icon on each tab */
static HICON g_tabIcon   = NULL ;   /* ... loaded at the strip's own size */
static int   g_tabIconSz = 0 ;
static int   g_itemW     = 0 ;      /* width every tab item was given    */
static WNDPROC g_oldPlusProc = NULL ;
static WNDPROC g_oldTabProc = NULL ;
static DWORD g_lastSpawnTick = 0 ;
/* -tabgroup <name>: which tab host this process belongs to. Empty is the
   unnamed host every existing shortcut still uses. */
static char  g_group[64] = "" ;
/* -tabown <id>: internal. Marks a host made for one launch only, under a
   window class nobody else will look for; see HostForLaunch(). */
static char  g_own[32] = "" ;
/* -tabsize <spec>: the size the host window is to come up at, for the
   process that ends up starting it. Empty means [KiTTY] TabWindowSize
   decides, and if that is missing too, the built in default. */
static char  g_sizeSpec[64] = "" ;
static HFONT g_hFont     = NULL ;   /* dpi aware UI font                 */
static int   g_dpi       = 96 ;     /* dpi of the master window          */

/* drag & drop reordering, owned by the tab control subclass */
static int   g_tiled     = 0 ;      /* show every tab at once, in a grid */

static int   g_dragFrom  = -1 ;
static int   g_closeArmed = -1 ;    /* cross pressed on this tab, not yet
                                       closed: the release decides      */
static int   g_dragging  = 0 ;
static POINT g_dragStart ;
static HWND  g_dropHost  = NULL ;   /* host whose strip the drag is over */
static int   g_hoverPos  = -1 ;     /* a tab of another host is held over
                                       ours, and would go in here       */
static DWORD g_hoverTick = 0 ;

typedef struct {
    DWORD  pid ;
    HANDLE hProc ;          /* may be NULL if we didn't spawn it     */
    HWND   hwnd ;           /* terminal window, 0 until embedded     */
    char   args[2048] ;     /* command line used to spawn this tab   */
    char   label[128] ;     /* saved session name; empty = follow the
                               terminal title, as before                */
    DWORD  openedTick ;     /* so a note can say how long it lasted     */
    /* what this session picked for an icon, as the terminal reported it:
       "#<resource>" for one built into the executable, otherwise the path
       of an .ico file. Empty until it has said. */
    char   icon[MAX_PATH+8] ;
    HICON  hIcon ;          /* ... loaded at hIconSz, ours to destroy  */
    int    hIconSz ;
    DWORD  awaited ;        /* tick at which another host promised us this
                               tab; 0 once its window is here           */
} TabEntry ;

/* A tab on its way from one host to another */
typedef struct {
    DWORD     pid ;
    ULONGLONG hwnd ;
    int       x ;           /* screen position it was dropped at        */
    char      label[128] ;
    char      args[2048] ;
    char      icon[MAX_PATH+8] ;
} TabParcel ;

/* The tab we gave away, until its window has really left ours */
static TabEntry g_leaving ;
static DWORD    g_leavingTick = 0 ;     /* 0: none on its way */
#define LEAVE_TIMER     2
#define HANDOVER_MS  5000

static TabEntry g_tabs[MAX_TABS] ;
static int      g_nTabs = 0 ;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */
void TabsInit(void)
{
    RM_NEW_TAB = RegisterWindowMessageA( "KiTTY.Tab.NewTab" ) ;
    RM_EMBED   = RegisterWindowMessageA( "KiTTY.Tab.Embed" ) ;
    RM_SWITCH  = RegisterWindowMessageA( "KiTTY.Tab.Switch" ) ;
    RM_ICON    = RegisterWindowMessageA( "KiTTY.Tab.Icon" ) ;
    RM_ADOPT   = RegisterWindowMessageA( "KiTTY.Tab.Adopt" ) ;
    RM_HOVER   = RegisterWindowMessageA( "KiTTY.Tab.Hover" ) ;
}

int TabsMode(void)      { return g_tabsMode ; }
int TabsChildMode(void) { return g_tabsMode == TABS_MODE_CHILD ; }
int TabsMasterMode(void){ return g_tabsMode == TABS_MODE_MASTER ; }

/* The ini reader hands back the rest of the line exactly as it stands.
   Every option here is a single keyword, so trim what a person naturally
   writes after one - trailing blanks, and a trailing comment - instead of
   quietly falling back to the default because the line said
   "TabIcons=session # terminal, putty, kitty, session, no". */
static char *TrimOption( char *v )
{
    char *p = strpbrk( v, ";#" ) ;
    if( p ) *p = '\0' ;
    p = v + strlen(v) ;
    while( p>v && ( p[-1]==' ' || p[-1]=='\t' ||
                    p[-1]=='\r' || p[-1]=='\n' ) ) *--p = '\0' ;
    while( *v==' ' || *v=='\t' ) v++ ;
    return v ;
}

/* What [KiTTY] TabSupport asks for. TABS_POLICY_ALL gives every session a
   tab window of its own, which further tabs join from its "+" button or
   by naming the same -tabgroup. TABS_POLICY_SINGLE collects everything
   in one window instead. TABS_POLICY_CMDLINE is the "only when
   a session was named on the command line" setting: a shortcut or a batch
   file joins the tab host, while starting the program on its own and
   pressing Open in the configuration box gives a window of its own. */
#define TABS_POLICY_OFF      0
#define TABS_POLICY_ALL      1
#define TABS_POLICY_CMDLINE  2
#define TABS_POLICY_SINGLE   3

static int TabsPolicy(void)
{
    char buffer[256] = "" ;
    if( g_tabsEnabled >= 0 ) return g_tabsEnabled ;
    g_tabsEnabled = TABS_POLICY_OFF ;
    if( ReadParameter( "KiTTY", "TabSupport", buffer ) ) {
        char *v = TrimOption( buffer ) ;
        if( !stricmp(v,"cmdline") || !stricmp(v,"command") ||
            !stricmp(v,"args")    || !stricmp(v,"load") )
            g_tabsEnabled = TABS_POLICY_CMDLINE ;
        else if( !stricmp(v,"single") )
            g_tabsEnabled = TABS_POLICY_SINGLE ;
        else if( !stricmp(v,"yes") || !stricmp(v,"true") ||
                 !stricmp(v,"on")  || !strcmp(v,"1") )
            g_tabsEnabled = TABS_POLICY_ALL ;
    }
    return g_tabsEnabled ;
}

int TabsEnabled(void) { return TabsPolicy() != TABS_POLICY_OFF ; }

/* [KiTTY] TabTitleBar=yes: put the tab strip in the window's title bar,
   the way Windows Terminal does, instead of on a band below it. The
   caption is taken into the client area and the minimise / maximise /
   close buttons are drawn and hit tested here. */
static int TabsTitleBar(void)
{
    char buffer[256] = "" ;
    if( ReadParameter( "KiTTY", "TabTitleBar", buffer ) ) {
        char *v = TrimOption( buffer ) ;
        if( !stricmp(v,"yes") || !stricmp(v,"true") ||
            !stricmp(v,"on")  || !strcmp(v,"1") )
            return 1 ;
    }
    return 0 ;
}

/* [KiTTY] TabTiled=yes: bring the host up with every session on screen
   at once, in a grid, rather than one at a time. This is the state the
   "Tile all tabs" menu entry toggles, so it can still be turned off
   from the running window. */
static int TabsStartTiled(void)
{
    char buffer[256] = "" ;
    if( ReadParameter( "KiTTY", "TabTiled", buffer ) ) {
        char *v = TrimOption( buffer ) ;
        if( !stricmp(v,"yes") || !stricmp(v,"true") ||
            !stricmp(v,"on")  || !strcmp(v,"1") )
            return 1 ;
    }
    return 0 ;
}

/* [KiTTY] TabIcons: which icon a tab label carries.
     yes / terminal  a terminal mark drawn here, in the strip's own
                     colours: a rounded tile with a prompt on it (default)
     putty           the PuTTY icon, the one the program itself uses
     kitty           the KiTTY icon
     session         whatever icon the session picked for itself, which is
                     the cartoon set when KiTTY's icon feature is on
     no              none at all                                          */
#define TAB_ICONS_OFF       0
#define TAB_ICONS_PUTTY     1
#define TAB_ICONS_KITTY     2
#define TAB_ICONS_SESSION   3
#define TAB_ICONS_TERMINAL  4

static int TabsIcons(void)
{
    char buffer[256] = "" ;
    if( ReadParameter( "KiTTY", "TabIcons", buffer ) ) {
        char *v = TrimOption( buffer ) ;
        if( !stricmp(v,"no") || !stricmp(v,"false") ||
            !stricmp(v,"off") || !strcmp(v,"0") )
            return TAB_ICONS_OFF ;
        if( !stricmp(v,"putty") )
            return TAB_ICONS_PUTTY ;
        if( !stricmp(v,"kitty") )
            return TAB_ICONS_KITTY ;
        if( !stricmp(v,"session") || !stricmp(v,"auto") )
            return TAB_ICONS_SESSION ;
    }
    return TAB_ICONS_TERMINAL ;
}

/* [KiTTY] TabWindowSize, or -tabsize on the command line: how big the tab
   window is when it opens.

     1280x800        the window, in pixels, frame included
     80%x70%         a share of the work area - the screen less the taskbar
     1280x800+40+40  and where to put its top left corner
     max             maximised

   A size on its own is centred on the work area, which is what a window
   asked to be a particular size usually wants; +x+y overrides that. Only
   the process that starts the host reads this - a session joining a
   window that already exists never resizes it. Returns 0 when nothing
   was asked for, leaving the caller's defaults alone. */
static int ParseWindowSize( const char *spec, int *w, int *h,
                            int *x, int *y, int *maxed )
{
    RECT wa ;
    const char *p = spec ;
    char *e ;
    long a, b ;

    while( *p==' ' || *p=='\t' ) p++ ;
    if( !*p ) return 0 ;

    if( !SystemParametersInfoA( SPI_GETWORKAREA, 0, &wa, 0 ) ) {
        wa.left = wa.top = 0 ;
        wa.right  = GetSystemMetrics( SM_CXSCREEN ) ;
        wa.bottom = GetSystemMetrics( SM_CYSCREEN ) ;
    }

    if( !strnicmp( p, "max", 3 ) || !stricmp( p, "full" ) ) {
        *maxed = 1 ;
        return 1 ;
    }

    a = strtol( p, &e, 10 ) ;
    if( e == p ) return 0 ;
    if( *e=='%' ) { a = a * (wa.right - wa.left) / 100 ; e++ ; }
    while( *e==' ' ) e++ ;
    if( *e!='x' && *e!='X' && *e!='*' ) return 0 ;
    e++ ;
    while( *e==' ' ) e++ ;
    p = e ;
    b = strtol( p, &e, 10 ) ;
    if( e == p ) return 0 ;
    if( *e=='%' ) { b = b * (wa.bottom - wa.top) / 100 ; e++ ; }

    /* small enough to be unusable is almost certainly a typo */
    if( a < 320 ) a = 320 ;
    if( b < 240 ) b = 240 ;
    *w = (int)a ;
    *h = (int)b ;

    while( *e==' ' ) e++ ;
    if( *e=='+' || *e=='-' ) {
        long px = strtol( e, &e, 10 ) ;
        while( *e==' ' ) e++ ;
        if( *e=='+' || *e=='-' ) {
            *x = (int)px ;
            *y = (int)strtol( e, &e, 10 ) ;
            return 1 ;
        }
    }
    *x = wa.left + ( (wa.right - wa.left) - *w ) / 2 ;
    *y = wa.top  + ( (wa.bottom - wa.top) - *h ) / 2 ;
    if( *x < wa.left ) *x = wa.left ;
    if( *y < wa.top  ) *y = wa.top ;
    return 1 ;
}

static int TabsWindowSize( int *w, int *h, int *x, int *y, int *maxed )
{
    char buffer[256] = "" ;
    if( g_sizeSpec[0] )
        return ParseWindowSize( g_sizeSpec, w, h, x, y, maxed ) ;
    if( ReadParameter( "KiTTY", "TabWindowSize", buffer ) )
        return ParseWindowSize( TrimOption( buffer ), w, h, x, y, maxed ) ;
    return 0 ;
}

/* Each tab host owns a window class of its own, so FindWindow() picks out
   exactly the host a session asked for and everything downstream - the
   launch lock, the idle retire, the embedding - keeps working per host
   without knowing groups exist. */
static const char *MasterClassName(void)
{
    static char cls[160] ;
    if( g_own[0] )          /* '#' cannot occur in a group name */
        snprintf( cls, sizeof(cls), "%s.#%s", TAB_MASTER_CLASS, g_own ) ;
    else if( g_group[0] )
        snprintf( cls, sizeof(cls), "%s.%s", TAB_MASTER_CLASS, g_group ) ;
    else
        strcpy( cls, TAB_MASTER_CLASS ) ;
    return cls ;
}

/* ------------------------------------------------------------------ */
/* Command line parsing: -tabmaster / -kittyembed <hwnd>               */
/* The tokens are blanked in place so that the rest of PuTTY ignores   */
/* them. Note: cmdline may be NULL (GUI launch).                       */
/* ------------------------------------------------------------------ */
static void BlankToken( char *p, int len )
{
    int i ;
    for( i = 0 ; i < len && p[i] ; i++ )
        p[i] = ' ' ;
}

/* strstr() restricted to whole, unquoted command line tokens. A plain
   strstr() also matched inside session names and host names, so a session
   called "my-tabmaster" was blanked out as if it were our own switch. */
static char *FindToken( char *hay, const char *needle )
{
    size_t n = strlen( needle ) ;
    char *p = hay ;
    while( ( p = strstr( p, needle ) ) != NULL ) {
        char before = ( p==hay ) ? ' ' : *(p-1) ;
        char after  = p[n] ;
        int  quoted = 0 ;
        char *q ;
        for( q = hay ; q < p ; q++ ) if( *q=='"' ) quoted = !quoted ;
        if( !quoted && before==' ' && ( after==' ' || after=='\0' ) )
            return p ;
        p += n ;
    }
    return NULL ;
}

void TabsParseCmdline(char *cmdline)
{
    char *p ;

    if( cmdline == NULL ) return ;

    /* -tabgroup <name>: name the host this session belongs to, so that
       two batch files can each keep a window of their own. Only the
       characters that are safe in a window class name are kept. */
    while( ( p = FindToken( cmdline, "-tabgroup" ) ) != NULL ) {
        char *q = p + 9 ;
        int toklen = 9 ;
        while( *q==' ' ) q++ ;
        if( *q ) {
            char quote = 0 ;
            size_t n = 0 ;
            if( *q=='"' ) { quote = '"' ; q++ ; }
            while( *q && n+1 < sizeof(g_group) &&
                   ( quote ? (*q!=quote) : (*q!=' ') ) ) {
                if( isalnum((unsigned char)*q) || *q=='_' || *q=='-' )
                    g_group[n++] = *q ;
                q++ ;
            }
            g_group[n] = '\0' ;
            if( quote && *q==quote ) q++ ;
            toklen = (int)(q - p) ;
        }
        BlankToken( p, toklen ) ;
    }

    /* -tabsize <spec>: the size for the host this launch may have to
       start. Kept to the characters a size can be made of, since it is
       passed on to that process on its command line. */
    while( ( p = FindToken( cmdline, "-tabsize" ) ) != NULL ) {
        char *q = p + 8 ;
        int toklen = 8 ;
        while( *q==' ' ) q++ ;
        if( *q ) {
            char quote = 0 ;
            size_t n = 0 ;
            if( *q=='"' ) { quote = '"' ; q++ ; }
            while( *q && n+1 < sizeof(g_sizeSpec) &&
                   ( quote ? (*q!=quote) : (*q!=' ') ) ) {
                if( isalnum((unsigned char)*q) ||
                    *q=='%' || *q=='+' || *q=='-' ) g_sizeSpec[n++] = *q ;
                q++ ;
            }
            g_sizeSpec[n] = '\0' ;
            if( quote && *q==quote ) q++ ;
            toklen = (int)(q - p) ;
        }
        BlankToken( p, toklen ) ;
    }

    /* -tabown <id>, always written by HostForLaunch() */
    while( ( p = FindToken( cmdline, "-tabown" ) ) != NULL ) {
        char *q = p + 7 ;
        size_t n = 0 ;
        while( *q==' ' ) q++ ;
        while( *q && *q!=' ' ) {
            if( n+1 < sizeof(g_own) &&
                ( isalnum((unsigned char)*q) || *q=='-' ) ) g_own[n++] = *q ;
            q++ ;
        }
        g_own[n] = '\0' ;
        BlankToken( p, (int)(q - p) ) ;
    }

    /* -tabmaster */
    while( ( p = FindToken( cmdline, "-tabmaster" ) ) != NULL ) {
        BlankToken( p, 10 ) ;
        g_tabsMode = TABS_MODE_MASTER ;
    }

    /* -kittyembed <hex hwnd> */
    while( ( p = FindToken( cmdline, "-kittyembed" ) ) != NULL ) {
        char *q = p + 11 ;
        unsigned long hvalue = 0 ;
        int toklen = 11 ;
        while( *q && *q==' ' ) q++ ;
        if( (*q>='0'&&*q<='9')||(*q>='a'&&*q<='f')||(*q>='A'&&*q<='F') ) {
            char *e = q ;
            hvalue = strtoul( q, NULL, 16 ) ;
            /* the argument ends at the next space */
            while( *e && *e!=' ' ) e++ ;
            toklen = (int)(e - p) ;
            g_masterHwnd = (HWND)(DWORD_PTR)hvalue ;
            g_tabsMode   = TABS_MODE_CHILD ;
        }
        BlankToken( p, toklen ) ;
    }
    if( getenv("KITTY_TABS_DEBUG") && (g_tabsMode!=TABS_MODE_NONE) ) {
        FILE * fp = fopen( "kitty_tabs.log", "a" ) ;
        if( fp ){ fprintf(fp,"[proc %lu] mode=%d master=%p\n",
                  (unsigned long)GetCurrentProcessId(), g_tabsMode, (void*)g_masterHwnd ); fclose(fp);} }
}

/* ------------------------------------------------------------------ */
/* &handle argument fix-up                                             */
/* PuTTY passes a serialised Conf between processes through an         */
/* inherited file-mapping handle:  "&1234abcd:56". A handle is only    */
/* valid in the process that created it, so before asking another      */
/* process to spawn such a command line we duplicate every handle into */
/* the target process.                                                   */
/* ------------------------------------------------------------------ */

/* Parse one "&..." token starting at p (pointing on '&'). Returns 1 and
   fills the values if the token is a shared memory argument. */
static int ParseAmpToken( const char *p, HANDLE *hOut, unsigned *sizeOut )
{
    char *end ;
    unsigned long hv ;
    unsigned long sz ;
    if( *p != '&' ) return 0 ;
    p++ ;
    if( *p=='R' || *p=='r' ) p++ ;       /* &R restrict-acl prefix */
    if( *p=='&' ) p++ ;                  /* "&R&hex:size" form     */
    hv = strtoul( p, &end, 16 ) ;
    if( end==p || ( *end!=':' && *end!=' ' && *end!=0 ) ) return 0 ;
    if( *end==':' ) {
        p = end+1 ;
        sz = strtoul( p, &end, 10 ) ;
        if( end==p ) return 0 ;
    } else return 0 ;
    *hOut = (HANDLE)(DWORD_PTR)hv ;
    *sizeOut = sz ;
    return 1 ;
}

/* Duplicate every handle found in 'cmdline' (source: this process) into
   the process owning 'targetHwnd'. Returns a malloc'ed rewritten command
   line, or NULL if nothing to fix / failure. */
static char *DupHandlesInto( const char *cmdline, HWND targetHwnd )
{
    DWORD targetPid = 0 ;
    HANDLE hTarget ;
    char *out ;
    const char *src ;
    size_t o = 0 ;
    int fixed = 0 ;

    GetWindowThreadProcessId( targetHwnd, &targetPid ) ;
    if( !targetPid ) return NULL ;
    hTarget = OpenProcess( PROCESS_DUP_HANDLE, FALSE, targetPid ) ;
    if( !hTarget ) return NULL ;

    out = (char*) malloc( strlen(cmdline)*2 + 128 ) ;
    if( !out ) { CloseHandle(hTarget) ; return NULL ; }

    src = cmdline ;
    while( *src ) {
        /* a handle token starts at the beginning or after a space */
        if( *src=='&' && (src==cmdline || *(src-1)==' ') ) {
            HANDLE h ; unsigned size ;
            if( ParseAmpToken(src,&h,&size) ) {
                HANDLE hdup = NULL ;
                BOOL ok = DuplicateHandle( GetCurrentProcess(), h, hTarget,
                                &hdup, 0, TRUE, DUPLICATE_SAME_ACCESS ) ;
                if( ok && hdup ) {
                    o += sprintf( out+o, "&%p:%u", (void*)hdup, size ) ;
                    fixed++ ;
                    /* skip the consumed token */
                    src++ ;
                    if(*src=='R'||*src=='r') src++ ;
                    if(*src=='&') src++ ;
                    while( *src && *src!=' ' ) src++ ;
                    continue ;
                }
            }
        }
        out[o++] = *src++ ;
    }
    out[o] = '\0' ;
    CloseHandle(hTarget) ;
    if( !fixed ) { free(out) ; return NULL ; }
    return out ;
}

/* Close the (already used) handle values embedded in an args string.
   Called in the master process after having spawned the child. */
static void CloseArgHandles( const char *args )
{
    const char *p = args ;
    while( ( p = strchr(p,'&') ) != NULL ) {
        HANDLE h ; unsigned size ;
        if( ParseAmpToken(p,&h,&size) ) {
            CloseHandle(h) ;
            p++ ; if(*p=='R'||*p=='r') p++ ; if(*p=='&') p++ ;
            while(*p && *p!=' ') p++ ;
        } else p++ ;
    }
}

/* Does the args string reference a one-shot shared memory conf? */
static int ArgsHaveHandle( const char *args )
{
    const char *p = args ;
    while( ( p = strchr(p,'&') ) != NULL ) {
        HANDLE h ; unsigned size ;
        if( ParseAmpToken(p,&h,&size) ) return 1 ;
        p++ ;
    }
    return 0 ;
}

/* ------------------------------------------------------------------ */
/* Tab master side                                                     */
/* ------------------------------------------------------------------ */

/* Our window class name is fixed, so any process on the desktop can find
   the master and ask it to spawn an arbitrary command line. Only requests
   coming from another copy of this very executable are honoured. */
static int SenderIsOurselves( DWORD pid )
{
    HANDLE h ;
    char his[MAX_PATH+1] = "", mine[MAX_PATH+1] = "" ;
    int ok = 0 ;

    if( !pid ) return 0 ;
    if( pid == GetCurrentProcessId() ) return 1 ;
    h = OpenProcess( PROCESS_QUERY_INFORMATION|PROCESS_VM_READ, FALSE, pid ) ;
    if( !h ) return 0 ;
    if( GetModuleFileNameExA( h, NULL, his, sizeof(his)-1 ) ) {
        GetModuleFileNameA( NULL, mine, sizeof(mine)-1 ) ;
        ok = !stricmp( his, mine ) ;
    }
    CloseHandle( h ) ;
    return ok ;
}

/* The dpi of the monitor a window is on. Looked up rather than linked to:
   it came with Windows 10, and older ones have a single dpi for everything. */
static int WindowDpi( HWND hwnd )
{
    typedef UINT (WINAPI *GETDPIFORWINDOW)( HWND ) ;
    static GETDPIFORWINDOW fn = NULL ;
    static int looked = 0 ;
    int dpi = 0 ;
    if( !looked ) {
        looked = 1 ;
        fn = (GETDPIFORWINDOW)(void*)GetProcAddress(
                 GetModuleHandleA("user32.dll"), "GetDpiForWindow" ) ;
    }
    if( fn ) dpi = (int)fn( hwnd ) ;
    if( dpi<=0 ) {
        HDC hdc = GetDC( hwnd ) ;
        if( hdc ) {
            dpi = GetDeviceCaps( hdc, LOGPIXELSX ) ;
            ReleaseDC( hwnd, hdc ) ;
        }
    }
    return dpi>0 ? dpi : 96 ;
}

/* a frame metric at the dpi of the master window */
static int FrameMetric( int index )
{
    typedef int (WINAPI *GETMETRICFORDPI)( int, UINT ) ;
    static GETMETRICFORDPI fn = NULL ;
    static int looked = 0 ;
    if( !looked ) {
        looked = 1 ;
        fn = (GETMETRICFORDPI)(void*)GetProcAddress(
                 GetModuleHandleA("user32.dll"), "GetSystemMetricsForDpi" ) ;
    }
    return fn ? fn( index, (UINT)g_dpi ) : GetSystemMetrics( index ) ;
}

/* The shell message font at g_dpi. Windows reports it at the dpi of the
   system, which is that of the main monitor and not always ours; unlike the
   fixed 8pt DEFAULT_GUI_FONT stock object it does follow the scaling. */
static void MakeStripFont(void)
{
    NONCLIENTMETRICSA ncm ;
    HFONT old = g_hFont ;
    HDC hdc = GetDC( NULL ) ;
    int sys = hdc ? GetDeviceCaps( hdc, LOGPIXELSY ) : 96 ;
    if( hdc ) ReleaseDC( NULL, hdc ) ;
    if( sys<=0 ) sys = 96 ;
    g_hFont = NULL ;
    memset( &ncm, 0, sizeof(ncm) ) ;
    ncm.cbSize = sizeof(ncm) ;
    if( SystemParametersInfoA( SPI_GETNONCLIENTMETRICS,
                               sizeof(ncm), &ncm, 0 ) ) {
        ncm.lfMessageFont.lfHeight =
            MulDiv( ncm.lfMessageFont.lfHeight, g_dpi, sys ) ;
        g_hFont = CreateFontIndirectA( &ncm.lfMessageFont ) ;
    }
    if( !g_hFont ) g_hFont = (HFONT)GetStockObject( DEFAULT_GUI_FONT ) ;
    if( g_hTab  ) SendMessageA( g_hTab,  WM_SETFONT, (WPARAM)g_hFont, TRUE ) ;
    if( g_hPlus ) SendMessageA( g_hPlus, WM_SETFONT, (WPARAM)g_hFont, TRUE ) ;
    if( old && old != (HFONT)GetStockObject(DEFAULT_GUI_FONT) )
        DeleteObject( old ) ;
}

/* 96 dpi design values scaled to the master window */
static int Scale( int v )
{
    int r = MulDiv( v, g_dpi, 96 ) ;
    return r>0 ? r : 1 ;
}

/* In title bar mode the client area reaches the very top of the window,
   so a few bare pixels are left above the tab strip for the top resize
   border to stay grabbable. A maximised window is not resized by its
   edges and needs none. */
/* pct% of the way from a to b */
static COLORREF Blend( COLORREF a, COLORREF b, int pct )
{
    return RGB( (GetRValue(a)*(100-pct) + GetRValue(b)*pct)/100,
                (GetGValue(a)*(100-pct) + GetGValue(b)*pct)/100,
                (GetBValue(a)*(100-pct) + GetBValue(b)*pct)/100 ) ;
}

static int TitleInset(void)
{
    if( !g_titlebar ) return 0 ;
    if( g_hMaster && IsZoomed(g_hMaster) ) return 0 ;
    return Scale(5) ;
}

static int CapBtnW(void) { return Scale(46) ; }

/* The program icon at the size the strip wants it, asked of the resource
   at that size rather than stretched from 32x32, so it stays crisp at any
   dpi. IDI_MAINICON is putty.rc's own id; we are the same executable. */
#define TAB_ICON_RES   200      /* IDI_MAINICON,   putty.ico            */
#define TAB_ICON_KITTY   2      /* IDI_MAINICON_1, kitty.ico            */
#define TAB_ICON_RES_0   1      /* IDI_MAINICON_0, the first of the set */

/* the icon shown when a tab has nothing of its own to show */
static int TabIconRes(void)
{
    return TAB_ICON_RES ;     /* the one program icon this build has */
}

static int TabIconSize(void) { return Scale(16) ; }

static HICON TabIcon(void)
{
    int sz = TabIconSize() ;
    if( !g_icons ) return NULL ;
    if( g_tabIcon && g_tabIconSz==sz ) return g_tabIcon ;
    if( g_tabIcon ) { DestroyIcon( g_tabIcon ) ; g_tabIcon = NULL ; }
    g_tabIcon = (HICON)LoadImageA( GetModuleHandle(NULL),
                    MAKEINTRESOURCEA(TabIconRes()), IMAGE_ICON,
                    sz, sz, LR_DEFAULTCOLOR ) ;
    g_tabIconSz = sz ;
    return g_tabIcon ;
}

/* A tab card with corners that do not have stairs in them. GDI's RoundRect
   is not antialiased, and at this radius the steps are plain to see next
   to a browser's tabs, so the shape is drawn four times over on a scratch
   bitmap and shrunk with a halftone stretch. The band behind a card is one
   flat colour, so an opaque blit is all it takes. */
static void FillRoundedCard( HDC dc, const RECT *r, COLORREF bg,
                             COLORREF fill, int ellipse )
{
    const int S = 4 ;
    int w = r->right - r->left, h = r->bottom - r->top ;
    HDC     mem ;
    HBITMAP bmp ;
    HGDIOBJ obmp, obr, open ;
    HBRUSH  back, face ;
    HPEN    pen ;
    RECT    all ;

    if( w <= 0 || h <= 0 ) return ;

    back = CreateSolidBrush( bg ) ;
    face = CreateSolidBrush( fill ) ;
    pen  = CreatePen( PS_SOLID, 1, fill ) ;

    mem = CreateCompatibleDC( dc ) ;
    bmp = mem ? CreateCompatibleBitmap( dc, w*S, h*S ) : NULL ;
    if( !bmp ) {
        /* out of room for the scratch bitmap: the plain shape still works */
        if( mem ) DeleteDC( mem ) ;
        obr  = SelectObject( dc, face ) ;
        open = SelectObject( dc, pen ) ;
        RoundRect( dc, r->left, r->top, r->right, r->bottom,
                   ellipse, ellipse ) ;
        SelectObject( dc, open ) ;
        SelectObject( dc, obr ) ;
    } else {
        obmp = SelectObject( mem, bmp ) ;
        all.left = 0 ; all.top = 0 ; all.right = w*S ; all.bottom = h*S ;
        FillRect( mem, &all, back ) ;
        obr  = SelectObject( mem, face ) ;
        open = SelectObject( mem, pen ) ;
        RoundRect( mem, 0, 0, w*S, h*S, ellipse*S, ellipse*S ) ;
        SelectObject( mem, open ) ;
        SelectObject( mem, obr ) ;
        SetStretchBltMode( dc, HALFTONE ) ;
        SetBrushOrgEx( dc, 0, 0, NULL ) ;
        StretchBlt( dc, r->left, r->top, w, h, mem, 0, 0, w*S, h*S, SRCCOPY ) ;
        SelectObject( mem, obmp ) ;
        DeleteObject( bmp ) ;
        DeleteDC( mem ) ;
    }
    DeleteObject( back ) ;
    DeleteObject( face ) ;
    DeleteObject( pen ) ;
}

/* The default tab mark, drawn rather than loaded: a rounded tile carrying
   a prompt, in the same two colours as the label beside it, so it belongs
   to the strip in either theme instead of being a bitmap pasted onto it.
   GDI will not antialias a rounded rectangle or a thick polyline, and at
   this size that shows badly, so the shape is drawn four times over and
   shrunk with a halftone stretch, which is what gives it smooth edges. */
static void DrawTerminalMark( HDC dc, int x, int y, int sz,
                              COLORREF bg, COLORREF fg )
{
    const int S = 4 ;
    int W = sz * S ;
    int t = W/11 ;
    HDC      mem ;
    HBITMAP  bmp ;
    HGDIOBJ  obmp, obr, open ;
    HBRUSH   back, face ;
    HPEN     edge, ink ;
    LOGBRUSH lb ;
    RECT     all ;
    POINT    chev[3] ;

    if( sz <= 0 ) return ;
    if( t < 1 ) t = 1 ;
    mem = CreateCompatibleDC( dc ) ;
    if( !mem ) return ;
    bmp = CreateCompatibleBitmap( dc, W, W ) ;
    if( !bmp ) { DeleteDC( mem ) ; return ; }
    obmp = SelectObject( mem, bmp ) ;

    back = CreateSolidBrush( bg ) ;
    face = CreateSolidBrush( fg ) ;
    edge = CreatePen( PS_SOLID, 1, fg ) ;

    all.left = 0 ; all.top = 0 ; all.right = W ; all.bottom = W ;
    FillRect( mem, &all, back ) ;

    obr  = SelectObject( mem, face ) ;
    open = SelectObject( mem, edge ) ;
    RoundRect( mem, 0, 0, W, W, W*45/100, W*45/100 ) ;
    SelectObject( mem, open ) ;
    SelectObject( mem, obr ) ;

    /* the prompt, cut back out of the tile */
    lb.lbStyle = BS_SOLID ; lb.lbColor = bg ; lb.lbHatch = 0 ;
    ink = ExtCreatePen( PS_GEOMETRIC|PS_SOLID|PS_ENDCAP_ROUND|PS_JOIN_ROUND,
                        t, &lb, 0, NULL ) ;
    if( ink ) {
        open = SelectObject( mem, ink ) ;
        chev[0].x = W*29/100 ; chev[0].y = W*33/100 ;
        chev[1].x = W*47/100 ; chev[1].y = W*50/100 ;
        chev[2].x = W*29/100 ; chev[2].y = W*67/100 ;
        Polyline( mem, chev, 3 ) ;
        MoveToEx( mem, W*55/100, W*67/100, NULL ) ;
        LineTo  ( mem, W*73/100, W*67/100 ) ;
        SelectObject( mem, open ) ;
        DeleteObject( ink ) ;
    }

    SetStretchBltMode( dc, HALFTONE ) ;
    SetBrushOrgEx( dc, 0, 0, NULL ) ;
    StretchBlt( dc, x, y, sz, sz, mem, 0, 0, W, W, SRCCOPY ) ;

    SelectObject( mem, obmp ) ;
    DeleteObject( bmp ) ;
    DeleteDC( mem ) ;
    DeleteObject( back ) ;
    DeleteObject( face ) ;
    DeleteObject( edge ) ;
}

/* A session picks its own icon in KiTTY - one of the ones built into the
   executable, or an .ico file of its own - and each terminal reports the
   one it settled on as it embeds itself. Show that on its tab, so a strip
   of tabs is told apart by more than the text. Until a session has said,
   or if what it named will not load, the program icon stands in. */
static HICON TabItemIcon( int index )
{
    int sz = TabIconSize() ;
    TabEntry *e ;

    if( !g_icons ) return NULL ;
    if( g_icons != TAB_ICONS_SESSION ) return TabIcon() ;
    if( index<0 || index>=g_nTabs ) return TabIcon() ;
    e = &g_tabs[index] ;
    if( !e->icon[0] ) return TabIcon() ;

    if( e->hIconSz != sz ) {
        if( e->hIcon ) DestroyIcon( e->hIcon ) ;
        e->hIcon = NULL ;
        if( e->icon[0]=='#' )
            e->hIcon = (HICON)LoadImageA( GetModuleHandle(NULL),
                           MAKEINTRESOURCEA(atoi(e->icon+1)), IMAGE_ICON,
                           sz, sz, LR_DEFAULTCOLOR ) ;
        else
            e->hIcon = (HICON)LoadImageA( NULL, e->icon, IMAGE_ICON,
                           sz, sz, LR_LOADFROMFILE ) ;
        e->hIconSz = sz ;   /* set even on failure: do not retry each paint */
    }
    return e->hIcon ? e->hIcon : TabIcon() ;
}

static int TabStripHeight(void)
{
    RECT rc ;
    int n, h = Scale(26) ;
    if( g_hTab ) {
        n = TabCtrl_GetItemCount( g_hTab ) ;
        if( n>0 && TabCtrl_GetItemRect( g_hTab, n-1, &rc ) )
            h = rc.bottom + Scale(3) ;
    }
    /* room for a caption button next to the tabs */
    if( g_titlebar && h < Scale(32) ) h = Scale(32) ;
    return h + TitleInset() ;
}

/* An owner-drawn tab control cannot measure its own labels, so every item
   keeps the default (far too narrow) width unless it is set explicitly.
   Size the items after the widest label, plus room for the close cross. */
static void MasterUpdateTabWidth( int room )
{
    HDC dc ;
    HGDIOBJ old ;
    int i, tw = 0, th = 0 ;

    if( !g_hTab || g_nTabs<=0 ) { g_itemW = 0 ; return ; }
    dc = GetDC( g_hTab ) ;
    if( !dc ) return ;
    old = SelectObject( dc, g_hFont ? (HGDIOBJ)g_hFont
                                    : GetStockObject(DEFAULT_GUI_FONT) ) ;
    for( i = 0 ; i < g_nTabs ; i++ ) {
        char text[256] = "" ;
        TCITEMA tce ;
        SIZE sz ;
        memset( &tce, 0, sizeof(tce) ) ;
        tce.mask       = TCIF_TEXT ;
        tce.pszText    = text ;
        tce.cchTextMax = sizeof(text)-1 ;
        if( !TabCtrl_GetItem( g_hTab, i, &tce ) ) continue ;
        if( !GetTextExtentPoint32A( dc, text, (int)strlen(text), &sz ) ) continue ;
        if( sz.cx > tw ) tw = sz.cx ;
        if( sz.cy > th ) th = sz.cy ;
    }
    SelectObject( dc, old ) ;
    ReleaseDC( g_hTab, dc ) ;

    if( th <= 0 ) th = Scale(14) ;
    /* label + left padding + the cross + the borders the control keeps
       for itself; measured generously so a name is not ellipsised for the
       sake of a couple of pixels */
    tw += Scale(24) + Scale(TAB_CLOSE_W) + Scale(10) ;
    if( g_icons ) tw += TabIconSize() + Scale(8) ;
    if( tw < Scale(80)  ) tw = Scale(80) ;
    if( tw > Scale(280) ) tw = Scale(280) ;     /* longer names ellipsise */

    /* When they will not all fit, narrow them until they do, the way a
       modern terminal does, rather than hand the strip a pair of scroll
       arrows for a couple of tabs. Below a floor the names stop being
       readable and the arrows really are the only answer. */
    if( room > 0 && tw*g_nTabs > room ) {
        int fit = room / g_nTabs ;
        if( fit < Scale(70) ) fit = Scale(70) ;
        if( fit < tw ) tw = fit ;
    }

    g_itemW = tw ;
    TabCtrl_SetItemSize( g_hTab, tw, th + Scale(8) ) ;
}

/* No embedded terminal is ever moved smaller than this. A terminal is a
   child window, so it has no say in its own size: whatever rectangle it
   is given, it works out how many rows and columns fit, clamps that to
   1x1 and tells the server. A session squeezed to one row takes a tmux
   session with it - tmux resizes to the smallest client attached, and
   what was on screen does not come back. A window too short to hold a
   terminal therefore clips one instead of shrinking it. */
#define TERM_MIN_W   Scale(160)
#define TERM_MIN_H   Scale(80)

static void MasterLayout(void)
{
    RECT rc ;
    int strip ;
    if( !g_hMaster ) return ;

    /* Nothing is laid out while the host is an icon. A minimised window
       has a client area of nothing, and laying the terminals out inside
       it moves every one of them to a rectangle of no size at all. They
       are ordinary child windows, so they never see SIZE_MINIMIZED and
       never take PuTTY's "this is a minimise, leave the terminal alone"
       path: each one works out how many columns fit, clamps that to 1x1
       and tells the server the terminal is now one character across. A
       tmux session believes it and resizes to match, and what was on
       screen is gone before the window comes back. The restore sends a
       WM_SIZE of its own, which lays everything out again. */
    if( IsIconic( g_hMaster ) ) return ;

    GetClientRect( g_hMaster, &rc ) ;
    if( rc.right <= 0 || rc.bottom <= 0 ) return ;
    {
        int top   = TitleInset() ;
        int plusw = Scale(24) ;
        int avail = rc.right ;
        /* The control lays its first item out two pixels in from the left
           and treats the items as no longer fitting the moment the last
           one reaches the right edge - at which point it scrolls itself
           by a whole item and puts up the overflow arrows. Measured: three
           tabs of 110 fit a control 333 wide and not one 332 wide. The
           strip was being given exactly n*width + 2, one pixel short, so
           the arrows were there however few tabs and however wide the
           window. Keep a margin at both ends, and take it out of the room
           the tabs are narrowed to fit. */
        int margin = Scale(6) ;
        int room, tabw, x, n ;

        /* how much of the band the tabs may have, settled before their
           width is, so they can be narrowed to fit it */
        if( g_titlebar ) avail -= 3*CapBtnW() ;
        room = avail - plusw - Scale(12) ;
        if( room < Scale(40) ) room = Scale(40) ;

        MasterUpdateTabWidth( room - margin ) ;
        n     = TabCtrl_GetItemCount( g_hTab ) ;
        strip = TabStripHeight() ;

        /* The strip is sized from the item width we just set, never from
           TabCtrl_GetItemRect: once the control is scrolled, that rect is
           measured from the scroll position, so a strip sized by it came
           out short, which made the overflow worse, which scrolled it
           further - the arrows appeared and then never went away however
           wide the window was pulled. */
        if( g_titlebar ) {
            /* In the title bar the strip is only as wide as the tabs it
               holds. Stretching it across the band drew the control's own
               frame on into empty space, which ended in mid air beside the
               caption buttons, and left "+" sitting on top of a sibling
               that repainted over it - which is why "+" only showed up
               once the mouse had been over it. */
            tabw = ( n>0 ) ? n*g_itemW + margin : Scale(40) ;
            if( tabw > room ) tabw = room ;
            if( tabw < Scale(40) ) tabw = Scale(40) ;
            x = tabw + Scale(6) ;
        } else {
            /* unchanged: the strip fills the band and "+" sits on it */
            tabw = avail ;
            x = ( n>0 ) ? n*g_itemW + Scale(6) : Scale(4) ;
            if( x > avail - plusw - Scale(4) ) x = avail - plusw - Scale(4) ;
            if( x < Scale(4) ) x = Scale(4) ;
        }
        /* taller than the band in title bar mode: whatever the control
           insists on drawing under its tabs then falls below the strip,
           where the terminals cover it */
        /* exactly the band: the control used to be made taller so that
           the frame it drew for itself fell below the strip where the
           terminals cover it, but the strip is painted here now and all
           that extra height did was hang an offcut under the tabs */
        MoveWindow( g_hTab, 0, top, tabw, strip - top, TRUE ) ;
        if( g_hPlus ) {
            int ph = strip - top - Scale(6) ;
            if( ph < Scale(16) ) ph = Scale(16) ;
            MoveWindow( g_hPlus, x, top + (strip-top-ph)/2, plusw, ph, TRUE ) ;
        }
    }
    if( g_tiled ) {
        /* every embedded terminal at once, in a square-ish grid */
        int i, n = 0, k = 0, cols, rows, cw, ch, gap = Scale(2) ;
        for( i = 0 ; i < g_nTabs ; i++ ) if( g_tabs[i].hwnd ) n++ ;
        if( n > 0 ) {
            for( cols = 1 ; cols*cols < n ; cols++ ) ;
            rows = ( n + cols - 1 ) / cols ;
            cw = rc.right / cols ;
            ch = ( rc.bottom - strip ) / rows ;
            for( i = 0 ; i < g_nTabs ; i++ ) {
                int w, h ;
                if( !g_tabs[i].hwnd ) continue ;
                w = cw - 2*gap ; if( w < TERM_MIN_W ) w = TERM_MIN_W ;
                h = ch - 2*gap ; if( h < TERM_MIN_H ) h = TERM_MIN_H ;
                MoveWindow( g_tabs[i].hwnd,
                            (k%cols)*cw + gap, strip + (k/cols)*ch + gap,
                            w, h, TRUE ) ;
                k++ ;
            }
        }
    } else {
        int i ;
        int w = rc.right - Scale(4), h = rc.bottom - strip - Scale(4) ;
        if( w < TERM_MIN_W ) w = TERM_MIN_W ;
        if( h < TERM_MIN_H ) h = TERM_MIN_H ;
        for( i = 0 ; i < g_nTabs ; i++ )
            if( g_tabs[i].hwnd )
                MoveWindow( g_tabs[i].hwnd, Scale(2), strip+Scale(2),
                            w, h, TRUE ) ;
    }
}

static void MasterSetTitle( int index )
{
    char title[512] = "" ;
    if( index>=0 && index<g_nTabs && g_tabs[index].hwnd ) {
        GetWindowTextA( g_tabs[index].hwnd, title, sizeof(title)-1 ) ;
    }
    if( !title[0] ) strcpy( title, appname ) ;
    {
        char full[700] ;
        /* the terminal title already ends in the application name */
        if( g_group[0] )
            snprintf( full, sizeof(full), "%s [%s %d/%d]", title, g_group,
                      g_nTabs?TabCtrl_GetCurSel(g_hTab)+1:0, g_nTabs ) ;
        else
            snprintf( full, sizeof(full), "%s [%d/%d]", title,
                      g_nTabs?TabCtrl_GetCurSel(g_hTab)+1:0, g_nTabs ) ;
        SetWindowTextA( g_hMaster, full ) ;
    }
}

static void MasterActivate( int index )
{
    int i ;
    if( index<0 || index>=g_nTabs ) return ;

    /* The strip is updated first, before anything touches the windows.
       Hiding the outgoing terminal hands its focus back to the master,
       and the master's WM_SETFOCUS pushes the focus into whichever tab
       the strip currently names. If that were still the outgoing tab we
       would focus the window we are in the middle of hiding, it would
       answer with TABS_SWITCH_SELF, and the two tabs would trade the
       selection back and forth for ever - which is what Ctrl+Tab did. */
    TabCtrl_SetCurSel( g_hTab, index ) ;

    /* in tiled mode every session stays on screen; activating one only
       moves the selection and the keyboard focus */
    if( !g_tiled )
        for( i = 0 ; i < g_nTabs ; i++ ) {
            if( g_tabs[i].hwnd )
                ShowWindow( g_tabs[i].hwnd, (i==index)?SW_SHOW:SW_HIDE ) ;
        }
    if( g_tabs[index].hwnd ) {
        SetFocus( g_tabs[index].hwnd ) ;
        MasterLayout() ;
    }
    MasterSetTitle( index ) ;
}

/* Switch between one session at a time and all of them side by side. */
static void MasterSetTiled( int on )
{
    int i, cur ;
    if( g_tiled == (on?1:0) ) return ;
    g_tiled = on ? 1 : 0 ;
    if( g_tiled ) {
        for( i = 0 ; i < g_nTabs ; i++ )
            if( g_tabs[i].hwnd ) ShowWindow( g_tabs[i].hwnd, SW_SHOW ) ;
        MasterLayout() ;
    } else {
        cur = TabCtrl_GetCurSel( g_hTab ) ;
        MasterActivate( cur<0 ? 0 : cur ) ;
    }
    InvalidateRect( g_hMaster, NULL, TRUE ) ;
}

/* Hand the keyboard back to the visible terminal. Every control of the
   master (the "+" button, the tab strip, a popup menu) steals the focus
   when it is clicked, and the embedded terminal has no way to take it
   back by itself. */
static void MasterFocusCurrentTab(void)
{
    int cur = TabCtrl_GetCurSel( g_hTab ) ;
    if( cur>=0 && cur<g_nTabs && g_tabs[cur].hwnd )
        SetFocus( g_tabs[cur].hwnd ) ;
}

/* A tab that goes away on its own leaves no trace: the session is simply
   not there any more, with nothing on screen to say why. One line in the
   same folder the crash reports go to says which it was, how long it had
   been open, and what became of the process - an exit code, or a window
   that stopped existing while the process carried on. A session that
   finished cleanly is not written down: closing a tab or logging out is
   no news, and a log full of it hides the lines worth reading. */
static void MasterNoteTabGone( int index, const char *why, DWORD code )
{
    char folder[MAX_PATH], path[MAX_PATH+32] ;
    SYSTEMTIME st ;
    FILE *fp ;
    if( index<0 || index>=g_nTabs ) return ;
    if( code==0 ) return ;
    if( !CrashFolder( folder, sizeof(folder) ) ) return ;
    snprintf( path, sizeof(path), "%s\\tabs.log", folder ) ;
    fp = fopen( path, "a" ) ;
    if( !fp ) return ;
    GetLocalTime( &st ) ;
    fprintf( fp, "%04d-%02d-%02d %02d:%02d:%02d  tab %d/%d \"%s\" pid %lu  %s",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             index+1, g_nTabs,
             g_tabs[index].label[0] ? g_tabs[index].label : "(no name)",
             (unsigned long)g_tabs[index].pid, why ) ;
    if( code != STILL_ACTIVE ) {
        /* An exit code is not worth much on its own. The ones that mean
           the process was killed rather than finished are worth naming,
           and the first of them is why a session can disappear with no
           crash report: Windows stops a process whose heap is found
           corrupted without raising an exception first, so the handler
           that writes those reports never runs. */
        const char *name = NULL ;
        switch( code ) {
          case 0xC0000374: name = "heap corruption" ;        break ;
          case 0xC0000005: name = "access violation" ;       break ;
          case 0xC0000409: name = "stack buffer overrun" ;   break ;
          case 0xC000001D: name = "illegal instruction" ;    break ;
          case 0xC00000FD: name = "stack overflow" ;         break ;
          case 0xC0000094: name = "divide by zero" ;         break ;
          case 0xC0000017: name = "out of memory" ;          break ;
        }
        fprintf( fp, ", exit code %lu", (unsigned long)code ) ;
        if( name ) fprintf( fp, " (0x%08lX, %s)", (unsigned long)code, name ) ;
    }
    if( g_tabs[index].openedTick )
        fprintf( fp, ", open for %lu s",
                 (unsigned long)((GetTickCount()-g_tabs[index].openedTick)/1000) ) ;
    fprintf( fp, "\n" ) ;
    fclose( fp ) ;
}

static void MasterRemoveTab( int index )
{
    int cur ;
    if( index<0 || index>=g_nTabs ) return ;
    cur = TabCtrl_GetCurSel( g_hTab ) ;
    /* a session may end while the mouse is holding a tab */
    if( index==g_dragFrom ) {
        if( g_dragging ) ReleaseCapture() ;
        g_dragFrom = -1 ; g_dragging = 0 ; g_closeArmed = -1 ;
    } else if( index < g_dragFrom ) {
        g_dragFrom-- ;
        if( g_closeArmed>=0 ) g_closeArmed-- ;
    }
    if( g_tabs[index].hProc ) CloseHandle( g_tabs[index].hProc ) ;
    if( g_tabs[index].hIcon ) DestroyIcon( g_tabs[index].hIcon ) ;
    TabCtrl_DeleteItem( g_hTab, index ) ;
    memmove( g_tabs+index, g_tabs+index+1,
             (g_nTabs-index-1)*sizeof(TabEntry) ) ;
    g_nTabs-- ;
    memset( &g_tabs[g_nTabs], 0, sizeof(TabEntry) ) ;
    MasterLayout() ;

    /* Deleting the item does not hand the selection to anybody, so the
       host was left showing nothing at all. Move to the tab that took its
       place, or to the one before it when the last tab was closed. */
    if( g_nTabs > 0 ) {
        int next ;
        if( cur > index )      next = cur - 1 ;   /* it shifted down    */
        else if( cur < index ) next = cur ;       /* unaffected         */
        else                   next = index ;     /* took its place     */
        if( next >= g_nTabs ) next = g_nTabs - 1 ;
        if( next < 0 ) next = 0 ;
        MasterActivate( next ) ;
    }
}

static void MasterCloseTab( int index )
{
    if( index<0 || index>=g_nTabs ) return ;
    if( g_tabs[index].hwnd ) {
        PostMessageA( g_tabs[index].hwnd, WM_CLOSE, 0, 0 ) ;
    } else if( g_tabs[index].hProc ) {
        TerminateProcess( g_tabs[index].hProc, 0 ) ;
    }
}

/* Read the value that follows a switch: a "quoted value" or a bare word.
   Copies it into 'out' and returns a pointer past the value. */
static char *ReadArgValue( char *after, char *out, size_t outsz )
{
    size_t n = 0 ;
    while( *after==' ' ) after++ ;
    if( *after=='"' ) {
        after++ ;
        while( *after && *after!='"' ) {
            if( n+1 < outsz ) out[n++] = *after ;
            after++ ;
        }
        if( *after=='"' ) after++ ;
    } else {
        while( *after && *after!=' ' ) {
            if( n+1 < outsz ) out[n++] = *after ;
            after++ ;
        }
    }
    out[n] = '\0' ;
    return after ;
}

static void MasterSpawn( const char *args )
{
    char exe[MAX_PATH+10] = "" ;
    char cmd[4200] = "" ;
    char label[128] = "" ;
    char *work = NULL, *a = NULL ;
    STARTUPINFOA si ;
    PROCESS_INFORMATION pi ;

    if( g_nTabs >= MAX_TABS ) return ;

    /* Work on a mutable copy: the private -tabname token is taken back out
       of the command line before the child process ever sees it. */
    if( args ) {
        work = (char*) malloc( strlen(args)+1 ) ;
        if( !work ) return ;
        strcpy( work, args ) ;
        a = work ;
    }

    /* internal session command lines are built as "putty <args>" by the
       original PuTTY code: the leading program dummy token must be removed
       because we prepend our own quoted executable path */
    while( a && *a==' ' ) a++ ;
    if( a && !strnicmp(a,"putty",5) && (a[5]==' '||a[5]=='\0') ) {
        a += 5 ;
        while( *a==' ' ) a++ ;
    }

    /* How this tab is labelled. -tabname is ours, added by whoever asked
       for the tab when the configuration came from a saved session. Failing
       that, take the session named on the command line. A tab that belongs
       to no saved session keeps following the terminal title, as before. */
    if( a ) {
        char *t = FindToken( a, "-tabname" ) ;
        if( t ) {
            char *e = ReadArgValue( t+8, label, sizeof(label) ) ;
            while( t < e ) *t++ = ' ' ;
            while( *a==' ' ) a++ ;
        }
    }
    if( a && !label[0] ) {
        char *t = FindToken( a, "-load" ) ;
        if( t ) ReadArgValue( t+5, label, sizeof(label) ) ;
        else if( *a=='@' ) {
            size_t n ;
            strncpy( label, a+1, sizeof(label)-1 ) ;
            label[sizeof(label)-1] = '\0' ;
            n = strlen(label) ;
            while( n>0 && label[n-1]==' ' ) label[--n] = '\0' ;
        }
    }

    GetModuleFileNameA( NULL, exe, sizeof(exe)-1 ) ;
    /* the command line arrives through WM_COPYDATA and may be of any
       length: it must never be allowed to overflow 'cmd'. Room needed: the
       quoted exe, the args, " -kittyembed 0x" + 16 hex digits, the NUL. */
    if( strlen(exe) + (a?strlen(a):0) + 40 >= sizeof(cmd) ) {
        MessageBoxA( g_hMaster, "Command line too long for a new tab",
                     appname, MB_OK|MB_ICONWARNING ) ;
        if( a ) CloseArgHandles( a ) ;
        free( work ) ;
        return ;
    }
    if( a && *a )
        snprintf( cmd, sizeof(cmd), "\"%s\" %s -kittyembed 0x%lX", exe, a, (unsigned long)(DWORD_PTR)g_hMaster ) ;
    else
        snprintf( cmd, sizeof(cmd), "\"%s\" -kittyembed 0x%lX", exe, (unsigned long)(DWORD_PTR)g_hMaster ) ;

    memset(&si,0,sizeof(si)) ; si.cb = sizeof(si) ;
    memset(&pi,0,sizeof(pi)) ;
    if( getenv("KITTY_TABS_DEBUG") ) {
        FILE * fp = fopen( "kitty_tabs.log", "a" ) ;
        if( fp ){ fprintf(fp,"[master] spawn: %s\n", cmd ); fclose(fp);} }
    if( !CreateProcessA( NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi ) ) {
        MessageBoxA( g_hMaster, "Unable to start a new tab session",
                     appname, MB_OK|MB_ICONWARNING ) ;
        free( work ) ;
        return ;
    }
    CloseHandle( pi.hThread ) ;

    {
        int i = g_nTabs++ ;
        memset( &g_tabs[i], 0, sizeof(TabEntry) ) ;
        g_tabs[i].pid   = pi.dwProcessId ;
        g_tabs[i].hProc = pi.hProcess ;
        g_tabs[i].openedTick = GetTickCount() ;
        strcpy( g_tabs[i].label, label ) ;
        /* a truncated command line would silently start the wrong session,
           so an oversized one simply disables "duplicate" for that tab */
        if( a && !ArgsHaveHandle(a) && strlen(a) < sizeof(g_tabs[i].args) )
            strcpy( g_tabs[i].args, a ) ;
    }

    /* the one-shot shared memory handles are no longer needed */
    if( a ) CloseArgHandles( a ) ;
    free( work ) ;

    {
        TCITEMA tce ;
        char title[160] ;
        if( label[0] ) {
            strncpy( title, label, sizeof(title)-1 ) ;
            title[sizeof(title)-1] = '\0' ;
        } else
            sprintf( title, "Session %d...", g_nTabs ) ;
        memset(&tce,0,sizeof(tce)) ;
        tce.mask = TCIF_TEXT ;
        tce.pszText = title ;
        TabCtrl_InsertItem( g_hTab, g_nTabs-1, &tce ) ;
    }
    g_lastSpawnTick = GetTickCount() ;
    /* Do not switch to the new tab yet: its terminal window does not exist
       until the child process has started and connected. MasterEmbed()
       activates it once there is something to draw, so the session the user
       is looking at stays on screen instead of flashing an empty tab. */
    if( g_nTabs==1 ) TabCtrl_SetCurSel( g_hTab, 0 ) ;
    MasterLayout() ;
    MasterSetTitle( TabCtrl_GetCurSel(g_hTab) ) ;
}

static void MasterEmbed( DWORD pid, HWND hwndChild )
{
    int i ;
    LONG_PTR style ;

    /* find the tab entry created at spawn time */
    for( i = 0 ; i < g_nTabs ; i++ )
        if( g_tabs[i].pid==pid && !g_tabs[i].hwnd ) break ;
    if( i>=g_nTabs ) {
        /* externally spawned with -kittyembed: create an entry */
        if( g_nTabs >= MAX_TABS ) return ;
        memset( &g_tabs[g_nTabs], 0, sizeof(TabEntry) ) ;
        g_tabs[g_nTabs].pid = pid ;
        g_tabs[g_nTabs].openedTick = GetTickCount() ;
        {
            TCITEMA tce ;
            memset(&tce,0,sizeof(tce)) ;
            tce.mask = TCIF_TEXT ;
            tce.pszText = "Session" ;
            TabCtrl_InsertItem( g_hTab, g_nTabs, &tce ) ;
        }
        g_nTabs++ ;
    }
    g_tabs[i].hwnd = hwndChild ;
    g_tabs[i].awaited = 0 ;

    /* turn the top level window into a child window */
    style = GetWindowLongPtr( hwndChild, GWL_STYLE ) ;
    style &= ~( WS_CAPTION|WS_THICKFRAME|WS_SYSMENU|WS_MINIMIZEBOX |
                WS_MAXIMIZEBOX|WS_POPUP ) ;
    style |= WS_CHILD|WS_VISIBLE ;
    SetWindowLongPtr( hwndChild, GWL_STYLE, style ) ;
    style = GetWindowLongPtr( hwndChild, GWL_EXSTYLE ) ;
    style &= ~( WS_EX_TOPMOST|WS_EX_WINDOWEDGE|WS_EX_DLGMODALFRAME|WS_EX_APPWINDOW ) ;
    style |= WS_EX_CONTROLPARENT ;
    SetWindowLongPtr( hwndChild, GWL_EXSTYLE, style ) ;
    SetWindowPos( hwndChild, NULL, 0, 0, 0, 0,
                  SWP_FRAMECHANGED|SWP_NOZORDER|SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE ) ;
    /* SetParent() must come last, on a window that already carries WS_CHILD:
       that is what makes Windows attach the two threads' input queues, and
       without the attachment the embedded terminal never sees a keystroke.
       Reparenting a still top level window only creates an owner relation.
       Do not "clean this up" by moving the call earlier. */
    SetParent( hwndChild, g_hMaster ) ;

    /* refresh tab label with the window title */
    {
        char title[256] = "" ;
        TCITEMA tce ;
        if( g_tabs[i].label[0] )
            strcpy( title, g_tabs[i].label ) ;
        else {
            GetWindowTextA( hwndChild, title, sizeof(title)-1 ) ;
            if( !title[0] ) strcpy(title,"Session") ;
        }
        memset(&tce,0,sizeof(tce)) ;
        tce.mask = TCIF_TEXT ;
        tce.pszText = title ;
        TabCtrl_SetItem( g_hTab, i, &tce ) ;
    }
    MasterActivate( i ) ;
    SetForegroundWindow( g_hMaster ) ;
}

static int MasterTabOfPid( DWORD pid )
{
    int i ;
    for( i = 0 ; i < g_nTabs ; i++ )
        if( g_tabs[i].pid == pid ) return i ;
    return -1 ;
}

static void MasterSwitch( DWORD pid, LONG param )
{
    int cur, from ;
    if( g_nTabs==0 ) return ;

    /* the request must come from one of our own tabs */
    from = MasterTabOfPid( pid ) ;
    if( from < 0 ) return ;

    cur = TabCtrl_GetCurSel( g_hTab ) ;
    if( cur<0 ) cur = 0 ;

    if( param==TABS_SWITCH_CLOSE ) {
        MasterCloseTab( from ) ;   /* the tab that asked, not the visible one */
        return ;
    }
    if( param==TABS_SWITCH_SELF ) {
        /* the user clicked inside that terminal (tiled mode shows them all
           at once): follow the click with the strip selection. Doing
           nothing when it is already current also stops the focus that
           MasterActivate() sets from coming straight back here. */
        if( from == cur ) return ;
        /* A pane nobody can see cannot have been clicked, so this is the
           stray focus Windows passes around while tabs are swapped, not a
           user request. Honouring it would undo the switch. */
        if( g_tabs[from].hwnd && !IsWindowVisible( g_tabs[from].hwnd ) )
            return ;
        /* The request was posted when that pane took the focus. If the
           focus has moved on since, it is stale and acting on it would
           drag the selection backwards - which is what several sessions
           starting at once used to do to each other. SetParent attached
           every child's input queue to ours, so GetFocus() sees them. */
        if( g_tabs[from].hwnd && GetFocus() != g_tabs[from].hwnd )
            return ;
        MasterActivate( from ) ;
        return ;
    }
    if( param>=TABS_SWITCH_INDEX && param<TABS_SWITCH_INDEX+MAX_TABS ) {
        MasterActivate( (int)param - TABS_SWITCH_INDEX ) ;
        return ;
    }
    /* a background tab must not move the selection under the user */
    if( from != cur ) return ;
    MasterActivate( (cur + (int)param + g_nTabs) % g_nTabs ) ;
}

static void MasterPoll(void)
{
    int i ;
    for( i = g_nTabs-1 ; i >= 0 ; i-- ) {
        int dead = FALSE ;
        DWORD ec = STILL_ACTIVE ;
        const char *why = NULL ;
        /* promised by another host and never delivered, or taken over by
           one: no longer ours, and nothing happened to the session */
        if( ( !g_tabs[i].hwnd && g_tabs[i].awaited &&
              GetTickCount()-g_tabs[i].awaited > HANDOVER_MS ) ||
            ( g_tabs[i].hwnd && IsWindow(g_tabs[i].hwnd) &&
              GetAncestor( g_tabs[i].hwnd, GA_PARENT )!=g_hMaster ) ) {
            MasterRemoveTab( i ) ;
            continue ;
        }
        if( g_tabs[i].hProc ) {
            if( GetExitCodeProcess( g_tabs[i].hProc, &ec ) )
                if( ec != STILL_ACTIVE ) {
                    dead = TRUE ;
                    why = ec ? "the session process exited" :
                               "the session ended" ;
                }
        }
        /* The window going while the process stays is the odd one, and
           the one worth having written down - but a session that is
           closing in the ordinary way destroys its window first and
           finishes a moment later, and a poll that lands in between saw
           exactly that. Give the process that moment before calling it
           odd, and claim nothing about a process we hold no handle to. */
        if( !dead && g_tabs[i].hwnd && !IsWindow(g_tabs[i].hwnd) ) {
            dead = TRUE ;
            if( !g_tabs[i].hProc )
                why = "the terminal window went away" ;
            else if( WaitForSingleObject( g_tabs[i].hProc, 1500 )==WAIT_OBJECT_0 &&
                     GetExitCodeProcess( g_tabs[i].hProc, &ec ) &&
                     ec != STILL_ACTIVE )
                why = ec ? "the session process exited" : "the session ended" ;
            else {
                ec  = STILL_ACTIVE ;
                why = "the terminal window went away, the process is still running" ;
            }
        }
        if( dead ) {
            MasterNoteTabGone( i, why ? why : "gone", ec ) ;
            MasterRemoveTab( i ) ;
            continue ;
        }
        /* a tab that carries a saved session name keeps it; the others
           follow the terminal title as before */
        if( g_tabs[i].hwnd && !g_tabs[i].label[0] ) {
            char title[256] = "" ;
            TCITEMA tce ;
            char shown[256] = "" ;
            GetWindowTextA( g_tabs[i].hwnd, title, sizeof(title)-1 ) ;
            memset(&tce,0,sizeof(tce)) ;
            tce.mask = TCIF_TEXT ;
            tce.pszText = shown ;
            tce.cchTextMax = sizeof(shown)-1 ;
            TabCtrl_GetItem( g_hTab, i, &tce ) ;
            /* only touch the strip when the title really moved on, so the
               tabs are not resized and repainted every 800 ms */
            if( title[0] && strcmp(title,shown) ) {
                memset(&tce,0,sizeof(tce)) ;
                tce.mask = TCIF_TEXT ;
                tce.pszText = title ;
                TabCtrl_SetItem( g_hTab, i, &tce ) ;
                MasterLayout() ;
            }
        }
    }
    if( g_hoverPos>=0 && GetTickCount()-g_hoverTick > 3000 ) {
        g_hoverPos = -1 ;       /* whoever was dragging is gone */
        InvalidateRect( g_hTab, NULL, FALSE ) ;
    }
    if( g_leavingTick ) return ;
    if( g_nTabs==0 && (GetTickCount()-g_lastSpawnTick)>5000 )
        DestroyWindow( g_hMaster ) ;
    else if( g_nTabs )
        MasterSetTitle( TabCtrl_GetCurSel(g_hTab) ) ;
}

/* ------------------------------------------------------------------ */
/* The "+" button: new tab from a saved session, or configuration box  */
/* ------------------------------------------------------------------ */
#define TABS_PLUS_ID   7
#define IDM_TABS_SESS  2000
#define MTU_CONFBOX    1004
#define MTU_TILE       1005

static void ShowPlusMenu(void)
{
    HMENU menu = CreatePopupMenu() ;
    struct sesslist sl ;
    RECT rc ;
    int i, n, id ;
    char chosen[512] = "" ;

    /* rebuilt on every click: sessions saved while the tab host is running
       must show up without having to restart it */
    get_sesslist( &sl, TRUE ) ;
    n = sl.nsessions ;
    if( getenv("KITTY_TABS_DEBUG") ) {
        FILE * fp = fopen( "kitty_tabs.log", "a" ) ;
        if( fp ){ fprintf(fp,"[master] plus menu, %d sessions\n", n ); fclose(fp);} }
    if( n>200 ) n = 200 ;
    for( i = 0 ; i < n ; i++ )
        AppendMenuA( menu, MF_STRING, IDM_TABS_SESS+i, sl.sessions[i] ) ;
    if( n>0 ) AppendMenuA( menu, MF_SEPARATOR, 0, NULL ) ;
    AppendMenuA( menu, MF_STRING, MTU_CONFBOX, "Open &configuration box" ) ;
    AppendMenuA( menu, MF_SEPARATOR, 0, NULL ) ;
    AppendMenuA( menu, MF_STRING|(g_tiled?MF_CHECKED:MF_UNCHECKED), MTU_TILE,
                 "&Tile all tabs" ) ;

    GetWindowRect( g_hPlus, &rc ) ;
    SetForegroundWindow( g_hMaster ) ;
    id = TrackPopupMenuEx( menu, TPM_LEFTALIGN|TPM_TOPALIGN|TPM_RETURNCMD,
                           rc.left, rc.bottom, g_hMaster, NULL ) ;
    /* the menu is a modal loop; post a dummy message to flush it */
    PostMessageA( g_hMaster, WM_NULL, 0, 0 ) ;
    DestroyMenu( menu ) ;

    if( id>=IDM_TABS_SESS && id<IDM_TABS_SESS+n ) {
        strncpy( chosen, sl.sessions[id-IDM_TABS_SESS], sizeof(chosen)-1 ) ;
        chosen[sizeof(chosen)-1] = '\0' ;
    }
    get_sesslist( &sl, FALSE ) ;

    if( chosen[0] ) {
        char a[600] ;
        snprintf( a, sizeof(a), "-load \"%s\"", chosen ) ;
        MasterSpawn( a ) ;
    } else if( id==MTU_CONFBOX ) {
        MasterSpawn( NULL ) ;
    } else if( id==MTU_TILE ) {
        MasterSetTiled( !g_tiled ) ;
    } else {
        /* Nothing chosen. The "+" button has taken the focus and the menu
           had it after that, so the terminal would stay deaf to the
           keyboard until the user clicked it: give the focus back. */
        MasterFocusCurrentTab() ;
    }
}

#define MTU_NEW_TAB     1001
#define MTU_CLOSE_TAB   1002
#define MTU_CLOSE_ALL   1003

static void MasterTabContextMenu( POINT pt )
{
    HMENU menu = CreatePopupMenu() ;
    int cur = TabCtrl_GetCurSel( g_hTab ) ;
    int hit ;
    TC_HITTESTINFO hi ;

    /* which tab was clicked? */
    {
        POINT c = pt ;
        ScreenToClient( g_hTab, &c ) ;
        hi.pt = c ;
        hit = TabCtrl_HitTest( g_hTab, &hi ) ;
        if( hit >= 0 ) { TabCtrl_SetCurSel( g_hTab, hit ) ; cur = hit ; }
    }
    AppendMenuA( menu, MF_ENABLED|MF_STRING, MTU_NEW_TAB,
                 "&New tab (duplicate)" ) ;
    AppendMenuA( menu, MF_ENABLED|MF_STRING, MTU_CLOSE_TAB,
                 "&Close tab" ) ;
    AppendMenuA( menu, MF_SEPARATOR, 0, NULL ) ;
    AppendMenuA( menu, MF_STRING|(g_tiled?MF_CHECKED:MF_UNCHECKED), MTU_TILE,
                 "&Tile all tabs" ) ;
    AppendMenuA( menu, MF_SEPARATOR, 0, NULL ) ;
    AppendMenuA( menu, MF_ENABLED|MF_STRING, MTU_CLOSE_ALL,
                 "Close &all tabs && exit" ) ;
    TrackPopupMenu( menu, TPM_LEFTALIGN|TPM_TOPALIGN, pt.x, pt.y, 0,
                    g_hMaster, NULL ) ;
    DestroyMenu( menu ) ;
    MasterFocusCurrentTab() ;
    (void)cur ;
}

/* The card a tab is drawn as. Horizontally it is the item; vertically it
   is the same band for every tab, taken from the control and not from the
   item, because the control hands back a taller, wider rectangle for the
   selected one and cards that do not line up are half of what made the
   strip look home made. It floats clear of the strip on all four sides -
   the way Brave draws a tab - rather than running off the bottom edge and
   leaving an offcut hanging below the strip. */
static void TabCardRect( const RECT *item, int selected, RECT *out )
{
    RECT cr, r = *item ;        /* by value: callers pass out == item */
    if( selected ) { r.left += Scale(2) ; r.right -= Scale(2) ; }
    if( g_hTab && GetClientRect( g_hTab, &cr ) ) {
        r.top    = cr.top    + Scale(3) ;
        r.bottom = cr.bottom - Scale(4) ;
    }
    *out = r ;
}

/* the close cross inside a card */
static void TabCloseRect( const RECT *item, RECT *out )
{
    int cy   = ( item->top + item->bottom ) / 2 ;
    int half = Scale(7) ;
    out->right  = item->right - Scale(8) ;
    out->left   = out->right - 2*half ;
    out->top    = cy - half ;
    out->bottom = cy + half ;
}

/* The strip is drawn the way a modern terminal draws one: an unselected
   tab is simply part of the band, separated from its neighbour by a
   hairline; the selected one is a rounded card in the terminal's own
   colour, reading as the front of the stack; the one under the pointer
   gets a hint of that card. The close cross only appears where it can be
   used, on the current tab and on the one being pointed at. */
static void DrawTabItem( LPDRAWITEMSTRUCT di )
{
    char text[256] = "" ;
    TCITEMA tce ;
    RECT rc = di->rcItem, cross ;
    COLORREF band = GetSysColor( COLOR_BTNFACE ) ;
    COLORREF face = GetSysColor( COLOR_WINDOW ) ;
    COLORREF behind = band ;    /* what the icon will be sitting on */
    COLORREF fg ;
    int selected = ( di->itemState & ODS_SELECTED ) != 0 ;
    int hot      = ( (int)di->itemID == g_hotTab ) ;
    int ellipse  = Scale(14) ;      /* a corner radius of 7, as Brave has */
    HBRUSH bandbr ;

    memset( &tce, 0, sizeof(tce) ) ;
    tce.mask       = TCIF_TEXT ;
    tce.pszText    = text ;
    tce.cchTextMax = sizeof(text) - 1 ;
    TabCtrl_GetItem( g_hTab, di->itemID, &tce ) ;

    bandbr = CreateSolidBrush( band ) ;
    FillRect( di->hDC, &rc, bandbr ) ;
    DeleteObject( bandbr ) ;

    TabCardRect( &di->rcItem, selected, &rc ) ;

    if( selected || hot ) {
        COLORREF fill = selected ? face : Blend( band, face, 55 ) ;
        behind = fill ;
        FillRoundedCard( di->hDC, &rc, band, fill, ellipse ) ;
    } else if( di->itemID > 0 &&
               (int)di->itemID - 1 != g_hotTab &&
               (int)di->itemID - 1 != TabCtrl_GetCurSel( g_hTab ) ) {
        /* a hairline between two quiet tabs */
        RECT sep ;
        HBRUSH sb = CreateSolidBrush(
                        Blend( band, GetSysColor(COLOR_BTNSHADOW), 40 ) ) ;
        sep.left   = rc.left ;
        sep.right  = rc.left + Scale(1) ;
        sep.top    = rc.top + (rc.bottom-rc.top)/4 ;
        sep.bottom = rc.bottom - (rc.bottom-rc.top)/4 ;
        FillRect( di->hDC, &sep, sb ) ;
        DeleteObject( sb ) ;
    }

    fg = selected ? GetSysColor( COLOR_WINDOWTEXT )
                  : Blend( GetSysColor(COLOR_BTNTEXT), band, 32 ) ;
    TabCloseRect( &rc, &cross ) ;

    {   /* the label, clipped before the cross, behind the program icon */
        RECT tr = rc ;
        int   isz = TabIconSize() ;
        HICON ic  = ( g_icons==TAB_ICONS_TERMINAL || !g_icons )
                        ? NULL : TabItemIcon( (int)di->itemID ) ;
        /* a quiet tab draws no cross, so it does not pay for one either:
           on a narrow strip that space is the difference between a name
           and an ellipsis */
        int right = ( selected || hot ) ? cross.left - Scale(6)
                                        : rc.right   - Scale(8) ;
        tr.left  += Scale(10) ;
        /* only where it does not crowd out the name entirely - measured
           against the item, not against 'right', so that every tab in a
           narrow strip makes the same decision and the selected one does
           not end up the only one without a mark */
        if( g_icons && tr.left + isz + Scale(24) < rc.right - Scale(8) ) {
            int iy = (rc.top + rc.bottom - isz)/2 ;
            if( g_icons==TAB_ICONS_TERMINAL ) {
                DrawTerminalMark( di->hDC, tr.left, iy, isz, behind, fg ) ;
                tr.left += isz + Scale(8) ;
            } else if( ic ) {
                DrawIconEx( di->hDC, tr.left, iy, ic, isz, isz,
                            0, NULL, DI_NORMAL ) ;
                tr.left += isz + Scale(8) ;
            }
        }
        tr.right  = right ;
        SetBkMode( di->hDC, TRANSPARENT ) ;
        SetTextColor( di->hDC, fg ) ;
        DrawTextA( di->hDC, text, -1, &tr, DT_SINGLELINE|DT_VCENTER|DT_LEFT|
                                           DT_END_ELLIPSIS|DT_NOPREFIX ) ;
    }
    if( selected || hot ) {
        int d = Scale(2) ;
        COLORREF xfg = fg ;
        HPEN pen ;
        HGDIOBJ old ;
        if( hot && g_hotClose ) {
            /* a soft square under the pointer, so the cross reads as a
               button rather than as decoration */
            RECT hl = cross ;
            HBRUSH hb ;
            InflateRect( &hl, Scale(3), Scale(3) ) ;
            hb = CreateSolidBrush( Blend( selected ? face : band,
                                          RGB(232,17,35), 85 ) ) ;
            FillRect( di->hDC, &hl, hb ) ;
            DeleteObject( hb ) ;
            xfg = RGB(255,255,255) ;
        }
        pen = CreatePen( PS_SOLID, Scale(1), xfg ) ;
        old = SelectObject( di->hDC, pen ) ;
        MoveToEx( di->hDC, cross.left+d,    cross.top+d,     NULL ) ;
        LineTo  ( di->hDC, cross.right-d,   cross.bottom-d ) ;
        MoveToEx( di->hDC, cross.right-d-1, cross.top+d,     NULL ) ;
        LineTo  ( di->hDC, cross.left+d-1,  cross.bottom-d ) ;
        SelectObject( di->hDC, old ) ;
        DeleteObject( pen ) ;
    }
}

/* The control draws a themed frame around every item before it asks us to
   fill the inside, which is what kept the strip looking like a dialog: a
   square, bevelled box round each tab whatever we painted within it. So we
   take its WM_PAINT and draw the whole strip, leaving it to go on holding
   the items, the selection and the hit testing. */
static void PaintTabStrip( HWND hwnd, HDC dc )
{
    RECT rc ;
    int i, n = TabCtrl_GetItemCount( hwnd ) ;
    int cur = TabCtrl_GetCurSel( hwnd ) ;
    HBRUSH band = CreateSolidBrush( GetSysColor(COLOR_BTNFACE) ) ;
    HGDIOBJ oldfont = SelectObject( dc, g_hFont ) ;

    GetClientRect( hwnd, &rc ) ;
    FillRect( dc, &rc, band ) ;
    DeleteObject( band ) ;

    /* the selected card last, so it overlaps its neighbours */
    for( i = 0 ; i <= n ; i++ ) {
        DRAWITEMSTRUCT di ;
        RECT ir ;
        int idx = ( i==n ) ? cur : i ;
        if( idx<0 || idx>=n ) continue ;
        if( i<n && idx==cur ) continue ;
        if( !TabCtrl_GetItemRect( hwnd, idx, &ir ) ) continue ;
        memset( &di, 0, sizeof(di) ) ;
        di.CtlType   = ODT_TAB ;
        di.hDC       = dc ;
        di.hwndItem  = hwnd ;
        di.itemID    = idx ;
        di.itemState = ( idx==cur ) ? ODS_SELECTED : 0 ;
        di.rcItem    = ir ;
        DrawTabItem( &di ) ;
    }
    /* a tab from another window is being held over this strip */
    if( g_hoverPos>=0 ) {
        RECT m = rc ;
        HBRUSH mark = CreateSolidBrush( GetSysColor(COLOR_HIGHLIGHT) ) ;
        RECT ir ;
        m.left = 0 ;        /* asked for, as the strip may be scrolled */
        if( g_hoverPos<n && TabCtrl_GetItemRect( hwnd, g_hoverPos, &ir ) )
            m.left = ir.left ;
        else if( n>0 && TabCtrl_GetItemRect( hwnd, n-1, &ir ) )
            m.left = ir.right ;
        if( m.left < 0 ) m.left = 0 ;
        if( m.left > rc.right - Scale(3) ) m.left = rc.right - Scale(3) ;
        m.right = m.left + Scale(3) ;
        FillRect( dc, &m, mark ) ;
        DeleteObject( mark ) ;
    }
    SelectObject( dc, oldfont ) ;
}

/* move a tab, and its entry, to another position in the strip */
static void MasterMoveTab( int from, int to )
{
    int cur = TabCtrl_GetCurSel( g_hTab ) ;

    if( from<0 || to<0 || from>=g_nTabs || to>=g_nTabs || from==to ) return ;

    /* One neighbour at a time, and only the order: no window is hidden or
       given the focus here, because this runs in the middle of a drag and
       either could take the mouse capture away. */
    while( from != to ) {
        int next = ( from<to ) ? from+1 : from-1 ;
        char a[256] = "", b[256] = "" ;
        TCITEMA ta, tb ;
        TabEntry tmp = g_tabs[from] ;
        g_tabs[from] = g_tabs[next] ;
        g_tabs[next] = tmp ;

        memset( &ta, 0, sizeof(ta) ) ;
        ta.mask = TCIF_TEXT ; ta.pszText = a ; ta.cchTextMax = sizeof(a)-1 ;
        memset( &tb, 0, sizeof(tb) ) ;
        tb.mask = TCIF_TEXT ; tb.pszText = b ; tb.cchTextMax = sizeof(b)-1 ;
        TabCtrl_GetItem( g_hTab, from, &ta ) ;
        TabCtrl_GetItem( g_hTab, next, &tb ) ;
        ta.pszText = a ; tb.pszText = b ;
        TabCtrl_SetItem( g_hTab, from, &tb ) ;
        TabCtrl_SetItem( g_hTab, next, &ta ) ;

        if( cur==from ) cur = next ;
        else if( cur==next ) cur = from ;
        from = next ;
    }
    TabCtrl_SetCurSel( g_hTab, cur ) ;
    if( g_tiled ) MasterLayout() ;      /* the grid follows the order */
    MasterSetTitle( cur ) ;
    InvalidateRect( g_hTab, NULL, FALSE ) ;
}

/* Which place in the strip a dragged tab belongs at. Only x counts, so the
   pointer may wander off the strip, and past either end means that end.
   Every tab is the same width, so a tab that has just moved is under the
   pointer again and does not flip back. */
static int TabDropIndex( HWND hwnd, int x )
{
    int i, n = TabCtrl_GetItemCount( hwnd ) ;
    for( i = 0 ; i < n-1 ; i++ ) {
        RECT ir ;
        if( TabCtrl_GetItemRect( hwnd, i, &ir ) && x < ir.right ) return i ;
    }
    return n-1 ;
}

/* ------------------------------------------------------------------ */
/* Moving a tab to another window                                      */
/*                                                                     */
/* The session is a process of its own and only its window is in here,  */
/* so moving it is a change of parent and the connection never notices. */
/* The order matters. The other host first agrees to have it (RM_ADOPT) */
/* and lists it; then we drop it from our list and tell the other host  */
/* to take the window, with the message a new session announces itself  */
/* with (RM_EMBED). Until the window has left, it would be destroyed    */
/* along with ours, so an emptied host stays until it has - and if it   */
/* never leaves, the tab is put back.                                   */
/* ------------------------------------------------------------------ */
static HWND LaunchAndWaitMaster(void) ;

/* Put a tab whose process already runs into the list, without a window.
   No right to terminate it is asked for: closing a tab that is still on
   its way must not kill the session. */
static int MasterExpectTab( const TabParcel *p, int pos )
{
    TabEntry *e ;
    TCITEMA tce ;
    if( g_nTabs >= MAX_TABS ) return 0 ;
    e = &g_tabs[g_nTabs] ;
    memset( e, 0, sizeof(*e) ) ;
    e->pid     = p->pid ;
    e->hProc   = OpenProcess( PROCESS_QUERY_INFORMATION|SYNCHRONIZE, FALSE,
                              p->pid ) ;
    e->openedTick = GetTickCount() ;
    e->awaited = GetTickCount() ;
    if( !e->awaited ) e->awaited = 1 ;
    strcpy( e->label, p->label ) ;
    strcpy( e->args,  p->args ) ;
    strcpy( e->icon,  p->icon ) ;
    memset( &tce, 0, sizeof(tce) ) ;
    tce.mask    = TCIF_TEXT ;
    tce.pszText = e->label[0] ? e->label : "Session" ;
    TabCtrl_InsertItem( g_hTab, g_nTabs, &tce ) ;
    g_nTabs++ ;
    g_lastSpawnTick = GetTickCount() ;
    if( pos>=0 && pos<g_nTabs-1 ) MasterMoveTab( g_nTabs-1, pos ) ;
    MasterLayout() ;
    return 1 ;
}

/* Where in our strip a tab dropped at this point would go, -1 when the
   point is not on the strip. All of the band counts, the empty part next
   to the tabs too. */
static int MasterDropPos( POINT pt )
{
    RECT rc ;
    int i ;
    if( IsIconic( g_hMaster ) ) return -1 ;
    GetWindowRect( g_hMaster, &rc ) ;
    if( !PtInRect( &rc, pt ) ) return -1 ;
    ScreenToClient( g_hMaster, &pt ) ;
    if( pt.y >= TabStripHeight() ) return -1 ;
    ClientToScreen( g_hMaster, &pt ) ;
    ScreenToClient( g_hTab, &pt ) ;
    for( i = 0 ; i < g_nTabs ; i++ ) {
        RECT ir ;
        if( TabCtrl_GetItemRect( g_hTab, i, &ir ) &&
            pt.x < (ir.left+ir.right)/2 ) return i ;
    }
    return g_nTabs ;
}

/* RM_HOVER. Answers whether the point is somewhere a tab can be dropped. */
static int MasterHover( int over, POINT pt )
{
    int pos = ( over && !g_dragging && g_nTabs<MAX_TABS ) ?
              MasterDropPos( pt ) : -1 ;
    g_hoverTick = GetTickCount() ;
    if( pos != g_hoverPos ) {
        g_hoverPos = pos ;
        InvalidateRect( g_hTab, NULL, FALSE ) ;
    }
    return pos >= 0 ;
}

/* RM_ADOPT: another host wants to give us a tab */
static int MasterAdopt( const COPYDATASTRUCT *cd )
{
    TabParcel p ;
    DWORD pid = 0 ;
    POINT pt ;
    RECT rc ;
    if( cd->cbData != sizeof(p) || !cd->lpData || g_dragging ) return 0 ;
    memcpy( &p, cd->lpData, sizeof(p) ) ;
    p.label[sizeof(p.label)-1] = '\0' ;
    p.args[sizeof(p.args)-1]   = '\0' ;
    p.icon[sizeof(p.icon)-1]   = '\0' ;
    GetWindowThreadProcessId( (HWND)(DWORD_PTR)p.hwnd, &pid ) ;
    if( !pid || pid!=p.pid || !SenderIsOurselves( pid ) ) return 0 ;
    if( MasterTabOfPid( pid ) >= 0 ) return 0 ;
    GetWindowRect( g_hTab, &rc ) ;
    pt.x = p.x ; pt.y = rc.top + 1 ;
    MasterHover( 0, pt ) ;
    return MasterExpectTab( &p, MasterDropPos( pt ) ) ;
}

/* Is this window the host of another PuTTY? */
static int IsTabHost( HWND h )
{
    char cls[160] = "" ;
    size_t n = strlen( TAB_MASTER_CLASS ) ;
    if( !h || h==g_hMaster ) return 0 ;
    GetClassNameA( h, cls, sizeof(cls) ) ;
    return !strncmp( cls, TAB_MASTER_CLASS, n ) &&
           ( cls[n]=='\0' || cls[n]=='.' ) ;
}

static int AskHover( HWND host, int over, POINT pt )
{
    DWORD_PTR r = 0 ;
    if( !SendMessageTimeoutA( host, RM_HOVER, (WPARAM)over,
                              MAKELPARAM( (WORD)(short)pt.x, (WORD)(short)pt.y ),
                              SMTO_ABORTIFHUNG, 300, &r ) ) return 0 ;
    return r != 0 ;
}

/* Find the host whose strip is under the pointer and have it show where
   the tab would go; the one the pointer has left takes its mark away. */
static void DragHover( int dragging, POINT pt )
{
    HWND host = NULL ;
    if( dragging ) {
        host = GetAncestor( WindowFromPoint( pt ), GA_ROOT ) ;
        if( !IsTabHost( host ) || !AskHover( host, 1, pt ) ) host = NULL ;
    }
    if( g_dropHost && g_dropHost!=host ) AskHover( g_dropHost, 0, pt ) ;
    g_dropHost = host ;
}

/* Has the drag left our own strip? Some way above and below it still
   counts as on it, so that an unsteady hand only reorders. */
static int DragOutside( POINT pt )
{
    RECT rc, w ;
    int slack ;
    GetWindowRect( g_hTab, &rc ) ;
    GetWindowRect( g_hMaster, &w ) ;
    slack = rc.bottom - rc.top ;
    return pt.x < w.left || pt.x >= w.right ||
           pt.y < rc.top - slack || pt.y >= rc.bottom + slack ;
}

/* Can this tab go anywhere at all? Not before it has a window, not while
   it has a dialog box open, and one at a time. */
static int TabMayLeave( int index )
{
    return index>=0 && index<g_nTabs && g_tabs[index].hwnd &&
           IsWindow( g_tabs[index].hwnd ) &&
           IsWindowEnabled( g_tabs[index].hwnd ) && !g_leavingTick ;
}

/* A new host for a tab dropped on nothing: the size of this one when it is
   not maximised, with its first tab under the pointer, and all of it on
   the monitor it was dropped on. */
static HWND LaunchHostAt( POINT pt )
{
    char own[sizeof(g_own)], group[sizeof(g_group)], size[sizeof(g_sizeSpec)] ;
    WINDOWPLACEMENT wp ;
    MONITORINFO mi ;
    HWND host ;
    int w = 960, h = 620, x, y ;

    memset( &wp, 0, sizeof(wp) ) ; wp.length = sizeof(wp) ;
    if( GetWindowPlacement( g_hMaster, &wp ) ) {
        w = wp.rcNormalPosition.right  - wp.rcNormalPosition.left ;
        h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top ;
    }
    x = pt.x - Scale(60) ;
    y = pt.y - TabStripHeight()/2 ;
    memset( &mi, 0, sizeof(mi) ) ; mi.cbSize = sizeof(mi) ;
    if( GetMonitorInfoA( MonitorFromPoint( pt, MONITOR_DEFAULTTONEAREST ),
                         &mi ) ) {
        const RECT *wa = &mi.rcWork ;
        if( w > wa->right - wa->left ) w = wa->right - wa->left ;
        if( h > wa->bottom - wa->top ) h = wa->bottom - wa->top ;
        if( x > wa->right - w )  x = wa->right - w ;
        if( y > wa->bottom - h ) y = wa->bottom - h ;
        if( x < wa->left ) x = wa->left ;
        if( y < wa->top )  y = wa->top ;
    }

    /* these three say what LaunchAndWaitMaster() starts; ours come back */
    strcpy( own, g_own ) ; strcpy( group, g_group ) ; strcpy( size, g_sizeSpec ) ;
    g_group[0] = '\0' ;
    snprintf( g_own, sizeof(g_own), "%lx-%lx",
              (unsigned long)GetCurrentProcessId(),
              (unsigned long)GetTickCount() ) ;
    snprintf( g_sizeSpec, sizeof(g_sizeSpec), "%dx%d%+d%+d", w, h, x, y ) ;
    host = LaunchAndWaitMaster() ;
    strcpy( g_own, own ) ; strcpy( g_group, group ) ; strcpy( g_sizeSpec, size ) ;
    return host ;
}

/* Give tab 'index' to another host. When that host does not want it, or
   does not answer, nothing has changed. */
static int MasterGiveTab( int index, HWND host, POINT pt )
{
    TabParcel p ;
    COPYDATASTRUCT cds ;
    DWORD_PTR r = 0 ;
    DWORD hostpid = 0 ;
    TabEntry *e ;

    if( !host || !TabMayLeave( index ) ) return 0 ;
    e = &g_tabs[index] ;
    memset( &p, 0, sizeof(p) ) ;
    p.pid  = e->pid ;
    p.hwnd = (ULONGLONG)(DWORD_PTR)e->hwnd ;
    p.x    = pt.x ;
    strcpy( p.label, e->label ) ;
    strcpy( p.args,  e->args ) ;
    strcpy( p.icon,  e->icon ) ;
    memset( &cds, 0, sizeof(cds) ) ;
    cds.dwData = (ULONG_PTR)RM_ADOPT ;
    cds.cbData = sizeof(p) ;
    cds.lpData = &p ;
    if( !SendMessageTimeoutA( host, WM_COPYDATA,
                              (WPARAM)GetCurrentProcessId(), (LPARAM)&cds,
                              SMTO_ABORTIFHUNG, 2000, &r ) || !r ) return 0 ;

    g_leaving = *e ;
    g_leaving.hProc = NULL ; g_leaving.hIcon = NULL ;   /* closed below */
    g_leavingTick = GetTickCount() ;
    if( !g_leavingTick ) g_leavingTick = 1 ;
    MasterRemoveTab( index ) ;
    ShowWindow( g_leaving.hwnd, SW_HIDE ) ;

    GetWindowThreadProcessId( host, &hostpid ) ;
    AllowSetForegroundWindow( hostpid ) ;
    PostMessageA( host, RM_EMBED, (WPARAM)g_leaving.pid,
                  (LPARAM)g_leaving.hwnd ) ;
    SetTimer( g_hMaster, LEAVE_TIMER, 50, NULL ) ;
    return 1 ;
}

static void MasterCheckLeaving(void)
{
    if( g_leavingTick && IsWindow( g_leaving.hwnd ) &&
        GetAncestor( g_leaving.hwnd, GA_PARENT )==g_hMaster ) {
        TabParcel p ;
        if( GetTickCount()-g_leavingTick <= HANDOVER_MS ) return ;
        /* it was never collected: have it back */
        memset( &p, 0, sizeof(p) ) ;
        p.pid = g_leaving.pid ;
        strcpy( p.label, g_leaving.label ) ;
        strcpy( p.args,  g_leaving.args ) ;
        strcpy( p.icon,  g_leaving.icon ) ;
        if( MasterExpectTab( &p, -1 ) )
            MasterEmbed( g_leaving.pid, g_leaving.hwnd ) ;
    }
    g_leavingTick = 0 ;
    KillTimer( g_hMaster, LEAVE_TIMER ) ;
    if( g_nTabs==0 ) DestroyWindow( g_hMaster ) ;
}

/* The button was let go away from our strip */
static void MasterDropOutside( int index, POINT pt )
{
    HWND host = g_dropHost ;
    g_dropHost = NULL ;
    if( !TabMayLeave( index ) ) {
        if( host ) AskHover( host, 0, pt ) ;
        return ;
    }
    if( !host ) {
        /* the only tab of a window, dropped on nothing, is where it was */
        if( g_nTabs < 2 ) return ;
        host = LaunchHostAt( pt ) ;
    }
    MasterGiveTab( index, host, pt ) ;
}

/* subclass of the tab control: close cross, middle click, and dragging a
   tab along the strip or to another window */
static LRESULT CALLBACK TabSubclassProc( HWND hwnd, UINT message,
                            WPARAM wParam, LPARAM lParam )
{
    if( message==WM_ERASEBKGND ) return 1 ;   /* WM_PAINT covers all of it */
    if( message==WM_PAINT ) {
        PAINTSTRUCT ps ;
        HDC dc = BeginPaint( hwnd, &ps ) ;
        PaintTabStrip( hwnd, dc ) ;
        EndPaint( hwnd, &ps ) ;
        return 0 ;
    }
    if( message==WM_MOUSEMOVE && !(wParam & MK_LBUTTON) ) {
        TC_HITTESTINFO hi ;
        RECT ir, cross ;
        int hit, overx = 0 ;
        TRACKMOUSEEVENT tme ;
        hi.pt.x = (short)LOWORD(lParam) ; hi.pt.y = (short)HIWORD(lParam) ;
        hit = TabCtrl_HitTest( hwnd, &hi ) ;
        if( hit>=0 && TabCtrl_GetItemRect( hwnd, hit, &ir ) ) {
            TabCardRect( &ir, hit==TabCtrl_GetCurSel(hwnd), &ir ) ;
            TabCloseRect( &ir, &cross ) ;
            InflateRect( &cross, Scale(3), Scale(3) ) ;
            overx = PtInRect( &cross, hi.pt ) ? 1 : 0 ;
        }
        if( hit!=g_hotTab || overx!=g_hotClose ) {
            g_hotTab = hit ; g_hotClose = overx ;
            InvalidateRect( hwnd, NULL, FALSE ) ;
        }
        memset( &tme, 0, sizeof(tme) ) ;
        tme.cbSize    = sizeof(tme) ;
        tme.dwFlags   = TME_LEAVE ;
        tme.hwndTrack = hwnd ;
        TrackMouseEvent( &tme ) ;
    }
    if( message==WM_MOUSELEAVE ) {
        if( g_hotTab>=0 || g_hotClose ) {
            g_hotTab = -1 ; g_hotClose = 0 ;
            InvalidateRect( hwnd, NULL, FALSE ) ;
        }
    }
    if( message==WM_LBUTTONDOWN ) {
        TC_HITTESTINFO hi ;
        RECT ir, cross ;
        int hit ;
        g_closeArmed = -1 ;     /* whatever an earlier press left behind */
        hi.pt.x = (short)LOWORD(lParam) ; hi.pt.y = (short)HIWORD(lParam) ;
        hit = TabCtrl_HitTest( hwnd, &hi ) ;
        if( hit>=0 && TabCtrl_GetItemRect( hwnd, hit, &ir ) ) {
            TabCardRect( &ir, hit==TabCtrl_GetCurSel(hwnd), &ir ) ;
            TabCloseRect( &ir, &cross ) ;
            InflateRect( &cross, Scale(3), Scale(3) ) ;
            /* Armed, not fired. Closing on the press meant that a drag
               begun anywhere near the cross - and the cross is a fair
               part of the right hand end of a tab - shut the session
               instead of moving it. Every other tab strip closes on the
               release, and only if the release is on the same cross. */
            if( PtInRect( &cross, hi.pt ) ) {
                g_closeArmed = hit ;
                g_dragFrom   = hit ;
                g_dragging   = 0 ;
                g_dragStart  = hi.pt ;
                /* not handed on to the control: a press on the cross of a
                   tab in the background never selected that tab, and
                   switching sessions on the way to closing one is not
                   what the cross is for */
                return 0 ;
            }
        }
        /* a press anywhere on a tab, cross included, may become a drag */
        g_dragFrom  = hit ;
        g_dragging  = 0 ;
        g_dragStart = hi.pt ;
    }
    if( message==WM_MOUSEMOVE && g_dragFrom>=0 && (wParam & MK_LBUTTON) ) {
        POINT pt ;
        pt.x = (short)LOWORD(lParam) ; pt.y = (short)HIWORD(lParam) ;
        if( !g_dragging &&
            ( abs(pt.x-g_dragStart.x) > GetSystemMetrics(SM_CXDRAG) ||
              abs(pt.y-g_dragStart.y) > GetSystemMetrics(SM_CYDRAG) ) ) {
            int tab = g_dragFrom ;
            /* a press on the cross has not selected the tab */
            if( tab!=TabCtrl_GetCurSel(hwnd) ) MasterActivate( tab ) ;
            SetCapture( hwnd ) ;
            /* set last: losing a capture on the way clears all three */
            g_dragFrom   = tab ;
            g_dragging   = 1 ;
            g_closeArmed = -1 ;      /* this is a drag, not a close */
        }
        if( g_dragging ) {
            /* Along the strip the tab itself moves, so the pointer stays a
               plain arrow. Away from it only the pointer can say that
               letting go would move the tab out. */
            POINT sp = pt ;
            int out, to ;
            ClientToScreen( hwnd, &sp ) ;
            out = DragOutside( sp ) && TabMayLeave( g_dragFrom ) ;
            DragHover( out, sp ) ;
            SetCursor( LoadCursor( NULL, out && ( g_dropHost || g_nTabs>1 ) ?
                                         IDC_SIZEALL : IDC_ARROW ) ) ;
            to = out ? g_dragFrom : TabDropIndex( hwnd, pt.x ) ;
            if( to>=0 && to!=g_dragFrom ) {
                MasterMoveTab( g_dragFrom, to ) ;
                g_dragFrom = to ;
                g_hotTab = to ; g_hotClose = 0 ;
            }
        }
    }
    if( message==WM_LBUTTONUP && (g_dragFrom>=0 || g_closeArmed>=0) ) {
        int drop, wasDragging = g_dragging, from = g_dragFrom ;
        int armed = g_closeArmed ;
        TC_HITTESTINFO hi ;
        hi.pt.x = (short)LOWORD(lParam) ; hi.pt.y = (short)HIWORD(lParam) ;
        drop = TabCtrl_HitTest( hwnd, &hi ) ;
        g_dragFrom = -1 ; g_dragging = 0 ; g_closeArmed = -1 ;
        if( wasDragging ) {
            POINT sp = hi.pt ;
            HWND host ;
            ClientToScreen( hwnd, &sp ) ;
            if( DragOutside( sp ) ) DragHover( TabMayLeave( from ), sp ) ;
            host = g_dropHost ;
            g_dropHost = NULL ;      /* or losing the capture clears it */
            ReleaseCapture() ;       /* already where it was dragged to */
            SetCursor( LoadCursor( NULL, IDC_ARROW ) ) ;
            if( DragOutside( sp ) ) {
                g_dropHost = host ;
                MasterDropOutside( from, sp ) ;
                if( g_nTabs==0 || g_leavingTick ) return 0 ;
            }
            MasterFocusCurrentTab() ;
            return 0 ;
        }
        /* a press on the cross closes only if the release is on it too */
        if( armed>=0 && drop==armed ) {
            RECT ir, cross ;
            if( TabCtrl_GetItemRect( hwnd, armed, &ir ) ) {
                TabCardRect( &ir, armed==TabCtrl_GetCurSel(hwnd), &ir ) ;
                TabCloseRect( &ir, &cross ) ;
                InflateRect( &cross, Scale(3), Scale(3) ) ;
                if( PtInRect( &cross, hi.pt ) ) {
                    MasterCloseTab( armed ) ;
                    return 0 ;
                }
            }
        }
    }
    if( message==WM_CAPTURECHANGED ) {
        if( g_dropHost ) {
            POINT sp = { 0, 0 } ;
            DragHover( 0, sp ) ;
        }
        g_dragFrom = -1 ; g_dragging = 0 ; g_closeArmed = -1 ;
    }
    if( message==WM_MBUTTONUP ) {
        int hit ;
        TC_HITTESTINFO hi ;
        POINT p ;
        p.x = (short)LOWORD(lParam) ; p.y = (short)HIWORD(lParam) ;
        hi.pt = p ;
        hit = TabCtrl_HitTest( hwnd, &hi ) ;
        if( hit >= 0 ) MasterCloseTab( hit ) ;
        return 0 ;
    }
    return CallWindowProcA( g_oldTabProc, hwnd, message, wParam, lParam ) ;
}

/* The "+" only needs to know when the pointer is over it, so that it can
   light up the way the caption buttons do. */
static LRESULT CALLBACK PlusSubclassProc( HWND hwnd, UINT message,
                            WPARAM wParam, LPARAM lParam )
{
    if( message==WM_MOUSEMOVE ) {
        if( !g_hotPlus ) {
            TRACKMOUSEEVENT tme ;
            g_hotPlus = 1 ;
            InvalidateRect( hwnd, NULL, FALSE ) ;
            memset( &tme, 0, sizeof(tme) ) ;
            tme.cbSize    = sizeof(tme) ;
            tme.dwFlags   = TME_LEAVE ;
            tme.hwndTrack = hwnd ;
            TrackMouseEvent( &tme ) ;
        }
    }
    if( message==WM_MOUSELEAVE && g_hotPlus ) {
        g_hotPlus = 0 ;
        InvalidateRect( hwnd, NULL, FALSE ) ;
    }
    return CallWindowProcA( g_oldPlusProc, hwnd, message, wParam, lParam ) ;
}

/* A plus sign of the same weight as the caption glyphs, on the band, with
   a soft square under the pointer. No frame, no 3D edge. */
static void DrawPlusButton( LPDRAWITEMSTRUCT di )
{
    RECT rc = di->rcItem ;
    COLORREF band = GetSysColor( COLOR_BTNFACE ) ;
    int cx = (rc.left + rc.right)/2, cy = (rc.top + rc.bottom)/2 ;
    int s  = Scale(5) ;
    int pressed = ( di->itemState & ODS_SELECTED ) != 0 ;
    HBRUSH br ;
    HPEN pen ;
    HGDIOBJ old ;

    br = CreateSolidBrush(
             ( pressed || g_hotPlus )
             ? Blend( band, GetSysColor(COLOR_WINDOW), pressed ? 100 : 55 )
             : band ) ;
    FillRect( di->hDC, &rc, br ) ;
    DeleteObject( br ) ;

    pen = CreatePen( PS_SOLID, Scale(1), GetSysColor(COLOR_BTNTEXT) ) ;
    old = SelectObject( di->hDC, pen ) ;
    MoveToEx( di->hDC, cx-s, cy, NULL ) ;   LineTo( di->hDC, cx+s+1, cy ) ;
    MoveToEx( di->hDC, cx, cy-s, NULL ) ;   LineTo( di->hDC, cx, cy+s+1 ) ;
    SelectObject( di->hDC, old ) ;
    DeleteObject( pen ) ;
}

/* ------------------------------------------------------------------ */
/* Title bar mode: the caption buttons we have to draw ourselves        */
/* ------------------------------------------------------------------ */
static void CapButtonRects( RECT *mn, RECT *mx, RECT *cl )
{
    RECT rc ;
    int w = CapBtnW() ;
    GetClientRect( g_hMaster, &rc ) ;
    cl->right = rc.right ;   cl->left = cl->right - w ;
    mx->right = cl->left ;   mx->left = mx->right - w ;
    mn->right = mx->left ;   mn->left = mn->right - w ;
    cl->top = mx->top = mn->top = TitleInset() ;
    cl->bottom = mx->bottom = mn->bottom = TabStripHeight() ;
}

static void InvalidateBand( HWND hwnd )
{
    RECT rc ;
    GetClientRect( hwnd, &rc ) ;
    rc.bottom = TabStripHeight() ;
    InvalidateRect( hwnd, &rc, TRUE ) ;
}

/* which: 1 minimise, 2 maximise/restore, 3 close */
static void DrawCapButton( HDC dc, const RECT *r, int which, int hot )
{
    int cx = (r->left + r->right)/2, cy = (r->top + r->bottom)/2 ;
    int s  = Scale(5) ;
    COLORREF fg = GetSysColor( COLOR_BTNTEXT ) ;
    HPEN pen ;
    HGDIOBJ oldpen, oldbr ;

    if( hot ) {
        if( which==3 ) {
            HBRUSH b = CreateSolidBrush( RGB(232,17,35) ) ;
            FillRect( dc, r, b ) ;
            DeleteObject( b ) ;
            fg = RGB(255,255,255) ;
        } else {
            FillRect( dc, r, GetSysColorBrush( COLOR_BTNSHADOW ) ) ;
        }
    }
    pen = CreatePen( PS_SOLID, Scale(1), fg ) ;
    oldpen = SelectObject( dc, pen ) ;
    oldbr  = SelectObject( dc, GetStockObject(NULL_BRUSH) ) ;
    if( which==1 ) {
        MoveToEx( dc, cx-s, cy, NULL ) ;
        LineTo( dc, cx+s+1, cy ) ;
    } else if( which==2 ) {
        if( g_hMaster && IsZoomed(g_hMaster) ) {
            int d = Scale(2) ;
            Rectangle( dc, cx-s, cy-s+d, cx+s-d, cy+s ) ;
            MoveToEx( dc, cx-s+d, cy-s+d, NULL ) ;
            LineTo( dc, cx-s+d, cy-s ) ;
            LineTo( dc, cx+s, cy-s ) ;
            LineTo( dc, cx+s, cy+s-d ) ;
        } else {
            Rectangle( dc, cx-s, cy-s, cx+s, cy+s ) ;
        }
    } else {
        MoveToEx( dc, cx-s, cy-s, NULL ) ;   LineTo( dc, cx+s+1, cy+s+1 ) ;
        MoveToEx( dc, cx+s, cy-s, NULL ) ;   LineTo( dc, cx-s-1, cy+s+1 ) ;
    }
    SelectObject( dc, oldbr ) ;
    SelectObject( dc, oldpen ) ;
    DeleteObject( pen ) ;
}

static void DrawCaptionArea( HDC dc )
{
    RECT mn, mx, cl, tr ;
    char title[256] = "" ;
    int left = Scale(8) ;

    if( !g_titlebar || !g_hMaster ) return ;
    CapButtonRects( &mn, &mx, &cl ) ;
    DrawCapButton( dc, &mn, 1, g_capHot==1 ) ;
    DrawCapButton( dc, &mx, 2, g_capHot==2 ) ;
    DrawCapButton( dc, &cl, 3, g_capHot==3 ) ;

    /* the window title in whatever is left between "+" and the buttons */
    if( g_hPlus ) {
        RECT pr ;
        GetWindowRect( g_hPlus, &pr ) ;
        MapWindowPoints( NULL, g_hMaster, (POINT*)&pr, 2 ) ;
        left = pr.right + Scale(12) ;
    }
    tr.left   = left ;
    tr.right  = mn.left - Scale(12) ;
    tr.top    = TitleInset() ;
    tr.bottom = TabStripHeight() ;
    if( tr.right - tr.left > Scale(60) ) {
        HGDIOBJ of = SelectObject( dc, g_hFont ) ;
        GetWindowTextA( g_hMaster, title, sizeof(title)-1 ) ;
        SetBkMode( dc, TRANSPARENT ) ;
        SetTextColor( dc, GetSysColor(COLOR_BTNTEXT) ) ;
        DrawTextA( dc, title, -1, &tr,
                   DT_SINGLELINE|DT_VCENTER|DT_CENTER|DT_END_ELLIPSIS ) ;
        SelectObject( dc, of ) ;
    }
}

static LRESULT CALLBACK MasterWndProc( HWND hwnd, UINT message,
                            WPARAM wParam, LPARAM lParam )
{
    switch( message ) {
      case WM_CREATE:
        g_hMaster = hwnd ;
        g_dpi = WindowDpi( hwnd ) ;
        MakeStripFont() ;
        g_hTab = CreateWindowExA( 0, WC_TABCONTROLA, "",
                    WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS|TCS_FOCUSONBUTTONDOWN|
                    /* FIXEDWIDTH so that TabCtrl_SetItemSize() actually
                       governs the width: an owner-drawn control cannot
                       measure the labels itself */
                    TCS_OWNERDRAWFIXED|TCS_FIXEDWIDTH,
                    0, 0, 100, 24, hwnd, (HMENU)(INT_PTR)TABS_TAB_ID,
                    ((LPCREATESTRUCTA)lParam)->hInstance, NULL ) ;
        g_oldTabProc = (WNDPROC) SetWindowLongPtr( g_hTab, GWLP_WNDPROC,
                            (LONG_PTR)TabSubclassProc ) ;
        SendMessageA( g_hTab, WM_SETFONT, (WPARAM)g_hFont, TRUE ) ;
        /* owner drawn: a push button's frame is the one thing that makes
           the strip look like a dialog rather than a title bar */
        g_hPlus = CreateWindowExA( 0, "BUTTON", "+",
                      WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS|BS_OWNERDRAW,
                      4, 2, 24, 20, hwnd, (HMENU)(INT_PTR)TABS_PLUS_ID,
                      ((LPCREATESTRUCTA)lParam)->hInstance, NULL ) ;
        SendMessageA( g_hPlus, WM_SETFONT, (WPARAM)g_hFont, TRUE ) ;
        g_oldPlusProc = (WNDPROC) SetWindowLongPtr( g_hPlus, GWLP_WNDPROC,
                            (LONG_PTR)PlusSubclassProc ) ;
        /* start the idle self-destruct delay now rather than at tick 0:
           otherwise the very first poll (800 ms) tears down a master that
           has not yet been handed its first session. */
        g_lastSpawnTick = GetTickCount() ;
        SetTimer( hwnd, 1, POLL_TIMER_MS, NULL ) ;
        return 0 ;

      case WM_SIZE:
        MasterLayout() ;
        return 0 ;

      case 0x02E0: /* WM_DPICHANGED */ {
        /* Moved to a monitor with another scaling, or the scaling of this
           one was changed. Windows proposes a rectangle that keeps the
           window the same apparent size; everything inside is laid out
           again for it. The terminals look after their own fonts. */
        const RECT *r = (const RECT*)lParam ;
        g_dpi = HIWORD(wParam) ;
        if( g_dpi<=0 ) g_dpi = 96 ;
        MakeStripFont() ;
        SetWindowPos( hwnd, NULL, r->left, r->top,
                      r->right - r->left, r->bottom - r->top,
                      SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED ) ;
        MasterLayout() ;
        RedrawWindow( hwnd, NULL, NULL,
                      RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN ) ;
        return 0 ; }

      case WM_GETMINMAXINFO: {
        /* A window whose caption is part of its client area has nothing
           holding its height up, and every pixel dragged off the bottom
           comes out of the terminals. Keep room for the strip and for a
           terminal worth the name. */
        MINMAXINFO *mmi = (MINMAXINFO*)lParam ;
        RECT r ;
        r.left = 0 ; r.top = 0 ;
        r.right  = TERM_MIN_W + Scale(200) ;
        r.bottom = TabStripHeight() + TERM_MIN_H ;
        AdjustWindowRectEx( &r, (DWORD)GetWindowLongPtr(hwnd,GWL_STYLE),
                            FALSE,
                            (DWORD)GetWindowLongPtr(hwnd,GWL_EXSTYLE) ) ;
        mmi->ptMinTrackSize.x = r.right - r.left ;
        mmi->ptMinTrackSize.y = r.bottom - r.top ;
        return 0 ; }

      case WM_NCCALCSIZE:
        if( g_titlebar && wParam ) {
            NCCALCSIZE_PARAMS *p = (NCCALCSIZE_PARAMS*)lParam ;
            LONG top = p->rgrc[0].top ;
            LRESULT r = DefWindowProcA( hwnd, message, wParam, lParam ) ;
            /* keep the side and bottom frame the default handler worked
               out, but hand the caption band to the client area */
            p->rgrc[0].top = top ;
            if( IsZoomed(hwnd) )
                p->rgrc[0].top += FrameMetric(SM_CYSIZEFRAME)
                                + FrameMetric(SM_CXPADDEDBORDER) ;
            return r ;
        }
        break ;

      case WM_NCACTIVATE:
        if( g_titlebar ) {
            InvalidateBand( hwnd ) ;
            /* -1 stops the default handler repainting a caption which is
               not on screen any more */
            return DefWindowProcA( hwnd, message, wParam, -1 ) ;
        }
        break ;

      case WM_NCHITTEST:
        if( g_titlebar ) {
            LRESULT ht = DefWindowProcA( hwnd, message, wParam, lParam ) ;
            POINT pt ;
            RECT mn, mx, cl ;
            /* the frame keeps the edges and corners it reported */
            if( ht!=HTCAPTION && ht!=HTSYSMENU && ht!=HTCLIENT &&
                ht!=HTMINBUTTON && ht!=HTMAXBUTTON && ht!=HTCLOSE )
                return ht ;
            pt.x = (short)LOWORD(lParam) ;
            pt.y = (short)HIWORD(lParam) ;
            ScreenToClient( hwnd, &pt ) ;
            if( pt.y >= TabStripHeight() ) return HTCLIENT ;
            CapButtonRects( &mn, &mx, &cl ) ;
            if( PtInRect(&cl,pt) ) return HTCLOSE ;
            if( PtInRect(&mx,pt) ) return HTMAXBUTTON ;
            if( PtInRect(&mn,pt) ) return HTMINBUTTON ;
            return HTCAPTION ;   /* drag, and double click to maximise */
        }
        break ;

      case WM_NCLBUTTONDOWN:
        if( g_titlebar ) {
            if( wParam==HTCLOSE ) {
                PostMessageA( hwnd, WM_SYSCOMMAND, SC_CLOSE, 0 ) ; return 0 ; }
            if( wParam==HTMINBUTTON ) {
                PostMessageA( hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0 ) ; return 0 ; }
            if( wParam==HTMAXBUTTON ) {
                PostMessageA( hwnd, WM_SYSCOMMAND,
                              IsZoomed(hwnd)?SC_RESTORE:SC_MAXIMIZE, 0 ) ;
                return 0 ; }
        }
        break ;

      case WM_NCMOUSEMOVE:
        if( g_titlebar ) {
            int hot = (wParam==HTMINBUTTON) ? 1 :
                      (wParam==HTMAXBUTTON) ? 2 :
                      (wParam==HTCLOSE)     ? 3 : 0 ;
            if( hot != g_capHot ) { g_capHot = hot ; InvalidateBand( hwnd ) ; }
            if( hot ) {
                TRACKMOUSEEVENT tme ;
                memset( &tme, 0, sizeof(tme) ) ;
                tme.cbSize    = sizeof(tme) ;
                tme.dwFlags   = TME_LEAVE|TME_NONCLIENT ;
                tme.hwndTrack = hwnd ;
                TrackMouseEvent( &tme ) ;
            }
        }
        break ;

      case WM_NCMOUSELEAVE:
        if( g_titlebar && g_capHot ) { g_capHot = 0 ; InvalidateBand( hwnd ) ; }
        break ;

      case WM_SETTEXT:
        {
            LRESULT r = DefWindowProcA( hwnd, message, wParam, lParam ) ;
            if( g_titlebar ) InvalidateBand( hwnd ) ;
            return r ;
        }

      case WM_PAINT:
        if( g_titlebar ) {
            PAINTSTRUCT ps ;
            HDC dc = BeginPaint( hwnd, &ps ) ;
            DrawCaptionArea( dc ) ;
            EndPaint( hwnd, &ps ) ;
            return 0 ;
        }
        break ;

      case WM_ERASEBKGND:
        {
            HDC dc = (HDC)wParam ;
            RECT rc, strip ;
            int h = TabStripHeight() ;
            GetClientRect( hwnd, &rc ) ;
            strip = rc ; strip.bottom = h ;
            FillRect( dc, &strip, GetSysColorBrush(COLOR_BTNFACE) ) ;
            /* The area the terminals occupy. Black while one session fills
               it, so the moment before it has painted itself is not a white
               flash; a grey ground when tiled, which shows through the gaps
               and separates the panes. */
            rc.top = h ;
            FillRect( dc, &rc, g_tiled ? GetSysColorBrush(COLOR_BTNSHADOW)
                                       : (HBRUSH)GetStockObject(BLACK_BRUSH) ) ;
        }
        return TRUE ;

      case WM_DRAWITEM:
        if( ((LPDRAWITEMSTRUCT)lParam)->hwndItem == g_hTab ) {
            DrawTabItem( (LPDRAWITEMSTRUCT)lParam ) ;
            return TRUE ;
        }
        if( ((LPDRAWITEMSTRUCT)lParam)->hwndItem == g_hPlus ) {
            DrawPlusButton( (LPDRAWITEMSTRUCT)lParam ) ;
            return TRUE ;
        }
        break ;

      case WM_TIMER:
        if( wParam==1 ) MasterPoll() ;
        if( wParam==LEAVE_TIMER ) MasterCheckLeaving() ;
        return 0 ;

      case WM_CLOSE:
        if( g_nTabs==0 ) {
            /* a window on its way out would be destroyed with ours */
            if( !g_leavingTick ) DestroyWindow( hwnd ) ;
        } else {
            int i ;
            for( i = 0 ; i < g_nTabs ; i++ ) MasterCloseTab( i ) ;
            /* the real destruction occurs in MasterPoll, when all tabs died */
        }
        return 0 ;

      case WM_DESTROY:
        KillTimer( hwnd, 1 ) ;
        if( g_hFont && g_hFont != (HFONT)GetStockObject(DEFAULT_GUI_FONT) )
            DeleteObject( g_hFont ) ;
        g_hFont = NULL ;
        if( g_tabIcon ) DestroyIcon( g_tabIcon ) ;
        g_tabIcon = NULL ;
        PostQuitMessage( 0 ) ;
        return 0 ;

      case WM_SETFOCUS:
        MasterFocusCurrentTab() ;
        return 0 ;

      case WM_KEYDOWN:
        if( wParam==VK_F4 && (GetKeyState(VK_CONTROL) & 0x8000) ) {
            int cur = TabCtrl_GetCurSel( g_hTab ) ;
            if( cur>=0 ) MasterCloseTab( cur ) ;
            return 0 ;
        }
        break ;

      case WM_NOTIFY:
        {
            LPNMHDR nm = (LPNMHDR)lParam ;
            if( nm->hwndFrom==g_hTab ) {
                switch( nm->code ) {
                  case TCN_SELCHANGE:
                    MasterActivate( TabCtrl_GetCurSel(g_hTab) ) ;
                    return 0 ;
                  case NM_RCLICK:
                    {
                        POINT pt ; GetCursorPos(&pt) ;
                        MasterTabContextMenu(pt) ;
                    }
                    return 0 ;
                  case NM_DBLCLK:
                    {
                        /* double click on empty space: new tab from the
                           current one, if duplicable */
                        int cur = TabCtrl_GetCurSel( g_hTab ) ;
                        TC_HITTESTINFO hi ; POINT p ;
                        GetCursorPos(&p) ; ScreenToClient(g_hTab,&p) ;
                        hi.pt = p ;
                        if( TabCtrl_HitTest(g_hTab,&hi)<0 && cur>=0 &&
                            cur<g_nTabs && g_tabs[cur].args[0] )
                            MasterSpawn( g_tabs[cur].args ) ;
                    }
                    return 0 ;
                }
            }
        }
        break ;

      case WM_COMMAND:
        if( LOWORD(wParam)==TABS_PLUS_ID && HIWORD(wParam)==BN_CLICKED ) {
            ShowPlusMenu() ;
            return 0 ;
        }
        switch( LOWORD(wParam) ) {
          case MTU_NEW_TAB:
            {
                int cur = TabCtrl_GetCurSel( g_hTab ) ;
                if( cur>=0 && cur<g_nTabs && g_tabs[cur].args[0] )
                    MasterSpawn( g_tabs[cur].args ) ;
                else
                    MessageBeep(MB_ICONINFORMATION) ;
            }
            return 0 ;
          case MTU_CLOSE_TAB:
            MasterCloseTab( TabCtrl_GetCurSel(g_hTab) ) ;
            return 0 ;
          case MTU_TILE:
            MasterSetTiled( !g_tiled ) ;
            return 0 ;
          case MTU_CLOSE_ALL:
            {
                int i ;
                for( i = 0 ; i < g_nTabs ; i++ ) MasterCloseTab(i) ;
            }
            return 0 ;
        }
        break ;

      case WM_COPYDATA:
        if( ((COPYDATASTRUCT*)lParam)->dwData == (ULONG_PTR)RM_NEW_TAB ) {
            /* wParam carries the sender pid for this private protocol */
            if( !SenderIsOurselves( (DWORD)wParam ) ) return FALSE ;
            {
            char *args = (char*)malloc( ((COPYDATASTRUCT*)lParam)->cbData + 1 ) ;
            if( args ) {
                memcpy( args, ((COPYDATASTRUCT*)lParam)->lpData,
                        ((COPYDATASTRUCT*)lParam)->cbData ) ;
                args[((COPYDATASTRUCT*)lParam)->cbData] = '\0' ;
                MasterSpawn( args ) ;
                free(args) ;
            }
            }
            return TRUE ;
        }
        if( ((COPYDATASTRUCT*)lParam)->dwData == (ULONG_PTR)RM_ADOPT ) {
            if( !SenderIsOurselves( (DWORD)wParam ) ) return FALSE ;
            return MasterAdopt( (COPYDATASTRUCT*)lParam ) ;
        }
        if( ((COPYDATASTRUCT*)lParam)->dwData == (ULONG_PTR)RM_ICON ) {
            COPYDATASTRUCT *cd = (COPYDATASTRUCT*)lParam ;
            int idx ;
            if( !SenderIsOurselves( (DWORD)wParam ) ) return FALSE ;
            idx = MasterTabOfPid( (DWORD)wParam ) ;
            if( idx>=0 ) {
                TabEntry *e = &g_tabs[idx] ;
                DWORD n = cd->cbData ;
                if( n > sizeof(e->icon)-1 ) n = sizeof(e->icon)-1 ;
                memcpy( e->icon, cd->lpData, n ) ;
                e->icon[n] = 0 ;
                if( e->hIcon ) DestroyIcon( e->hIcon ) ;
                e->hIcon   = NULL ;
                e->hIconSz = 0 ;     /* reload at the next paint */
                if( g_hTab ) InvalidateRect( g_hTab, NULL, TRUE ) ;
            }
            return TRUE ;
        }
        break ;

      default:
        if( message==RM_EMBED ) {
            if( SenderIsOurselves( (DWORD)wParam ) )
                MasterEmbed( (DWORD)wParam, (HWND)lParam ) ;
            return 0 ;
        }
        if( message==RM_HOVER ) {
            POINT pt ;
            pt.x = (short)LOWORD(lParam) ; pt.y = (short)HIWORD(lParam) ;
            return MasterHover( wParam!=0, pt ) ;
        }
        if( message==RM_SWITCH ) {
            MasterSwitch( (DWORD)wParam, (LONG)lParam ) ;
            return 0 ;
        }
        break ;
    }
    return DefWindowProcA( hwnd, message, wParam, lParam ) ;
}

/* Send "please spawn that command line in a new tab" to the master.
   Handles of shared memory arguments are duplicated into the master. */
static int SendArgsToMaster( HWND master, const char *args )
{
    char *payload ;
    COPYDATASTRUCT cds ;
    LRESULT res ;

    if( !master || !args ) return 0 ;

    payload = DupHandlesInto( args, master ) ;
    if( !payload ) {
        payload = (char*)malloc(strlen(args)+1) ;
        if( !payload ) return 0 ;
        strcpy( payload, args ) ;
    }
    memset(&cds,0,sizeof(cds)) ;
    cds.dwData = (ULONG_PTR)RM_NEW_TAB ;
    cds.cbData = (DWORD)(strlen(payload)+1) ;
    cds.lpData = payload ;
    res = SendMessageA( master, WM_COPYDATA,
                        (WPARAM)GetCurrentProcessId(), (LPARAM)&cds ) ;
    free(payload) ;
    return res!=0 ;
}

static HWND FindTabMaster(void)
{
    return FindWindowA( MasterClassName(), NULL ) ;
}

/* Start the tab host and wait for its window to exist.

   A script that opens several saved sessions at once starts several
   copies of us at the same moment, and without a lock each of them
   would find no host, each start one, and the sessions would scatter
   over as many windows as there were races. The mutex makes the
   decision one at a time: the winner creates the host and only lets go
   once its window answers FindTabMaster(), so everyone behind it takes
   the fast path and joins the host that now exists. */
static HWND LaunchAndWaitMaster(void)
{
    char exe[MAX_PATH+10] = "" ;
    char cmd[512] ;
    STARTUPINFOA si ;
    PROCESS_INFORMATION pi ;
    HANDLE lock ;
    HWND master = NULL ;
    int i ;

    {   /* one lock per group, so groups do not wait on each other */
        char lockname[128] ;
        snprintf( lockname, sizeof(lockname), "KiTTY.Tab.MasterLaunch.%s",
                  g_own[0] ? g_own : g_group[0] ? g_group : "-" ) ;
        lock = CreateMutexA( NULL, FALSE, lockname ) ;
    }
    if( lock ) WaitForSingleObject( lock, 15000 ) ;

    /* look again: somebody ahead of us in the queue may have made one */
    master = FindTabMaster() ;

    if( !master ) {
        GetModuleFileNameA( NULL, exe, sizeof(exe)-1 ) ;
        snprintf( cmd, sizeof(cmd), "\"%s\" -tabmaster", exe ) ;
        if( g_group[0] ) {
            char t[96] ;
            snprintf( t, sizeof(t), " -tabgroup %s", g_group ) ;
            strncat( cmd, t, sizeof(cmd)-strlen(cmd)-1 ) ;
        }
        if( g_own[0] ) {
            char t[48] ;
            snprintf( t, sizeof(t), " -tabown %s", g_own ) ;
            strncat( cmd, t, sizeof(cmd)-strlen(cmd)-1 ) ;
        }
        /* the window is the new process's to make, so the size goes with it */
        if( g_sizeSpec[0] ) {
            char t[96] ;
            snprintf( t, sizeof(t), " -tabsize %s", g_sizeSpec ) ;
            strncat( cmd, t, sizeof(cmd)-strlen(cmd)-1 ) ;
        }
        memset(&si,0,sizeof(si)) ; si.cb = sizeof(si) ;
        memset(&pi,0,sizeof(pi)) ;
        if( CreateProcessA( NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                            &si, &pi ) ) {
            CloseHandle(pi.hProcess) ;
            CloseHandle(pi.hThread) ;
            for( i = 0 ; i < 100 && !master ; i++ ) {
                master = FindTabMaster() ;
                if( !master ) Sleep(50) ;
            }
        }
    }

    if( lock ) { ReleaseMutex( lock ) ; CloseHandle( lock ) ; }
    return master ;
}

/* The host a newly launched session goes to. With TabSupport=yes and no
   -tabgroup that is always a new one, so only the "+" button and the menus
   of a window add tabs to it. The id has to stay unique for as long as the
   host lives, which is longer than this process: hence the time as well. */
static HWND HostForLaunch(void)
{
    HWND master ;
    if( TabsPolicy()==TABS_POLICY_ALL && !g_group[0] ) {
        snprintf( g_own, sizeof(g_own), "%lx-%lx",
                  (unsigned long)GetCurrentProcessId(),
                  (unsigned long)GetTickCount() ) ;
        return LaunchAndWaitMaster() ;
    }
    master = FindTabMaster() ;
    return master ? master : LaunchAndWaitMaster() ;
}

int TabMasterWinMain( HINSTANCE inst, int show )
{
    WNDCLASSA wc ;
    MSG msg ;

    CoInitialize(NULL) ;

    g_icons = TabsIcons() ;     /* the window class wants it already */

    memset(&wc,0,sizeof(wc)) ;
    wc.style         = CS_HREDRAW|CS_VREDRAW ;
    wc.lpfnWndProc   = MasterWndProc ;
    wc.hInstance     = inst ;
    wc.hCursor       = LoadCursor(NULL,IDC_ARROW) ;
    wc.hIcon         = LoadIconA( inst, MAKEINTRESOURCEA(TabIconRes()) ) ;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE+1) ;
    wc.lpszClassName = MasterClassName() ;
    RegisterClassA( &wc ) ;

    /* both are wanted before the window exists: WM_NCCALCSIZE arrives
       during CreateWindow, and the first layout should already be a grid */
    g_titlebar = TabsTitleBar() ;
    g_tiled    = TabsStartTiled() ;

    {
        int w = 960, h = 620, x = CW_USEDEFAULT, y = CW_USEDEFAULT, maxed = 0 ;
        TabsWindowSize( &w, &h, &x, &y, &maxed ) ;
        g_hMaster = CreateWindowExA( 0, MasterClassName(), appname,
                    WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN, x, y, w, h,
                    NULL, NULL, inst, NULL ) ;
        if( !g_hMaster ) return 1 ;
        if( g_titlebar )
            SetWindowPos( g_hMaster, NULL, 0,0,0,0,
                          SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER ) ;
        if( maxed ) show = SW_SHOWMAXIMIZED ;
        ShowWindow( g_hMaster, show==SW_HIDE?SW_SHOWNORMAL:show ) ;
    }
    UpdateWindow( g_hMaster ) ;

    while( GetMessageA(&msg,NULL,0,0) ) {
        TranslateMessage( &msg ) ;
        DispatchMessageA( &msg ) ;
    }
    CoUninitialize() ;
    return (int)msg.wParam ;
}

/* ------------------------------------------------------------------ */
/* Startup forwarding (normal process -> tab master)                   */
/* ------------------------------------------------------------------ */
/* Build "-tabname \"<session>\" <args>" when the configuration came from a
   saved session, so the tab is labelled with that name instead of whatever
   title the terminal ends up with. NULL when there is no name to add. */
static char *PrefixTabName( const char *args, Conf *conf )
{
    const char *name ;
    char *out ;
    size_t n ;

    if( conf==NULL ) return NULL ;
    name = conf_get_str( (Conf*)conf, CONF_sessionname ) ;
    if( name==NULL || !*name ) return NULL ;
    if( strchr( name, '"' ) ) return NULL ;   /* keep the quoting simple */
    n = strlen(name) + (args?strlen(args):0) + 32 ;
    out = (char*) malloc( n ) ;
    if( !out ) return NULL ;
    snprintf( out, n, "-tabname \"%s\" %s", name, args?args:"" ) ;
    return out ;
}

int TabsForwardToMasterIfRequired( const char *cmdline, Conf *conf )
{
    HWND master ;

    if( g_tabsMode != TABS_MODE_NONE ) return 0 ;
    if( !TabsEnabled() ) return 0 ;
    if( cmdline==NULL || !*cmdline ) return 0 ;
    /* only when the command line opens a session right away */
    if( !conf_launchable((Conf*)conf) ) return 0 ;

    master = HostForLaunch() ;
    if( !master ) return 0 ;   /* can't do: start normally */

    {
        char *named = PrefixTabName( cmdline, conf ) ;
        int r = SendArgsToMaster( master, named ? named : cmdline ) ;
        free( named ) ;
        return r ;
    }
}

int TabsForwardConfAsSession( Conf *conf )
{
    HWND master ;
    strbuf *serbuf ;
    SECURITY_ATTRIBUTES sa ;
    HANDLE filemap = NULL ;
    void *p ;
    char args[128] ;
    int res ;

    if( g_tabsMode != TABS_MODE_NONE ) return 0 ;
    /* The configuration box is exactly the case TabSupport=cmdline keeps
       out of the tab host. */
    if( TabsPolicy() == TABS_POLICY_OFF ||
        TabsPolicy() == TABS_POLICY_CMDLINE ) return 0 ;
    if( getenv("KITTY_TABS_DEBUG") ) {
        FILE * fp = fopen( "kitty_tabs.log", "a" ) ;
        if( fp ){ fprintf(fp,"[proc %lu] GUI forward try: launchable=%d\n",
                  (unsigned long)GetCurrentProcessId(), conf_launchable((Conf*)conf) ); fclose(fp);} }
    if( conf==NULL || !conf_launchable((Conf*)conf) ) return 0 ;

    /* serialise the live configuration into an inheritable shared block,
       exactly like "Duplicate Session" does between two PuTTY processes */
    serbuf = strbuf_new() ;
    conf_serialise( BinarySink_UPCAST(serbuf), (Conf*)conf ) ;
    sa.nLength = sizeof(sa) ;
    sa.lpSecurityDescriptor = NULL ;
    sa.bInheritHandle = true ;
    filemap = CreateFileMapping( INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE,
                                 0, serbuf->len, NULL ) ;
    p = NULL ;
    if( filemap && filemap!=INVALID_HANDLE_VALUE )
        p = MapViewOfFile( filemap, FILE_MAP_WRITE, 0, 0, serbuf->len ) ;
    if( !p ) {
        /* handing the master an unusable handle would only make it pop up
           its configuration box: open a normal window instead */
        if( filemap && filemap!=INVALID_HANDLE_VALUE ) CloseHandle( filemap ) ;
        strbuf_free( serbuf ) ;
        return 0 ;
    }
    memcpy( p, serbuf->s, serbuf->len ) ;
    UnmapViewOfFile( p ) ;
    sprintf( args, "&%p:%u", filemap, (unsigned)serbuf->len ) ;
    strbuf_free( serbuf ) ;

    master = HostForLaunch() ;
    if( !master ) {
        if( filemap && filemap!=INVALID_HANDLE_VALUE ) CloseHandle(filemap) ;
        return 0 ;
    }

    {
        char *named = PrefixTabName( args, conf ) ;
        res = SendArgsToMaster( master, named ? named : args ) ;
        free( named ) ;
    }
    if( filemap && filemap!=INVALID_HANDLE_VALUE ) CloseHandle( filemap ) ;
    return res ;
}

/* Inside a tab the master owns the frame. PuTTY puts the caption and the
   sizing border back on its own (clear_full_screen() runs on every
   WM_SIZE, and Change Settings re-derives the style), which drew a title
   bar inside the tab and made the last embedded session look like the
   only active one. Every style change of the terminal window goes through
   this mask. */
LONG TabsMaskChildStyle( LONG style )
{
    if( !TabsChildMode() ) return style ;
    return style & ~( WS_CAPTION|WS_BORDER|WS_DLGFRAME|WS_THICKFRAME|
                      WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_POPUP ) ;
}

void TabsFixupChildConf( Conf *conf )
{
    if( !TabsChildMode() || conf==NULL ) return ;
    /* options which do not behave inside a tab are forced off */
    conf_set_bool( (Conf*)conf, CONF_alwaysontop, false ) ;
    conf_set_bool( (Conf*)conf, CONF_fullscreenonaltenter, false ) ;
    /* the master sizes the tab: the terminal must adapt its rows/columns
       instead of changing the font or pushing its own size back */
    conf_set_int ( (Conf*)conf, CONF_resize_action, RESIZE_TERM ) ;
}

/* ------------------------------------------------------------------ */
/* Child side: embed my terminal window into the master                */
/* ------------------------------------------------------------------ */
/* The host we are in. It changes when our tab is dragged to another window,
   and the parent of the terminal always says which it is by now. */
static HWND ChildMaster(void)
{
    char cls[160] = "" ;
    HWND parent = g_selfHwnd ? GetAncestor( g_selfHwnd, GA_PARENT ) : NULL ;
    if( parent ) {
        GetClassNameA( parent, cls, sizeof(cls) ) ;
        if( !strncmp( cls, TAB_MASTER_CLASS, strlen(TAB_MASTER_CLASS) ) )
            g_masterHwnd = parent ;
    }
    return ( g_masterHwnd && IsWindow(g_masterHwnd) ) ? g_masterHwnd : NULL ;
}

void TabsEmbedMyself( HWND self )
{
    LONG_PTR style ;

    g_selfHwnd = self ;

    if( g_masterHwnd==NULL || !IsWindow(g_masterHwnd) ) {
        /* no master: behave as a classic window */
        ShowWindow( self, SW_SHOWNORMAL ) ;
        SetForegroundWindow( self ) ;
        g_tabsMode = TABS_MODE_NONE ;
        return ;
    }

    ShowWindow( self, SW_HIDE ) ;

    /* WS_CHILD is set here, before the master calls SetParent, because the
       input queue attachment depends on the window already being a child
       window at reparent time (see MasterEmbed). */
    style = GetWindowLongPtr( self, GWL_STYLE ) ;
    style &= ~( WS_CAPTION|WS_THICKFRAME|WS_SYSMENU|WS_MINIMIZEBOX |
                WS_MAXIMIZEBOX|WS_POPUP ) ;
    style |= WS_CHILD ;
    SetWindowLongPtr( self, GWL_STYLE, style ) ;
    style = GetWindowLongPtr( self, GWL_EXSTYLE ) ;
    style &= ~( WS_EX_TOPMOST|WS_EX_WINDOWEDGE|WS_EX_DLGMODALFRAME|WS_EX_APPWINDOW ) ;
    SetWindowLongPtr( self, GWL_EXSTYLE, style ) ;
    SetWindowPos( self, NULL, 0, 0, 0, 0,
                  SWP_FRAMECHANGED|SWP_NOZORDER|SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE ) ;

    PostMessageA( g_masterHwnd, RM_EMBED,
                  (WPARAM)GetCurrentProcessId(), (LPARAM)self ) ;
}

/* Child side: tell the host which icon this session ended up with, so the
   tab label can carry it. Called from SetNewIcon(), which is where KiTTY
   settles the question - at start up and again whenever the icon is
   cycled - so the tab follows a change without knowing how it was made.
   Sent as text: "#<resource>" for one of the icons in the executable, the
   path of the .ico file otherwise. */
void TabsPublishIcon( const char *iconfile )
{
    char payload[MAX_PATH+8] ;
    COPYDATASTRUCT cds ;
    DWORD_PTR result = 0 ;

    if( !TabsChildMode() ) return ;
    if( !ChildMaster() ) return ;

    if( iconfile && iconfile[0] && strlen(iconfile) < MAX_PATH &&
        GetFileAttributesA(iconfile) != INVALID_FILE_ATTRIBUTES ) {
        strcpy( payload, iconfile ) ;
    } else {
        sprintf( payload, "#%d", TAB_ICON_RES ) ;
    }

    memset( &cds, 0, sizeof(cds) ) ;
    cds.dwData = (ULONG_PTR)RM_ICON ;
    cds.cbData = (DWORD)(strlen(payload)+1) ;
    cds.lpData = payload ;
    /* bounded: this runs on the terminal's own message loop, and a tab
       without its icon is worth far less than a terminal that stalls */
    SendMessageTimeoutA( g_masterHwnd, WM_COPYDATA,
                         (WPARAM)GetCurrentProcessId(), (LPARAM)&cds,
                         SMTO_ABORTIFHUNG, 1000, &result ) ;
}

/* Ask the master to spawn a new tab with these arguments (used for
   Duplicate Session from within an embedded window). Returns 1 on success. */
int TabsRequestNewTab( const char *args, Conf *conf )
{
    HWND master = NULL ;
    char *named ;
    char *payload ;
    COPYDATASTRUCT cds ;
    LRESULT res ;

    master = ChildMaster() ;
    if( !master ) master = FindTabMaster() ;
    if( !master ) return 0 ;

    named = PrefixTabName( args, conf ) ;
    if( named ) args = named ;

    payload = DupHandlesInto( args, master ) ;
    if( !payload ) {
        payload = (char*)malloc(strlen(args)+1) ;
        if( !payload ) { free(named) ; return 0 ; }
        strcpy( payload, args ) ;
    }
    if( getenv("KITTY_TABS_DEBUG") ) {
        FILE * fp = fopen( "kitty_tabs.log", "a" ) ;
        if( fp ){ fprintf(fp,"[child %lu] request new tab: %s\n",
                  (unsigned long)GetCurrentProcessId(), payload ); fclose(fp);} }
    memset(&cds,0,sizeof(cds)) ;
    cds.dwData = (ULONG_PTR)RM_NEW_TAB ;
    cds.cbData     = (DWORD)(strlen(payload)+1) ;
    cds.lpData     = payload ;
    res = SendMessageA( master, WM_COPYDATA,
                        (WPARAM)GetCurrentProcessId(), (LPARAM)&cds ) ;
    free(payload) ;
    free(named) ;
    return res!=0 ;
}

/* window.c keeps term->has_focus honest by polling GetForegroundWindow()
   whenever the message queue goes idle, because the focus messages alone
   proved unreliable. An embedded terminal is a WS_CHILD though, so the
   foreground window is always the tab host and never the terminal: the poll
   would pin every pane to "unfocused", which is drawn as a hollow cursor
   that does not blink. Ask the right question instead - is our host in
   front, and do we hold the focus inside it. GetFocus() can answer across
   the process boundary because SetParent attached our input queue to the
   host's. */
int TabsTerminalHasFocus( HWND self )
{
    if( !TabsChildMode() ) return GetForegroundWindow()==self ;
    if( GetForegroundWindow() != GetAncestor( self, GA_ROOT ) ) return 0 ;
    return GetFocus()==self ;
}

/* Called by an embedded terminal when it takes the keyboard focus, so that
   clicking a pane selects its tab instead of only the strip doing so. */
void TabsSelectMyTab(void)
{
    HWND master = NULL ;
    if( !TabsChildMode() ) return ;
    master = ChildMaster() ;
    if( !master ) master = FindTabMaster() ;
    if( master )
        PostMessageA( master, RM_SWITCH, (WPARAM)GetCurrentProcessId(),
                      (LPARAM)(LONG)TABS_SWITCH_SELF ) ;
}

/* Ctrl+F4 inside a tab: close the tab this session is in, which is the
   same request the cross on its label makes. The host still asks before
   it closes a live session, exactly as the cross does. */
void TabsCloseMyTab(void)
{
    TabsSendSwitch( TABS_SWITCH_CLOSE ) ;
}

void TabsSendSwitch( int delta )
{
    HWND master = NULL ;
    if( !TabsChildMode() ) return ;
    master = ChildMaster() ;
    if( !master ) master = FindTabMaster() ;
    if( master )
        PostMessageA( master, RM_SWITCH,
                      (WPARAM)GetCurrentProcessId(), (LPARAM)(LONG)delta ) ;
}

/* Is this command line word one of our own switches? 0 when it is not,
   1 when it stands alone, 2 when the word after it is its value. For the
   code that walks the argument list, which sees the command line as the
   process was given it rather than the copy TabsParseCmdline() blanked. */
int TabsOwnSwitch( const char *arg )
{
    if( arg==NULL ) return 0 ;
    if( !strcmp( arg, "-tabmaster" ) ) return 1 ;
    if( !strcmp( arg, "-kittyembed" ) || !strcmp( arg, "-tabgroup" ) ||
        !strcmp( arg, "-tabsize" )    || !strcmp( arg, "-tabname" ) ||
        !strcmp( arg, "-tabown" ) ) return 2 ;
    return 0 ;
}
