/*
 * windows/utils/defaults.c: default settings that are specific to Windows.
 */

#include "putty.h"

#include <commctrl.h>

/* LOCAL: is this face installed? Asked of GDI rather than assumed, because
 * a default that is not there does not fail: Windows quietly substitutes
 * something else, and the terminal comes up in a font nobody chose. */
static int CALLBACK font_seen(const LOGFONTA *lf, const TEXTMETRICA *tm,
                              DWORD type, LPARAM param)
{
    *(bool *)param = true;
    return 0;                          /* one answer is enough */
}

static bool font_is_installed(const char *face)
{
    LOGFONTA lf;
    bool found = false;
    HDC dc = GetDC(NULL);
    if (!dc)
        return false;
    memset(&lf, 0, sizeof(lf));
    lf.lfCharSet = DEFAULT_CHARSET;
    strncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    EnumFontFamiliesExA(dc, &lf, font_seen, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

FontSpec *platform_default_fontspec(const char *name)
{
    if (!strcmp(name, "Font")) {
        /* LOCAL: Courier New has no Hangul, and the face Windows puts in
         * its place has the wrong width, so columns stop lining up.
         * D2Coding draws Hangul exactly two cells wide. This is only the
         * default: a saved session keeps the font it was saved with. */
        static const char *const wanted[] = {"D2Coding", "D2Coding ligature"};
        for (size_t i = 0; i < lenof(wanted); i++)
            if (font_is_installed(wanted[i]))
                return fontspec_new(wanted[i], false, 10, DEFAULT_CHARSET);
        return fontspec_new("Courier New", false, 10, ANSI_CHARSET);
    } else
        return fontspec_new_default();
}

Filename *platform_default_filename(const char *name)
{
    if (!strcmp(name, "LogFileName"))
        return filename_from_str("putty.log");
    else
        return filename_from_str("");
}

char *platform_default_s(const char *name)
{
    if (!strcmp(name, "SerialLine"))
        return dupstr("COM1");
    return NULL;
}

bool platform_default_b(const char *name, bool def)
{
    return def;
}

int platform_default_i(const char *name, int def)
{
    return def;
}
