/*
 * extras.c -- see extras.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "putty.h"
#include <windows.h>
#include <wincrypt.h>
#include <psapi.h>
#include <dbghelp.h>

#include "extras.h"

/* ------------------------------------------------------------------ */
/* putty.ini                                                           */
/* ------------------------------------------------------------------ */

static const char *IniPath(void)
{
    static char path[MAX_PATH + 16] = "";
    static int looked = 0;
    char *b;

    if (looked)
        return path[0] ? path : NULL;
    looked = 1;
    if (!GetModuleFileNameA(NULL, path, MAX_PATH)) {
        path[0] = '\0';
        return NULL;
    }
    b = strrchr(path, '\\');
    if (!b) {
        path[0] = '\0';
        return NULL;
    }
    strcpy(b + 1, "putty.ini");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES)
        path[0] = '\0';
    return path[0] ? path : NULL;
}

/* The profile functions look no further than the first section of a given
 * name. A file put together by hand, or handed down from KiTTY, can well have
 * [KiTTY] twice, so look through the whole of it for what they missed. */
static void ScanIni(const char *ini, const char *name, char *value)
{
    char line[1024];
    bool ours = false;
    FILE *fp = fopen(ini, "r");

    if (!fp)
        return;
    while (!value[0] && fgets(line, sizeof(line), fp)) {
        char *p = line + strspn(line, " \t"), *eq;
        size_t len;
        if (*p == '[') {
            ours = !strnicmp(p, "[KiTTY]", 7) || !strnicmp(p, "[PuTTY]", 7);
            continue;
        }
        if (!ours || *p == ';' || !(eq = strchr(p, '=')))
            continue;
        len = eq - p;
        while (len > 0 && (p[len-1] == ' ' || p[len-1] == '\t'))
            len--;
        if (len != strlen(name) || strnicmp(p, name, len))
            continue;
        eq += 1 + strspn(eq + 1, " \t");
        len = strcspn(eq, "\r\n");
        while (len > 0 && (eq[len-1] == ' ' || eq[len-1] == '\t'))
            len--;
        if (len > 255)
            len = 255;
        memcpy(value, eq, len);
        value[len] = '\0';
    }
    fclose(fp);
}

int ReadParameter(const char *section, const char *name, char *value)
{
    const char *ini = IniPath();
    const char *other = NULL;

    value[0] = '\0';
    if (!ini)
        return 0;
    GetPrivateProfileStringA(section, name, "", value, 256, ini);
    if (!value[0]) {
        if (!stricmp(section, "KiTTY"))
            other = "PuTTY";
        else if (!stricmp(section, "PuTTY"))
            other = "KiTTY";
        if (other)
            GetPrivateProfileStringA(other, name, "", value, 256, ini);
        if (other && !value[0])
            ScanIni(ini, name, value);
    }
    return value[0] != '\0';
}

int config_session_lines(void)
{
    static int lines = 0;
    char buf[256];
    RECT work;

    if (lines)
        return lines;
    lines = CONFIG_LINES_STD;
    if (ReadParameter("ConfigBox", "height", buf) && atoi(buf) > lines)
        lines = atoi(buf);

    /* No taller than the screen. A list line is 8 dialog units, about 13
     * pixels at 96 dpi, and the box without the extra lines about 450. */
    if (lines > CONFIG_LINES_STD &&
        SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0)) {
        HDC dc = GetDC(NULL);
        int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSY) : 96;
        int room = MulDiv(work.bottom - work.top, 96, dpi) - 450;
        int most = CONFIG_LINES_STD + (room > 0 ? room / 13 : 0);
        if (dc)
            ReleaseDC(NULL, dc);
        if (lines > most)
            lines = most;
    }
    return lines;
}

/* ------------------------------------------------------------------ */
/* A stored password                                                   */
/* ------------------------------------------------------------------ */

/* What a protected password starts with, so that anything else found in
   that place - a value written by another program, say - is left alone
   instead of being fed to the decryption. */
#define PW_TAG "dpapi:"

char *password_protect(const char *plain)
{
    DATA_BLOB in, out;
    char *hex;
    DWORD i;

    if (!plain || !*plain)
        return NULL;
    in.pbData = (BYTE *)plain;
    in.cbData = (DWORD)strlen(plain);
    out.pbData = NULL;
    out.cbData = 0;
    if (!CryptProtectData(&in, L"PuTTY session password", NULL, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &out))
        return NULL;
    hex = snewn(strlen(PW_TAG) + out.cbData * 2 + 1, char);
    strcpy(hex, PW_TAG);
    for (i = 0; i < out.cbData; i++)
        sprintf(hex + strlen(PW_TAG) + i * 2, "%02x", out.pbData[i]);
    LocalFree(out.pbData);
    return hex;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

char *password_unprotect(const char *stored)
{
    DATA_BLOB in, out;
    size_t n, i;
    BYTE *raw;
    char *plain;

    if (!stored || strncmp(stored, PW_TAG, strlen(PW_TAG)))
        return dupstr("");
    stored += strlen(PW_TAG);
    n = strlen(stored);
    if (n == 0 || (n & 1))
        return dupstr("");
    raw = snewn(n / 2, BYTE);
    for (i = 0; i < n / 2; i++) {
        int hi = hexval(stored[i * 2]), lo = hexval(stored[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            sfree(raw);
            return dupstr("");
        }
        raw[i] = (BYTE)(hi * 16 + lo);
    }
    in.pbData = raw;
    in.cbData = (DWORD)(n / 2);
    out.pbData = NULL;
    out.cbData = 0;
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        sfree(raw);
        return dupstr("");
    }
    sfree(raw);
    plain = snewn(out.cbData + 1, char);
    memcpy(plain, out.pbData, out.cbData);
    plain[out.cbData] = '\0';
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

/* ------------------------------------------------------------------ */
/* Crash report                                                        */
/*                                                                     */
/* A fault in a tab session has been reported that could not be caught */
/* in the act, so the program writes down what happened to it. The     */
/* handler runs in a process that is already broken: it allocates      */
/* nothing, every buffer it uses is on the stack, and the only library */
/* calls are string formatting ones that take no locks.                */
/*                                                                     */
/* It leaves two files in a "crash" folder beside the executable, or   */
/* in %LOCALAPPDATA%\PuTTY\crash when that folder cannot be written:   */
/* a one page text report, and a minidump for a debugger. The report   */
/* names the faulting address as module+offset and lists what is left  */
/* on the stack, which is enough to point at the code that failed.     */
/* ------------------------------------------------------------------ */

typedef BOOL (WINAPI *MINIDUMPWRITEDUMP)( HANDLE, DWORD, HANDLE, ULONG,
                                          PVOID, PVOID, PVOID ) ;

static void CrashPut( HANDLE f, const char *s )
{
    DWORD done ;
    if( f!=INVALID_HANDLE_VALUE && s )
        WriteFile( f, s, (DWORD)strlen(s), &done, NULL ) ;
}

static void CrashPutHex( HANDLE f, DWORD64 v, int digits )
{
    char buf[24] ;
    int i ;
    buf[0] = '0' ; buf[1] = 'x' ;
    for( i = 0 ; i < digits ; i++ )
        buf[2+i] = "0123456789ABCDEF"[ (v >> (4*(digits-1-i))) & 0xF ] ;
    buf[2+digits] = 0 ;
    CrashPut( f, buf ) ;
}

static void CrashPutDec( HANDLE f, DWORD v )
{
    char buf[16] ;
    int n = 0 ;
    if( v==0 ) { CrashPut( f, "0" ) ; return ; }
    while( v && n < 15 ) { buf[n++] = (char)('0' + v%10) ; v /= 10 ; }
    buf[n] = 0 ;
    while( n-- > 0 ) { char c[2] ; c[0] = buf[n] ; c[1] = 0 ; CrashPut( f, c ) ; }
}

/* the module an address belongs to, and how far into it; 0 when none */
static int CrashModule( DWORD64 addr, char *name, int namelen, DWORD64 *offset )
{
    HMODULE mods[256] ;
    DWORD needed = 0 ;
    unsigned i ;
    HANDLE me = GetCurrentProcess() ;
    if( !EnumProcessModules( me, mods, sizeof(mods), &needed ) ) return 0 ;
    if( needed > sizeof(mods) ) needed = sizeof(mods) ;
    for( i = 0 ; i < needed/sizeof(HMODULE) ; i++ ) {
        MODULEINFO mi ;
        if( !GetModuleInformation( me, mods[i], &mi, sizeof(mi) ) ) continue ;
        if( addr >= (DWORD64)(DWORD_PTR)mi.lpBaseOfDll &&
            addr <  (DWORD64)(DWORD_PTR)mi.lpBaseOfDll + mi.SizeOfImage ) {
            char path[MAX_PATH] = "" ;
            char *b ;
            GetModuleFileNameA( mods[i], path, sizeof(path)-1 ) ;
            b = strrchr( path, '\\' ) ;
            strncpy( name, b ? b+1 : path, namelen-1 ) ;
            name[namelen-1] = 0 ;
            *offset = addr - (DWORD64)(DWORD_PTR)mi.lpBaseOfDll ;
            return 1 ;
        }
    }
    return 0 ;
}

/* "<exe folder>\crash", or the one under %LOCALAPPDATA% when that fails.
   Not static: the tab host writes its own note there when a tab goes away
   without being asked to, which is the other half of "it just vanished". */
int CrashFolder( char *out, int len )
{
    char dir[MAX_PATH] = "" ;
    char *b ;
    GetModuleFileNameA( NULL, dir, sizeof(dir)-1 ) ;
    b = strrchr( dir, '\\' ) ;
    if( b ) { *b = 0 ; snprintf( out, len, "%s\\crash", dir ) ; }
    else    { strncpy( out, "crash", len-1 ) ; out[len-1] = 0 ; }
    if( CreateDirectoryA( out, NULL ) ||
        GetLastError()==ERROR_ALREADY_EXISTS ) return 1 ;

    /* the program may live somewhere we are not allowed to write */
    if( GetEnvironmentVariableA( "LOCALAPPDATA", dir, sizeof(dir) ) ) {
        snprintf( out, len, "%s\\PuTTY", dir ) ;
        CreateDirectoryA( out, NULL ) ;
        snprintf( out, len, "%s\\PuTTY\\crash", dir ) ;
        if( CreateDirectoryA( out, NULL ) ||
            GetLastError()==ERROR_ALREADY_EXISTS ) return 1 ;
    }
    return 0 ;
}

static LONG WINAPI CrashFilter( EXCEPTION_POINTERS *ep )
{
    char folder[MAX_PATH], stem[MAX_PATH+64], path[MAX_PATH+72] ;
    char name[64] ;
    SYSTEMTIME st ;
    HANDLE f ;
    DWORD64 off = 0 ;
    static LONG entered = 0 ;

    /* a fault inside the handler must not start it over again */
    if( InterlockedExchange( &entered, 1 ) ) return EXCEPTION_EXECUTE_HANDLER ;
    if( !ep || !ep->ExceptionRecord || !CrashFolder( folder, sizeof(folder) ) )
        return EXCEPTION_EXECUTE_HANDLER ;

    GetLocalTime( &st ) ;
    snprintf( stem, sizeof(stem), "%s\\putty-%04d%02d%02d-%02d%02d%02d-%lu",
              folder, st.wYear, st.wMonth, st.wDay,
              st.wHour, st.wMinute, st.wSecond,
              (unsigned long)GetCurrentProcessId() ) ;

    snprintf( path, sizeof(path), "%s.txt", stem ) ;
    f = CreateFileA( path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL ) ;
    if( f != INVALID_HANDLE_VALUE ) {
        DWORD64 pc = (DWORD64)(DWORD_PTR)ep->ExceptionRecord->ExceptionAddress ;
        CrashPut( f, "PuTTY crash report" "\r\n" "\r\n" ) ;

        CrashPut( f, "  when       " ) ;
        CrashPutDec( f, st.wYear ) ;   CrashPut( f, "-" ) ;
        CrashPutDec( f, st.wMonth ) ;  CrashPut( f, "-" ) ;
        CrashPutDec( f, st.wDay ) ;    CrashPut( f, " " ) ;
        CrashPutDec( f, st.wHour ) ;   CrashPut( f, ":" ) ;
        CrashPutDec( f, st.wMinute ) ; CrashPut( f, ":" ) ;
        CrashPutDec( f, st.wSecond ) ; CrashPut( f, "\r\n" ) ;

        CrashPut( f, "  pid        " ) ;
        CrashPutDec( f, GetCurrentProcessId() ) ; CrashPut( f, "\r\n" ) ;

        {   /* which build this was, since several may be about */
            char exe[MAX_PATH] = "" ;
            GetModuleFileNameA( NULL, exe, sizeof(exe)-1 ) ;
            CrashPut( f, "  program    " ) ; CrashPut( f, exe ) ;
            CrashPut( f, "\r\n" ) ;
        }

        /* the command line says whether this was the tab host, a session
           inside a tab, or a window of its own */
        CrashPut( f, "  command    " ) ;
        CrashPut( f, GetCommandLineA() ) ; CrashPut( f, "\r\n" ) ;

        CrashPut( f, "  exception  " ) ;
        CrashPutHex( f, ep->ExceptionRecord->ExceptionCode, 8 ) ;
        switch( ep->ExceptionRecord->ExceptionCode ) {
          case EXCEPTION_ACCESS_VIOLATION:
            CrashPut( f, "  access violation" ) ;
            if( ep->ExceptionRecord->NumberParameters >= 2 ) {
                CrashPut( f, ep->ExceptionRecord->ExceptionInformation[0]
                             ? " writing " : " reading " ) ;
                CrashPutHex( f, ep->ExceptionRecord->ExceptionInformation[1], 16 ) ;
            }
            break ;
          case EXCEPTION_STACK_OVERFLOW:
            CrashPut( f, "  stack overflow" ) ; break ;
          case EXCEPTION_INT_DIVIDE_BY_ZERO:
            CrashPut( f, "  divide by zero" ) ; break ;
          case EXCEPTION_ILLEGAL_INSTRUCTION:
            CrashPut( f, "  illegal instruction" ) ; break ;
          case EXCEPTION_PRIV_INSTRUCTION:
            CrashPut( f, "  privileged instruction" ) ; break ;
          default: break ;
        }
        CrashPut( f, "\r\n" ) ;

        CrashPut( f, "  at         " ) ;
        CrashPutHex( f, pc, 16 ) ;
        if( CrashModule( pc, name, sizeof(name), &off ) ) {
            CrashPut( f, "   " ) ; CrashPut( f, name ) ;
            CrashPut( f, " + " ) ; CrashPutHex( f, off, 8 ) ;
        }
        CrashPut( f, "\r\n" ) ;

        /* Whatever is left on the stack that points into a loaded module.
           Not a walked call stack - return addresses are mixed in with
           saved registers and locals - but it names the code that was on
           the way in, which is what a report like this is for. */
        if( ep->ContextRecord ) {
#ifdef _WIN64
            DWORD64 sp = ep->ContextRecord->Rsp ;
#else
            DWORD64 sp = ep->ContextRecord->Esp ;
#endif
            int shown = 0, i ;
            CrashPut( f, "\r\n" "  on the stack" "\r\n" ) ;
            for( i = 0 ; i < 512 && shown < 24 ; i++ ) {
                DWORD64 *slot = (DWORD64*)(DWORD_PTR)
                                ( sp + (DWORD64)i*sizeof(DWORD64) ) ;
                DWORD64 v ;
                if( IsBadReadPtr( slot, sizeof(DWORD64) ) ) break ;
                v = *slot ;
                if( v < 0x10000 ) continue ;
                if( CrashModule( v, name, sizeof(name), &off ) ) {
                    CrashPut( f, "    " ) ;
                    CrashPutHex( f, v, 16 ) ;
                    CrashPut( f, "   " ) ; CrashPut( f, name ) ;
                    CrashPut( f, " + " ) ; CrashPutHex( f, off, 8 ) ;
                    CrashPut( f, "\r\n" ) ;
                    shown++ ;
                }
            }
        }
        CloseHandle( f ) ;
    }

    /* and a dump, for when the report is not enough */
    {
        HMODULE dbg = LoadLibraryA( "dbghelp.dll" ) ;
        if( dbg ) {
            MINIDUMPWRITEDUMP wd =
                (MINIDUMPWRITEDUMP) GetProcAddress( dbg, "MiniDumpWriteDump" ) ;
            if( wd ) {
                snprintf( path, sizeof(path), "%s.dmp", stem ) ;
                f = CreateFileA( path, GENERIC_WRITE, 0, NULL,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL ) ;
                if( f != INVALID_HANDLE_VALUE ) {
                    MINIDUMP_EXCEPTION_INFORMATION mei ;
                    mei.ThreadId = GetCurrentThreadId() ;
                    mei.ExceptionPointers = ep ;
                    mei.ClientPointers = FALSE ;
                    wd( GetCurrentProcess(), GetCurrentProcessId(), f,
                        MiniDumpNormal, &mei, NULL, NULL ) ;
                    CloseHandle( f ) ;
                }
            }
        }
    }
    return EXCEPTION_EXECUTE_HANDLER ;
}

void InstallCrashReport( void )
{
    SetUnhandledExceptionFilter( CrashFilter ) ;
    /* so the reporting can be tried out without waiting for a real fault */
    if( getenv( "PUTTY_CRASH_TEST" ) ) {
        int *p = NULL ;
        *p = 1 ;
    }
}
