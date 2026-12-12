/*
 * MACDRV display settings
 *
 * Copyright 2003 Alexander James Pasadyn
 * Copyright 2011, 2012, 2013 Ken Thomases for CodeWeavers Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"
#include "macdrv.h"
#include <sys/sysctl.h>

WINE_DEFAULT_DEBUG_CHANNEL(display);

#define NEXT_DEVMODEW(mode) ((DEVMODEW *)((char *)((mode) + 1) + (mode)->dmDriverExtra))

struct display_mode_descriptor
{
    DWORD width;
    DWORD height;
    DWORD pixel_width;
    DWORD pixel_height;
    DWORD io_flags;
    double refresh;
    CFStringRef pixel_encoding;
};

static const WCHAR initial_mode_keyW[] = {'I','n','i','t','i','a','l',' ','D','i','s','p','l','a','y',
    ' ','M','o','d','e'};
static const WCHAR pixelencodingW[] = {'P','i','x','e','l','E','n','c','o','d','i','n','g',0};

static BOOL inited_original_display_mode;


static int display_mode_bits_per_pixel(CGDisplayModeRef display_mode)
{
    CFStringRef pixel_encoding;
    int bits_per_pixel = 0;

    pixel_encoding = CGDisplayModeCopyPixelEncoding(display_mode);
    if (pixel_encoding)
    {
        if (CFEqual(pixel_encoding, CFSTR(kIO32BitFloatPixels)))
            bits_per_pixel = 128;
        else if (CFEqual(pixel_encoding, CFSTR(kIO16BitFloatPixels)))
            bits_per_pixel = 64;
        else if (CFEqual(pixel_encoding, CFSTR(kIO64BitDirectPixels)))
            bits_per_pixel = 64;
        else if (CFEqual(pixel_encoding, CFSTR(kIO30BitDirectPixels)))
            bits_per_pixel = 30;
        else if (CFEqual(pixel_encoding, CFSTR(IO32BitDirectPixels)))
            bits_per_pixel = 32;
        else if (CFEqual(pixel_encoding, CFSTR(IO16BitDirectPixels)))
            bits_per_pixel = 16;
        else if (CFEqual(pixel_encoding, CFSTR(IO8BitIndexedPixels)))
            bits_per_pixel = 8;
        else if (CFEqual(pixel_encoding, CFSTR(IO4BitIndexedPixels)))
            bits_per_pixel = 4;
        else if (CFEqual(pixel_encoding, CFSTR(IO2BitIndexedPixels)))
            bits_per_pixel = 2;
        else if (CFEqual(pixel_encoding, CFSTR(IO1BitIndexedPixels)))
            bits_per_pixel = 1;

        CFRelease(pixel_encoding);
    }

    return bits_per_pixel;
}


/* CrossOver Hack #18576: don't check for kDisplayModeSafeFlag on Apple Silicon. */
static int is_apple_silicon(void)
{
#ifdef __aarch64__
    return 1;
#else
    /* sysctl.proc_translated is 1 for a translated (Rosetta) process, 0 for a native one or on error */
    static int translated = -1;
    if (translated == -1)
    {
        int ret = 0;
        size_t size = sizeof(ret);
        if (sysctlbyname("sysctl.proc_translated", &ret, &size, NULL, 0) == -1) ret = 0;
        translated = ret;
    }
    return translated;
#endif
}

static BOOL display_mode_is_supported(CGDisplayModeRef display_mode)
{
    uint32_t io_flags = CGDisplayModeGetIOFlags(display_mode);
    /* CrossOver Hack #18576: don't check for kDisplayModeSafeFlag on Apple Silicon. */
    return (io_flags & kDisplayModeValidFlag) &&
            ((io_flags & kDisplayModeSafeFlag) || is_apple_silicon());
}


/***********************************************************************
 *              display_mode_refresh
 *
 * MetalSharp: a mode's refresh rate in Hz. CoreGraphics gives 0 for a display that does not scan out at a fixed rate
 * (some built-in panels, adaptive modes); that is the display's highest rate, as macOS gives it, not 60.
 */
static double display_mode_refresh(CGDirectDisplayID display_id, CGDisplayModeRef display_mode)
{
    double rate = CGDisplayModeGetRefreshRate(display_mode);

    if (rate > 0) return rate;
    rate = macdrv_get_display_max_refresh(display_id);
    return rate > 0 ? rate : 60;
}


/***********************************************************************
 *              tv_refresh
 *
 * For a TV-compatible rate, N*1000/1001 Hz (23.976, 29.97, 47.952, 59.94, 119.88, 143.86 Hz), returns N, else 0.
 */
static DWORD tv_refresh(double rate)
{
    long n = lround(rate * 1.001);

    if (n > 1 && fabs(rate * 1.001 - n) < 0.01 && fabs(rate - n) > 0.02) return n;
    return 0;
}


/***********************************************************************
 *              windows_refresh
 *
 * The whole number of Hz Windows reports for a rate: the nearest one (143.98 Hz is 144), except for a TV-compatible
 * rate, which Windows reports as N-1 (59.94 Hz is 59, 119.88 is 119) and lists as N too (Microsoft KB2006076: 59 and
 * 60 Hz both set 59.94 Hz).
 */
static DWORD windows_refresh(double rate)
{
    DWORD n = tv_refresh(rate);
    return n ? n - 1 : lround(rate);
}


/***********************************************************************
 *              struct display_notch
 *
 * MetalSharp: the heights Windows is shown for the modes of a display with a camera housing, without the strip at
 * their top (cocoa_display.m). CoreGraphics lists most whole-panel modes with a twin below the strip; one without a
 * twin loses a strip in proportion to the current mode's. The twins themselves aren't listed: a mode Windows sets is
 * the panel's whole mode, so the panel keeps its family of modes and the strip stays where macOS keeps it.
 */
struct display_notch
{
    double strip;                   /* in the current mode, in points; 0 without a housing */
    size_t height;                  /* the current mode's height */
    CFMutableDictionaryRef heights; /* a whole-panel mode -> the height of its twin */
    CFMutableSetRef twins;
};

static void display_notch_init(struct display_notch *notch, CGDirectDisplayID display_id)
{
    CFDictionaryRef options;
    CGDisplayModeRef mode;
    CFArrayRef modes;
    CFIndex i, count;

    memset(notch, 0, sizeof(*notch));
    if (!(notch->strip = macdrv_display_notch_strip(display_id))) return;
    if ((mode = CGDisplayCopyDisplayMode(display_id)))
    {
        notch->height = CGDisplayModeGetHeight(mode);
        CGDisplayModeRelease(mode);
    }
    if (!notch->height)
    {
        notch->strip = 0;
        return;
    }

    options = CFDictionaryCreate(NULL, (const void**)&kCGDisplayShowDuplicateLowResolutionModes,
                                 (const void**)&kCFBooleanTrue, 1, &kCFTypeDictionaryKeyCallBacks,
                                 &kCFTypeDictionaryValueCallBacks);
    modes = CGDisplayCopyAllDisplayModes(display_id, options);
    if (options) CFRelease(options);
    if (!modes) return;

    notch->heights = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    notch->twins = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    count = CFArrayGetCount(modes);
    for (i = 0; i < count; i++)
    {
        CGDisplayModeRef full = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        double strip = notch->strip * CGDisplayModeGetHeight(full) / notch->height;
        CGDisplayModeRef twin = macdrv_find_notch_twin(modes, full, strip * 0.75 - 1, strip * 1.25 + 1);
        SInt64 height;
        CFNumberRef value;

        if (!twin) continue;
        height = CGDisplayModeGetHeight(twin);
        value = CFNumberCreate(NULL, kCFNumberSInt64Type, &height);
        CFDictionarySetValue(notch->heights, full, value);
        CFRelease(value);
        CFSetAddValue(notch->twins, twin);
    }
    /* a twin is listed as nothing else's whole-panel mode */
    for (i = 0; i < count; i++)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (CFSetContainsValue(notch->twins, mode)) CFDictionaryRemoveValue(notch->heights, mode);
    }
    CFRelease(modes);
    TRACE("display %#x: a %g point strip above %ld twins\n", display_id, notch->strip,
          (long)CFSetGetCount(notch->twins));
}

static void display_notch_free(struct display_notch *notch)
{
    if (notch->heights) CFRelease(notch->heights);
    if (notch->twins) CFRelease(notch->twins);
}

/* the height Windows is shown for a mode */
static size_t display_notch_height(const struct display_notch *notch, CGDisplayModeRef mode)
{
    size_t height = CGDisplayModeGetHeight(mode);
    CFNumberRef value;
    SInt64 twin_height;

    if (!notch || !notch->strip) return height;
    if (notch->heights && (value = CFDictionaryGetValue(notch->heights, mode)) &&
        CFNumberGetValue(value, kCFNumberSInt64Type, &twin_height))
        return twin_height;
    return height - lround(notch->strip * height / notch->height);
}

static BOOL display_notch_is_twin(const struct display_notch *notch, CGDisplayModeRef mode)
{
    return notch && notch->twins && CFSetContainsValue(notch->twins, mode);
}


static void display_mode_to_devmode_fields(CGDirectDisplayID display_id, CGDisplayModeRef display_mode,
                                           const struct display_notch *notch, DEVMODEW *devmode)
{
    uint32_t io_flags;
    double rotation;

    rotation = CGDisplayRotation(display_id);
    devmode->dmDisplayOrientation = ((int)((rotation / 90) + 0.5)) % 4;
    devmode->dmFields |= DM_DISPLAYORIENTATION;

    io_flags = CGDisplayModeGetIOFlags(display_mode);
    if (io_flags & kDisplayModeStretchedFlag)
        devmode->dmDisplayFixedOutput = DMDFO_STRETCH;
    else
        devmode->dmDisplayFixedOutput = DMDFO_CENTER;
    devmode->dmFields |= DM_DISPLAYFIXEDOUTPUT;

    devmode->dmBitsPerPel = display_mode_bits_per_pixel(display_mode);
    if (devmode->dmBitsPerPel)
        devmode->dmFields |= DM_BITSPERPEL;

    devmode->dmPelsWidth = CGDisplayModeGetWidth(display_mode);
    devmode->dmPelsHeight = display_notch_height(notch, display_mode);
    devmode->dmFields |= DM_PELSWIDTH | DM_PELSHEIGHT;

    devmode->dmDisplayFlags = 0;
    if (io_flags & kDisplayModeInterlacedFlag)
        devmode->dmDisplayFlags |= DM_INTERLACED;
    if (!display_mode_is_supported(display_mode))
        devmode->dmDisplayFlags |= WINE_DM_UNSUPPORTED;
    devmode->dmFields |= DM_DISPLAYFLAGS;

    devmode->dmDisplayFrequency = windows_refresh(display_mode_refresh(display_id, display_mode));
    devmode->dmFields |= DM_DISPLAYFREQUENCY;
}


static BOOL set_setting_value(HKEY hkey, const char *name, DWORD val)
{
    WCHAR nameW[128];
    UNICODE_STRING str = { asciiz_to_unicode(nameW, name) - sizeof(WCHAR), sizeof(nameW), nameW };
    return !NtSetValueKey(hkey, &str, 0, REG_DWORD, &val, sizeof(val));
}


static BOOL write_display_settings(HKEY parent_hkey, CGDirectDisplayID displayID)
{
    BOOL ret = FALSE;
    char display_key_name[19];
    HKEY display_hkey;
    CGDisplayModeRef display_mode;
    UNICODE_STRING str = RTL_CONSTANT_STRING(pixelencodingW);
    DWORD val;
    CFStringRef pixel_encoding;
    size_t len;
    WCHAR* buf = NULL;

    snprintf(display_key_name, sizeof(display_key_name), "Display 0x%08x", CGDisplayUnitNumber(displayID));
    /* @@ Wine registry key: HKLM\Software\Wine\Mac Driver\Initial Display Mode\Display 0xnnnnnnnn */
    if (!(display_hkey = reg_create_ascii_key(parent_hkey, display_key_name, REG_OPTION_VOLATILE, NULL)))
        return FALSE;

    display_mode = CGDisplayCopyDisplayMode(displayID);
    if (!display_mode)
        goto fail;

    val = CGDisplayModeGetWidth(display_mode);
    if (!set_setting_value(display_hkey, "Width", val))
        goto fail;
    val = CGDisplayModeGetHeight(display_mode);
    if (!set_setting_value(display_hkey, "Height", val))
        goto fail;
    val = lround(CGDisplayModeGetRefreshRate(display_mode) * 100);
    if (!set_setting_value(display_hkey, "RefreshRateTimes100", val))
        goto fail;
    val = CGDisplayModeGetIOFlags(display_mode);
    if (!set_setting_value(display_hkey, "IOFlags", val))
        goto fail;
    val = CGDisplayModeGetPixelWidth(display_mode);
    if (!set_setting_value(display_hkey, "PixelWidth", val))
        goto fail;
    val = CGDisplayModeGetPixelHeight(display_mode);
    if (!set_setting_value(display_hkey, "PixelHeight", val))
        goto fail;

    pixel_encoding = CGDisplayModeCopyPixelEncoding(display_mode);
    len = CFStringGetLength(pixel_encoding);
    buf = malloc((len + 1) * sizeof(WCHAR));
    CFStringGetCharacters(pixel_encoding, CFRangeMake(0, len), (UniChar*)buf);
    buf[len] = 0;
    CFRelease(pixel_encoding);
    if (NtSetValueKey(display_hkey, &str, 0, REG_SZ, (const BYTE*)buf, (len + 1) * sizeof(WCHAR)))
        goto fail;

    ret = TRUE;

fail:
    free(buf);
    if (display_mode) CGDisplayModeRelease(display_mode);
    NtClose(display_hkey);
    if (!ret)
    {
        WCHAR nameW[64];
        reg_delete_tree(parent_hkey, nameW, asciiz_to_unicode(nameW, display_key_name) - sizeof(WCHAR));
    }
    return ret;
}


static void init_original_display_mode(void)
{
    BOOL success = FALSE;
    HKEY mac_driver_hkey, parent_hkey;
    DWORD disposition;
    struct macdrv_monitor *monitors = NULL;
    int num_monitors = 0, i;

    if (inited_original_display_mode)
        return;

    /* @@ Wine registry key: HKLM\Software\Wine\Mac Driver */
    mac_driver_hkey = reg_create_ascii_key(NULL, "\\Registry\\Machine\\Software\\Wine\\Mac Driver",
                                           0, NULL);
    if (!mac_driver_hkey)
        return;

    /* @@ Wine registry key: HKLM\Software\Wine\Mac Driver\Initial Display Mode */
    if (!(parent_hkey = reg_create_key(mac_driver_hkey, initial_mode_keyW, sizeof(initial_mode_keyW),
                                       REG_OPTION_VOLATILE, &disposition)))
    {
        parent_hkey = NULL;
        goto fail;
    }

    /* If we didn't create a new key, then it already existed.  Something already stored
       the initial display mode since Wine was started.  We don't want to overwrite it. */
    if (disposition != REG_CREATED_NEW_KEY)
        goto done;

    if (macdrv_get_monitors(kCGNullDirectDisplay, &monitors, &num_monitors))
        goto fail;

    for (i = 0; i < num_monitors; i++)
    {
        if (CGDisplayMirrorsDisplay(monitors[i].id) != kCGNullDirectDisplay)
            continue;
        if (!write_display_settings(parent_hkey, monitors[i].id))
            goto fail;
    }

done:
    success = TRUE;

fail:
    free(monitors);
    NtClose(parent_hkey);
    if (!success && parent_hkey)
        reg_delete_tree(mac_driver_hkey, initial_mode_keyW, sizeof(initial_mode_keyW));
    NtClose(mac_driver_hkey);
    if (success)
        inited_original_display_mode = TRUE;
}


static BOOL read_dword(HKEY hkey, const char* name, DWORD* val)
{
    char buffer[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data[sizeof(*val)])];
    KEY_VALUE_PARTIAL_INFORMATION *value = (void *)buffer;
    WCHAR nameW[64];
    asciiz_to_unicode(nameW, name);
    if (query_reg_value(hkey, nameW, value, sizeof(buffer)) != sizeof(*val) || value->Type != REG_DWORD)
        return FALSE;
    *val = *(DWORD *)value->Data;
    return TRUE;
}


static void free_display_mode_descriptor(struct display_mode_descriptor* desc)
{
    if (desc)
    {
        if (desc->pixel_encoding)
            CFRelease(desc->pixel_encoding);
        free(desc);
    }
}


static struct display_mode_descriptor* create_original_display_mode_descriptor(CGDirectDisplayID displayID)
{
    static const char display_key_format[] =
        "\\Registry\\Machine\\Software\\Wine\\Mac Driver\\Initial Display Mode\\Display 0x%08x";
    struct display_mode_descriptor* ret = NULL;
    struct display_mode_descriptor* desc;
    char display_key[sizeof(display_key_format) + 10];
    WCHAR nameW[ARRAYSIZE(display_key)];
    char buffer[4096];
    KEY_VALUE_PARTIAL_INFORMATION *value = (void *)buffer;
    HKEY hkey;
    DWORD refresh100;

    init_original_display_mode();

    snprintf(display_key, sizeof(display_key), display_key_format, CGDisplayUnitNumber(displayID));
    /* @@ Wine registry key: HKLM\Software\Wine\Mac Driver\Initial Display Mode\Display 0xnnnnnnnn */
    if (!(hkey = reg_open_key(NULL, nameW, asciiz_to_unicode(nameW, display_key) - sizeof(WCHAR))))
        return NULL;

    desc = malloc(sizeof(*desc));
    desc->pixel_encoding = NULL;

    if (!read_dword(hkey, "Width", &desc->width) ||
        !read_dword(hkey, "Height", &desc->height) ||
        !read_dword(hkey, "RefreshRateTimes100", &refresh100) ||
        !read_dword(hkey, "IOFlags", &desc->io_flags))
        goto done;
    if (refresh100)
        desc->refresh = refresh100 / 100.0;
    else
        desc->refresh = 60;

    if (!read_dword(hkey, "PixelWidth", &desc->pixel_width) ||
        !read_dword(hkey, "PixelHeight", &desc->pixel_height))
    {
        desc->pixel_width = desc->width;
        desc->pixel_height = desc->height;
    }

    if (!query_reg_value(hkey, pixelencodingW, value, sizeof(buffer)) || value->Type != REG_SZ)
        goto done;
    desc->pixel_encoding = CFStringCreateWithCharacters(NULL, (const UniChar*)value->Data,
                                                        lstrlenW((const WCHAR *)value->Data));

    ret = desc;

done:
    if (!ret)
        free_display_mode_descriptor(desc);
    NtClose(hkey);
    return ret;
}


static BOOL display_mode_matches_descriptor(CGDisplayModeRef mode, const struct display_mode_descriptor* desc)
{
    DWORD mode_io_flags;
    double mode_refresh;
    CFStringRef mode_pixel_encoding;

    if (!desc)
        return FALSE;

    if (CGDisplayModeGetWidth(mode) != desc->width ||
        CGDisplayModeGetHeight(mode) != desc->height)
        return FALSE;

    mode_io_flags = CGDisplayModeGetIOFlags(mode);
    if ((desc->io_flags ^ mode_io_flags) & (kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeStretchedFlag |
                                            kDisplayModeInterlacedFlag | kDisplayModeTelevisionFlag))
        return FALSE;

    mode_refresh = CGDisplayModeGetRefreshRate(mode);
    if (!mode_refresh)
        mode_refresh = 60;
    if (fabs(desc->refresh - mode_refresh) > 0.1)
        return FALSE;

    if (CGDisplayModeGetPixelWidth(mode) != desc->pixel_width ||
        CGDisplayModeGetPixelHeight(mode) != desc->pixel_height)
        return FALSE;

    mode_pixel_encoding = CGDisplayModeCopyPixelEncoding(mode);
    if (!CFEqual(mode_pixel_encoding, desc->pixel_encoding))
    {
        CFRelease(mode_pixel_encoding);
        return FALSE;
    }
    CFRelease(mode_pixel_encoding);

    return TRUE;
}


static int get_default_bpp(void)
{
    static int cached;
    int ret;

    if (!cached)
    {
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(kCGDirectMainDisplay);
        if (mode)
        {
            cached = display_mode_bits_per_pixel(mode);
            CFRelease(mode);
        }

        if (!cached)
            cached = 32;
    }

    ret = cached;

    TRACE(" -> %d\n", ret);
    return ret;
}


/***********************************************************************
 *              retina_applies
 *
 * MetalSharp: RetinaMode shows Windows the pixels of a main display whose original mode has two of them per point.
 * One with one pixel per point (a 1080p or 1440p external display) has no more pixels to show: doubling it showed
 * 3840x2160 on a 1920x1080 screen, so a game rendered four times the pixels for macOS to scale down.
 */
static BOOL retina_applies(void)
{
    struct display_mode_descriptor *desc;
    BOOL ret;

    if (!retina_enabled) return FALSE;
    desc = create_original_display_mode_descriptor(kCGDirectMainDisplay);
    ret = desc && desc->pixel_width == 2 * desc->width && desc->pixel_height == 2 * desc->height;
    free_display_mode_descriptor(desc);
    return ret;
}


static CFDictionaryRef create_mode_dict(CGDirectDisplayID display_id, CGDisplayModeRef display_mode, BOOL doubled,
                                       const struct display_notch *notch)
{
    CFDictionaryRef ret;
    SInt32 io_flags = CGDisplayModeGetIOFlags(display_mode);
    SInt64 width = CGDisplayModeGetWidth(display_mode);
    SInt64 height = display_notch_height(notch, display_mode);
    /* MetalSharp: modes Windows would see as the same, by the rate it reports (60 and 59.999 Hz, or 0 and the
       display's own rate), are one */
    SInt64 refresh_rate = windows_refresh(display_mode_refresh(display_id, display_mode));
    CFStringRef pixel_encoding = CGDisplayModeCopyPixelEncoding(display_mode);
    CFNumberRef cf_io_flags, cf_width, cf_height, cf_refresh;

    if (doubled)
    {
        width *= 2;
        height *= 2;
    }

    io_flags &= kDisplayModeInterlacedFlag | kDisplayModeStretchedFlag | kDisplayModeTelevisionFlag;
    cf_io_flags = CFNumberCreate(NULL, kCFNumberSInt32Type, &io_flags);
    cf_width = CFNumberCreate(NULL, kCFNumberSInt64Type, &width);
    cf_height = CFNumberCreate(NULL, kCFNumberSInt64Type, &height);
    cf_refresh = CFNumberCreate(NULL, kCFNumberSInt64Type, &refresh_rate);

    {
        static const CFStringRef keys[] = {
            CFSTR("io_flags"),
            CFSTR("width"),
            CFSTR("height"),
            CFSTR("pixel_encoding"),
            CFSTR("refresh_rate"),
        };
        const void* values[ARRAY_SIZE(keys)] = {
            cf_io_flags,
            cf_width,
            cf_height,
            pixel_encoding,
            cf_refresh,
        };

        ret = CFDictionaryCreate(NULL, (const void**)keys, (const void**)values, ARRAY_SIZE(keys),
                                 &kCFCopyStringDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }

    CFRelease(pixel_encoding);
    CFRelease(cf_io_flags);
    CFRelease(cf_width);
    CFRelease(cf_height);
    CFRelease(cf_refresh);

    return ret;
}


/***********************************************************************
 *              mode_is_preferred
 *
 * Returns whether new_mode ought to be preferred over old_mode - that is,
 * whether new_mode is a better option to expose as a valid mode to switch to.
 * old_mode may be NULL, in which case the function returns true if the mode
 * should be considered at all.
 * old_mode and new_mode are guaranteed to have identical return values from
 * create_mode_dict. So, they will have the same point dimension and relevant
 * IO flags, among other properties.
 */
static BOOL mode_is_preferred(CGDisplayModeRef new_mode, CGDisplayModeRef old_mode,
                              struct display_mode_descriptor *original_mode_desc,
                              BOOL include_unsupported)
{
    BOOL new_is_supported;
    CFStringRef pixel_encoding;
    size_t width_points, height_points;
    BOOL new_usable_for_desktop, old_usable_for_desktop;
    size_t old_width_pixels, old_height_pixels, new_width_pixels, new_height_pixels;
    BOOL old_size_same, new_size_same;

    /* If a given mode is the user's default, then always list it in preference to any similar
       modes that may exist. */
    if (display_mode_matches_descriptor(new_mode, original_mode_desc))
        return TRUE;

    /* Skip unsupported modes unless told to do otherwise. */
    new_is_supported = display_mode_is_supported(new_mode);
    if (!new_is_supported && !include_unsupported)
        return FALSE;

    pixel_encoding = CGDisplayModeCopyPixelEncoding(new_mode);
    if (pixel_encoding)
    {
        BOOL bpp30 = CFEqual(pixel_encoding, CFSTR(kIO30BitDirectPixels));
        CFRelease(pixel_encoding);
        if (bpp30)
        {
            /* This is an odd pixel encoding.  It seems it's only returned
               when using kCGDisplayShowDuplicateLowResolutionModes.  It's
               32bpp in terms of the actual raster layout, but it's 10
               bits per component.  I think that no Windows program is
               likely to need it and they will probably be confused by it.
               Skip it. */
            return FALSE;
        }
    }

    if (!old_mode)
        return TRUE;

    /* Prefer the original mode over any similar mode. */
    if (display_mode_matches_descriptor(old_mode, original_mode_desc))
        return FALSE;

    /* Prefer supported modes over similar unsupported ones. */
    if (!new_is_supported && display_mode_is_supported(old_mode))
        return FALSE;

    /* Prefer modes that are usable for desktop over ones that aren't. */
    new_usable_for_desktop = CGDisplayModeIsUsableForDesktopGUI(new_mode);
    old_usable_for_desktop = CGDisplayModeIsUsableForDesktopGUI(old_mode);
    if (new_usable_for_desktop && !old_usable_for_desktop)
        return TRUE;

    /* Otherwise, prefer a mode whose pixel size equals its point size over one which
       is scaled. */
    width_points = CGDisplayModeGetWidth(new_mode);
    height_points = CGDisplayModeGetHeight(new_mode);
    new_width_pixels = CGDisplayModeGetPixelWidth(new_mode);
    new_height_pixels = CGDisplayModeGetPixelHeight(new_mode);
    old_width_pixels = CGDisplayModeGetPixelWidth(old_mode);
    old_height_pixels = CGDisplayModeGetPixelHeight(old_mode);
    new_size_same = (new_width_pixels == width_points && new_height_pixels == height_points);
    old_size_same = (old_width_pixels == width_points && old_height_pixels == height_points);

    if (new_size_same && !old_size_same)
        return TRUE;

    if (!new_size_same && old_size_same)
        return FALSE;

    /* Otherwise, prefer the mode with the smaller pixel size. */
    return new_width_pixels < old_width_pixels && new_height_pixels < old_height_pixels;
}


static CFComparisonResult mode_compare(const void *p1, const void *p2, void *context)
{
    CGDisplayModeRef a = (CGDisplayModeRef)p1, b = (CGDisplayModeRef)p2;
    size_t a_val, b_val;
    double a_refresh_rate, b_refresh_rate;

    /* Sort by bpp descending, */
    a_val = display_mode_bits_per_pixel(a);
    b_val = display_mode_bits_per_pixel(b);
    if (a_val < b_val)
        return kCFCompareGreaterThan;
    else if (a_val > b_val)
        return kCFCompareLessThan;

    /* then width ascending, */
    a_val = CGDisplayModeGetWidth(a);
    b_val = CGDisplayModeGetWidth(b);
    if (a_val < b_val)
        return kCFCompareLessThan;
    else if (a_val > b_val)
        return kCFCompareGreaterThan;

    /* then height ascending, */
    a_val = CGDisplayModeGetHeight(a);
    b_val = CGDisplayModeGetHeight(b);
    if (a_val < b_val)
        return kCFCompareLessThan;
    else if (a_val > b_val)
        return kCFCompareGreaterThan;

    /* then refresh rate descending. */
    a_refresh_rate = CGDisplayModeGetRefreshRate(a);
    b_refresh_rate = CGDisplayModeGetRefreshRate(b);
    if (a_refresh_rate < b_refresh_rate)
        return kCFCompareGreaterThan;
    else if (a_refresh_rate > b_refresh_rate)
        return kCFCompareLessThan;

    return kCFCompareEqualTo;
}


/***********************************************************************
 *              copy_display_modes
 *
 * Wrapper around CGDisplayCopyAllDisplayModes() to include additional
 * modes on Retina-capable systems, but filter those which would confuse
 * Windows apps (basically duplicates at different DPIs).
 *
 * For example, some Retina Macs support a 1920x1200 mode, but it's not
 * returned from CGDisplayCopyAllDisplayModes() without special options.
 * This is especially bad if that's the user's default mode, since then
 * no "available" mode matches the initial settings.
 *
 * If include_unsupported is FALSE, display modes with IO flags that
 * indicate that they are invalid or unsafe are filtered.
 */
static CFArrayRef copy_display_modes(CGDirectDisplayID display, BOOL include_unsupported)
{
    CFArrayRef modes = NULL;
    CFDictionaryRef options;
    struct display_mode_descriptor* desc;
    CFMutableDictionaryRef modes_by_size;
    CFIndex i, count;
    CGDisplayModeRef* mode_array;
    struct display_notch notch;
    BOOL retina;

    options = CFDictionaryCreate(NULL, (const void**)&kCGDisplayShowDuplicateLowResolutionModes,
                                 (const void**)&kCFBooleanTrue, 1, &kCFTypeDictionaryKeyCallBacks,
                                 &kCFTypeDictionaryValueCallBacks);

    modes = CGDisplayCopyAllDisplayModes(display, options);
    if (options)
        CFRelease(options);
    if (!modes)
        return NULL;

    desc = create_original_display_mode_descriptor(display);
    retina = retina_applies();
    display_notch_init(&notch, display);

    modes_by_size = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    count = CFArrayGetCount(modes);
    for (i = 0; i < count; i++)
    {
        CGDisplayModeRef new_mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        BOOL new_is_original = display_mode_matches_descriptor(new_mode, desc);
        CFDictionaryRef key;
        CGDisplayModeRef old_mode;

        if (display_notch_is_twin(&notch, new_mode)) continue;
        key = create_mode_dict(display, new_mode, retina && new_is_original, &notch);
        old_mode = (CGDisplayModeRef)CFDictionaryGetValue(modes_by_size, key);

        if (mode_is_preferred(new_mode, old_mode, desc, include_unsupported))
            CFDictionarySetValue(modes_by_size, key, new_mode);

        CFRelease(key);
    }

    free_display_mode_descriptor(desc);
    display_notch_free(&notch);
    CFRelease(modes);

    count = CFDictionaryGetCount(modes_by_size);
    mode_array = malloc(count * sizeof(mode_array[0]));
    CFDictionaryGetKeysAndValues(modes_by_size, NULL, (const void **)mode_array);
    modes = CFArrayCreate(NULL, (const void **)mode_array, count, &kCFTypeArrayCallBacks);
    free(mode_array);
    CFRelease(modes_by_size);

    if (modes)
    {
        CFIndex count = CFArrayGetCount(modes);
        CFMutableArrayRef sorted_modes = CFArrayCreateMutableCopy(NULL, count, modes);
        CFRelease(modes);
        CFArraySortValues(sorted_modes, CFRangeMake(0, count), mode_compare, NULL);
        return sorted_modes;
    }

    return NULL;
}


void check_retina_status(void)
{
    if (retina_enabled)
    {
        struct display_mode_descriptor* desc = create_original_display_mode_descriptor(kCGDirectMainDisplay);
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(kCGDirectMainDisplay);
        BOOL new_value = retina_applies() && display_mode_matches_descriptor(mode, desc);

        CGDisplayModeRelease(mode);
        free_display_mode_descriptor(desc);

        if (new_value != retina_on)
            macdrv_set_cocoa_retina_mode(new_value);
    }
}

static BOOL is_detached_mode(const DEVMODEW *mode)
{
    return mode->dmFields & DM_POSITION &&
           mode->dmFields & DM_PELSWIDTH &&
           mode->dmFields & DM_PELSHEIGHT &&
           mode->dmPelsWidth == 0 &&
           mode->dmPelsHeight == 0;
}

static CGDisplayModeRef find_best_display_mode(CGDirectDisplayID display_id, DEVMODEW *devmode, CFArrayRef display_modes,
                                               int bpp, struct display_mode_descriptor *desc,
                                               const struct display_notch *notch)
{
    BOOL retina = retina_applies();
    CFIndex count, i, best;
    CGDisplayModeRef best_display_mode;
    double best_distance = 0;

    best_display_mode = NULL;

    count = CFArrayGetCount(display_modes);
    for (i = 0; i < count; i++)
    {
        CGDisplayModeRef display_mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(display_modes, i);
        BOOL is_original = display_mode_matches_descriptor(display_mode, desc);
        uint32_t io_flags = CGDisplayModeGetIOFlags(display_mode);
        int mode_bpp = display_mode_bits_per_pixel(display_mode);
        size_t width = CGDisplayModeGetWidth(display_mode);
        size_t height = display_notch_height(notch, display_mode);
        double refresh_rate = display_mode_refresh(display_id, display_mode), distance;

        if (is_original && retina)
        {
            width *= 2;
            height *= 2;
        }

        if (bpp != mode_bpp)
            continue;

        if (devmode->dmPelsWidth != width)
            continue;
        if (devmode->dmPelsHeight != height)
            continue;
        /* the rate Windows reports for the mode, or N for an N*1000/1001 Hz mode */
        if (devmode->dmDisplayFrequency != windows_refresh(refresh_rate) &&
            devmode->dmDisplayFrequency != tv_refresh(refresh_rate))
            continue;
        if (!(devmode->dmDisplayFlags & DM_INTERLACED) != !(io_flags & kDisplayModeInterlacedFlag))
            continue;
        if (!(devmode->dmDisplayFixedOutput == DMDFO_STRETCH) != !(io_flags & kDisplayModeStretchedFlag))
            continue;

        /* of 60 and 59.94 Hz, 60 is the one for 60 */
        distance = fabs(refresh_rate - devmode->dmDisplayFrequency);
        if (best_display_mode && distance >= best_distance)
            continue;

        best_display_mode = display_mode;
        best_distance = distance;
        best = i;
    }

    if (best_display_mode)
        TRACE("Requested display settings match mode %ld\n", best);

    return best_display_mode;
}

/***********************************************************************
 *              display_get_mode
 *
 * A display's current mode as win32u is told it, without its position.
 */
static void display_get_mode(CGDirectDisplayID display_id, DEVMODEW *devmode)
{
    CGDisplayModeRef display_mode = CGDisplayCopyDisplayMode(display_id);
    struct display_notch notch;

    if (!display_mode) return;
    display_notch_init(&notch, display_id);
    display_mode_to_devmode_fields(display_id, display_mode, &notch, devmode);
    display_notch_free(&notch);
    if (retina_applies())
    {
        struct display_mode_descriptor *desc = create_original_display_mode_descriptor(display_id);
        if (display_mode_matches_descriptor(display_mode, desc))
        {
            devmode->dmPelsWidth *= 2;
            devmode->dmPelsHeight *= 2;
        }
        free_display_mode_descriptor(desc);
    }
    CFRelease(display_mode);
}

/***********************************************************************
 *              display_id_from_device_name
 *
 * MetalSharp: the display a win32u device name (\\.\DISPLAYn) is. win32u numbers the sources in the order
 * macdrv_UpdateDisplayDevices adds them, the primary one first: the same is done here.
 */
static CGDirectDisplayID display_id_from_device_name(const WCHAR *name)
{
    struct macdrv_gpu *gpus;
    struct macdrv_adapter *adapters;
    int gpu_count, adapter_count, g, a;
    UINT count = 0;
    BOOL has_primary = FALSE;
    CGDirectDisplayID ret = kCGNullDirectDisplay;

    if (macdrv_get_gpus(&gpus, &gpu_count)) return kCGNullDirectDisplay;
    for (g = 0; g < gpu_count && !ret; g++)
    {
        if (macdrv_get_adapters(gpus[g].id, &adapters, &adapter_count)) break;
        for (a = 0; a < adapter_count && !ret; a++)
        {
            UINT id = count + (has_primary ? 0 : 1);
            char buffer[CCHDEVICENAME];
            WCHAR nameW[CCHDEVICENAME];

            if (adapters[a].state_flags & DISPLAY_DEVICE_PRIMARY_DEVICE)
            {
                id = 0;
                has_primary = TRUE;
            }
            count++;
            snprintf(buffer, sizeof(buffer), "\\\\.\\DISPLAY%u", id + 1);
            asciiz_to_unicode(nameW, buffer);
            if (!wcsicmp(nameW, name)) ret = adapters[a].id;
        }
        macdrv_free_adapters(adapters);
    }
    macdrv_free_gpus(gpus);
    return ret;
}

/***********************************************************************
 *              ChangeDisplaySettings  (MACDRV.@)
 *
 */
LONG macdrv_ChangeDisplaySettings(LPDEVMODEW displays, LPCWSTR primary_name, HWND hwnd, DWORD flags, LPVOID lpvoid)
{
    LONG ret = DISP_CHANGE_SUCCESSFUL;
    DEVMODEW *mode;
    int bpp;
    CFArrayRef display_modes;
    struct display_mode_descriptor *desc;
    CGDisplayModeRef best_display_mode;

    TRACE("%p %s %p 0x%08x %p\n", displays, debugstr_w(primary_name), hwnd, flags, lpvoid);

    init_original_display_mode();

    bpp = get_default_bpp();

    for (mode = displays; mode->dmSize && !ret; mode = NEXT_DEVMODEW(mode))
    {
        DEVMODEW current = { .dmSize = sizeof(current) };
        CGDirectDisplayID display_id;
        struct display_notch notch;

        /* MetalSharp: each display's mode is set, not only the main one's. A mode for another display used to be
           skipped while the call succeeded, so a game told it had set "Display 2" to 1280x720 drew a 1280x720 box
           in the corner of a display still at its own size. */
        if (!wcsicmp(primary_name, mode->dmDeviceName)) display_id = CGMainDisplayID();
        else if (!(display_id = display_id_from_device_name(mode->dmDeviceName)))
        {
            WARN("no display for %s\n", debugstr_w(mode->dmDeviceName));
            ret = DISP_CHANGE_BADPARAM;
            break;
        }
        if (is_detached_mode(mode))
        {
            FIXME("Detaching adapters is currently unsupported.\n");
            ret = DISP_CHANGE_FAILED;
            break;
        }

        if (mode->dmBitsPerPel != bpp)
            TRACE("using default %d bpp instead of caller's request %d bpp\n", bpp, mode->dmBitsPerPel);

        TRACE("display %#x: looking for %dx%dx%dbpp @%d Hz", display_id, mode->dmPelsWidth, mode->dmPelsHeight,
              bpp, mode->dmDisplayFrequency);
        TRACE(" %sstretched", mode->dmDisplayFixedOutput == DMDFO_STRETCH ? "" : "un");
        TRACE(" %sinterlaced", mode->dmDisplayFlags & DM_INTERLACED ? "" : "non-");
        TRACE("\n");

        if (!(display_modes = copy_display_modes(display_id, FALSE)))
        {
            ret = DISP_CHANGE_FAILED;
            break;
        }
        desc = create_original_display_mode_descriptor(display_id);
        display_notch_init(&notch, display_id);

        if (!(best_display_mode = find_best_display_mode(display_id, mode, display_modes, bpp, desc, &notch)))
        {
            /* win32u passes every display's mode: one left as it is may be in a mode that isn't listed for
               setting (an unsafe one) */
            display_get_mode(display_id, &current);
            if (mode->dmPelsWidth == current.dmPelsWidth && mode->dmPelsHeight == current.dmPelsHeight &&
                mode->dmDisplayFrequency == current.dmDisplayFrequency)
                TRACE("display %#x stays in its current mode\n", display_id);
            else
            {
                ERR("No matching mode found %ux%ux%d @%u!\n", mode->dmPelsWidth, mode->dmPelsHeight,
                    bpp, mode->dmDisplayFrequency);
                ret = DISP_CHANGE_BADMODE;
            }
        }
        else if (!macdrv_set_display_mode(display_id, best_display_mode))
        {
            WARN("Failed to set display mode\n");
            ret = DISP_CHANGE_FAILED;
        }

        display_notch_free(&notch);
        free_display_mode_descriptor(desc);
        CFRelease(display_modes);
    }

    macdrv_reset_device_metrics();

    return ret;
}


static DEVMODEW *display_get_modes(CGDirectDisplayID display_id, int *modes_count)
{
    int default_bpp = get_default_bpp(), synth_count = 0, count, i, n;
    BOOL modes_has_8bpp = FALSE, modes_has_16bpp = FALSE, retina;
    struct display_mode_descriptor *desc;
    struct display_notch notch;
    DEVMODEW *devmodes;
    CFArrayRef modes;

    modes = copy_display_modes(display_id, TRUE);
    if (!modes)
        return NULL;

    count = CFArrayGetCount(modes);
    for (i = 0; i < count && !(modes_has_8bpp && modes_has_16bpp); i++)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        int bpp = display_mode_bits_per_pixel(mode);
        if (bpp == 8)
            modes_has_8bpp = TRUE;
        else if (bpp == 16)
            modes_has_16bpp = TRUE;
    }

    if (!(devmodes = calloc(count * 6, sizeof(DEVMODEW))))
    {
        CFRelease(modes);
        return NULL;
    }

    desc = create_original_display_mode_descriptor(display_id);
    retina = retina_applies();
    display_notch_init(&notch, display_id);
    for (i = 0; i < count; i++)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);

        memset(devmodes + i, 0, sizeof(*devmodes));
        devmodes[i].dmSize = sizeof(*devmodes);

        display_mode_to_devmode_fields(display_id, mode, &notch, devmodes + i);

        if (retina && display_mode_matches_descriptor(mode, desc))
        {
            devmodes[i].dmPelsWidth *= 2;
            devmodes[i].dmPelsHeight *= 2;
        }
    }
    free_display_mode_descriptor(desc);
    display_notch_free(&notch);

    /* MetalSharp: an N*1000/1001 Hz mode, listed at N-1 Hz, is listed at N Hz too unless the display has an N Hz mode
       of its own, as Windows lists them */
    for (i = 0, n = count; i < n; i++)
    {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        DWORD tv = tv_refresh(display_mode_refresh(display_id, mode));
        int j;

        if (!tv) continue;
        for (j = 0; j < count; j++)
        {
            if (devmodes[j].dmPelsWidth == devmodes[i].dmPelsWidth &&
                devmodes[j].dmPelsHeight == devmodes[i].dmPelsHeight &&
                devmodes[j].dmBitsPerPel == devmodes[i].dmBitsPerPel &&
                devmodes[j].dmDisplayFlags == devmodes[i].dmDisplayFlags &&
                devmodes[j].dmDisplayFixedOutput == devmodes[i].dmDisplayFixedOutput &&
                devmodes[j].dmDisplayFrequency == tv)
                break;
        }
        if (j < count) continue;
        devmodes[count] = devmodes[i];
        devmodes[count].dmDisplayFrequency = tv;
        count++;
    }

    for (i = 0; !modes_has_16bpp && i < count; i++)
    {
        /* We only synthesize modes from those having the default bpp. */
        if (devmodes[i].dmBitsPerPel != default_bpp) continue;
        devmodes[count + synth_count] = devmodes[i];
        devmodes[count + synth_count].dmBitsPerPel = 16;
        synth_count++;
    }

    for (i = 0; !modes_has_8bpp && i < count; i++)
    {
        /* We only synthesize modes from those having the default bpp. */
        if (devmodes[i].dmBitsPerPel != default_bpp) continue;
        devmodes[count + synth_count] = devmodes[i];
        devmodes[count + synth_count].dmBitsPerPel = 8;
        synth_count++;
    }

    CFRelease(modes);
    *modes_count = count + synth_count;
    return devmodes;
}

static void display_get_current_mode(struct macdrv_monitor *monitor, DEVMODEW *devmode)
{
    devmode->dmPosition.x = CGRectGetMinX(monitor->rc_monitor);
    devmode->dmPosition.y = CGRectGetMinY(monitor->rc_monitor);
    devmode->dmFields |= DM_POSITION;

    display_get_mode(monitor->id, devmode);
}

/***********************************************************************
 *              GetDeviceGammaRamp (MACDRV.@)
 */
UINT macdrv_GetDeviceGammaRamp(PHYSDEV dev, LPVOID ramp)
{
    BOOL ret = FALSE;
    DDGAMMARAMP *r = ramp;
    uint32_t mac_entries;
    int win_entries = ARRAY_SIZE(r->red);
    CGGammaValue *red, *green, *blue;
    CGError err;
    int win_entry;

    TRACE("dev %p ramp %p\n", dev, ramp);

    /* TODO: support displays other than the main one */
    mac_entries = CGDisplayGammaTableCapacity(CGMainDisplayID());
    red = malloc(mac_entries * sizeof(red[0]) * 3);
    if (!red)
        goto done;
    green = red + mac_entries;
    blue = green + mac_entries;

    err = CGGetDisplayTransferByTable(CGMainDisplayID(), mac_entries, red, green,
                                      blue, &mac_entries);
    if (err != kCGErrorSuccess)
    {
        WARN("failed to get Mac gamma table: %d\n", err);
        goto done;
    }

    if (mac_entries == win_entries)
    {
        for (win_entry = 0; win_entry < win_entries; win_entry++)
        {
            r->red[win_entry]   = red[win_entry]   * 65535 + 0.5;
            r->green[win_entry] = green[win_entry] * 65535 + 0.5;
            r->blue[win_entry]  = blue[win_entry]  * 65535 + 0.5;
        }
    }
    else
    {
        for (win_entry = 0; win_entry < win_entries; win_entry++)
        {
            double mac_pos = win_entry * (mac_entries - 1) / (double)(win_entries - 1);
            int mac_entry = mac_pos;
            double red_value, green_value, blue_value;

            if (mac_entry == mac_entries - 1)
            {
                red_value   = red[mac_entry];
                green_value = green[mac_entry];
                blue_value  = blue[mac_entry];
            }
            else
            {
                double distance = mac_pos - mac_entry;

                red_value   = red[mac_entry]   * (1 - distance) + red[mac_entry + 1]   * distance;
                green_value = green[mac_entry] * (1 - distance) + green[mac_entry + 1] * distance;
                blue_value  = blue[mac_entry]  * (1 - distance) + blue[mac_entry + 1]  * distance;
            }

            r->red[win_entry]   = red_value   * 65535 + 0.5;
            r->green[win_entry] = green_value * 65535 + 0.5;
            r->blue[win_entry]  = blue_value  * 65535 + 0.5;
        }
    }

    ret = TRUE;

done:
    free(red);
    return ret;
}

/***********************************************************************
 *              SetDeviceGammaRamp (MACDRV.@)
 */
UINT macdrv_SetDeviceGammaRamp(PHYSDEV dev, LPVOID ramp)
{
    DDGAMMARAMP *r = ramp;
    int win_entries = ARRAY_SIZE(r->red);
    CGGammaValue *red, *green, *blue;
    int i;
    CGError err = kCGErrorFailure;

    TRACE("dev %p ramp %p\n", dev, ramp);

    if (!allow_set_gamma)
    {
        TRACE("disallowed by registry setting\n");
        return FALSE;
    }

    red = malloc(win_entries * sizeof(red[0]) * 3);
    if (!red)
        goto done;
    green = red + win_entries;
    blue = green + win_entries;

    for (i = 0; i < win_entries; i++)
    {
        red[i]      = r->red[i] / 65535.0;
        green[i]    = r->green[i] / 65535.0;
        blue[i]     = r->blue[i] / 65535.0;
    }

    /* TODO: support displays other than the main one */
    err = CGSetDisplayTransferByTable(CGMainDisplayID(), win_entries, red, green, blue);
    if (err != kCGErrorSuccess)
        WARN("failed to set display gamma table: %d\n", err);

done:
    free(red);
    return (err == kCGErrorSuccess);
}

/***********************************************************************
 *              macdrv_displays_changed
 *
 * Handler for DISPLAYS_CHANGED events.
 */
void macdrv_displays_changed(const macdrv_event *event)
{
    HWND hwnd = NtUserGetDesktopWindow();

    /* MetalSharp: the displays changed (macOS or another process changed a mode, a display was plugged in or the lid
       closed): this process's desktop rectangle, screen size and Retina state are worked out again, as after a mode
       change it made itself. Upstream did this on WM_WINE_DESKTOP_RESIZED in every process until 7db10092d99. */
    macdrv_reset_device_metrics();
    check_retina_status();

    /* A system display change will get delivered to all GUI-attached threads,
       so the desktop-window-owning thread will get it and all others should
       ignore it.  A synthesized display change event due to activation
       will only get delivered to the activated process.  So, it needs to
       process it (by sending it to the desktop window). */
    if (event->displays_changed.activating ||
        NtUserGetWindowThread(hwnd, NULL) == GetCurrentThreadId())
        NtUserCallNoParam(NtUserCallNoParam_DisplayModeChanged);
}

/***********************************************************************
 *              GetVerticalBlank  (MACDRV.@)
 *
 * The sources are named after their CGDirectDisplayID.
 */
BOOL macdrv_GetVerticalBlank(const char *source, BOOL wait, UINT64 *elapsed, UINT64 *period)
{
    CGDirectDisplayID display_id;
    uint64_t elapsed_ns, period_ns;
    char *end;

    display_id = strtoul(source, &end, 16);
    if (*end || !macdrv_get_vertical_blank(display_id, wait, &elapsed_ns, &period_ns)) return FALSE;
    *elapsed = elapsed_ns / 100;
    *period = period_ns / 100;
    TRACE("%s wait %d: %llu ns into a period of %llu ns\n", debugstr_a(source), wait,
          (unsigned long long)elapsed_ns, (unsigned long long)period_ns);
    return TRUE;
}

UINT macdrv_UpdateDisplayDevices(const struct gdi_device_manager *device_manager, void *param)
{
    struct macdrv_adapter *adapters, *adapter;
    struct macdrv_monitor *monitors, *monitor;
    struct macdrv_gpu *gpus, *gpu;
    INT gpu_count, adapter_count, monitor_count, mode_count;
    DEVMODEW *modes;

    /* Initialize GPUs */
    if (macdrv_get_gpus(&gpus, &gpu_count))
    {
        ERR("could not get GPUs\n");
        return STATUS_UNSUCCESSFUL;
    }
    TRACE("GPU count: %d\n", gpu_count);

    for (gpu = gpus; gpu < gpus + gpu_count; gpu++)
    {
        struct pci_id pci_id =
        {
            .vendor = gpu->vendor_id,
            .device = gpu->device_id,
            .subsystem = gpu->subsys_id,
            .revision = gpu->revision_id,
        };
        device_manager->add_gpu(gpu->name, &pci_id, NULL, param);

        /* Initialize adapters */
        if (macdrv_get_adapters(gpu->id, &adapters, &adapter_count)) break;
        TRACE("GPU: %llx %s, adapter count: %d\n", gpu->id, debugstr_a(gpu->name), adapter_count);

        for (adapter = adapters; adapter < adapters + adapter_count; adapter++)
        {
            DEVMODEW current_mode = { .dmSize = sizeof(current_mode) };
            UINT dpi = NtUserGetSystemDpiForProcess( NULL );
            char buffer[32];

            snprintf( buffer, sizeof(buffer), "%04x", adapter->id );
            device_manager->add_source( buffer, adapter->state_flags, dpi, param );

            if (macdrv_get_monitors(adapter->id, &monitors, &monitor_count)) break;
            TRACE("adapter: %#x, monitor count: %d\n", adapter->id, monitor_count);

            /* Initialize monitors */
            for (monitor = monitors; monitor < monitors + monitor_count; monitor++)
            {
                CFDataRef edid = macdrv_copy_display_edid(monitor->id);
                struct gdi_monitor gdi_monitor =
                {
                    .rc_monitor = rect_from_cgrect(monitor->rc_monitor),
                    .rc_work = rect_from_cgrect(monitor->rc_work),
                    .edid_len = edid ? CFDataGetLength(edid) : 0,
                    .edid = edid ? (unsigned char *)CFDataGetBytePtr(edid) : NULL,
                    .hdr_enabled = monitor->hdr_enabled,
                };
                device_manager->add_monitor( &gdi_monitor, param );
                if (edid) CFRelease(edid);

                /* Get the current mode */
                if (monitor->id == adapter->id)
                    display_get_current_mode(monitor, &current_mode);
            }

            free(monitors);
            if (!(modes = display_get_modes(adapter->id, &mode_count))) break;
            device_manager->add_modes( &current_mode, mode_count, modes, param );
            free(modes);
        }

        macdrv_free_adapters(adapters);
    }

    macdrv_free_gpus(gpus);
    return STATUS_SUCCESS;
}
