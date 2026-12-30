/*
 * Copyright 2022 Daniel Lehman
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

#include <float.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "stdint.h"
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "icu.h"
#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(msvcp);

extern unsigned int __cdecl _Thrd_hardware_concurrency(void);

unsigned int __stdcall __std_parallel_algorithms_hw_threads(void)
{
    TRACE("()\n");
    return _Thrd_hardware_concurrency();
}

void __stdcall __std_bulk_submit_threadpool_work(PTP_WORK work, size_t count)
{
    TRACE("(%p %Iu)\n", work, count);
    while (count--)
        SubmitThreadpoolWork(work);
}

void __stdcall __std_close_threadpool_work(PTP_WORK work)
{
    TRACE("(%p)\n", work);
    return CloseThreadpoolWork(work);
}

PTP_WORK __stdcall __std_create_threadpool_work(PTP_WORK_CALLBACK callback, void *context,
                                                PTP_CALLBACK_ENVIRON environment)
{
    TRACE("(%p %p %p)\n", callback, context, environment);
    return CreateThreadpoolWork(callback, context, environment);
}

void __stdcall __std_submit_threadpool_work(PTP_WORK work)
{
    TRACE("(%p)\n", work);
    return SubmitThreadpoolWork(work);
}

void __stdcall __std_wait_for_threadpool_work_callbacks(PTP_WORK work, BOOL cancel)
{
    TRACE("(%p %d)\n", work, cancel);
    return WaitForThreadpoolWorkCallbacks(work, cancel);
}

void __stdcall __std_atomic_notify_one_direct(void *addr)
{
    TRACE("(%p)\n", addr);
    WakeByAddressSingle(addr);
}

void __stdcall __std_atomic_notify_all_direct(void *addr)
{
    TRACE("(%p)\n", addr);
    WakeByAddressAll(addr);
}

BOOL __stdcall __std_atomic_wait_direct(volatile void *addr, void *cmp,
                                        SIZE_T size, DWORD timeout)
{
    TRACE("(%p %p %Id %ld)\n", addr, cmp, size, timeout);
    return WaitOnAddress(addr, cmp, size, timeout);
}

void __stdcall __std_execution_wait_on_uchar(void *addr, unsigned char val)
{
    TRACE("(%p %d)\n", addr, val);
    WaitOnAddress(addr, &val, sizeof(val), INFINITE);
}

void __stdcall __std_execution_wake_by_address_all(void *addr)
{
    TRACE("(%p)\n", addr);
    WakeByAddressAll(addr);
}

typedef struct
{
    SRWLOCK srwlock;
} shared_mutex;

struct shared_mutex_elem
{
    struct list entry;
    int ref;
    void *ptr;
    shared_mutex mutex;
};

static CRITICAL_SECTION shared_mutex_cs;
static CRITICAL_SECTION_DEBUG shared_mutex_cs_debug =
{
    0, 0, &shared_mutex_cs,
    { &shared_mutex_cs_debug.ProcessLocksList, &shared_mutex_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": shared_mutex_cs") }
};
static CRITICAL_SECTION shared_mutex_cs = { &shared_mutex_cs_debug, -1, 0, 0, 0, 0 };
static struct list shared_mutex_list = LIST_INIT(shared_mutex_list);

/* shared_mutex_cs must be held by caller */
static struct shared_mutex_elem* find_shared_mutex(void *ptr)
{
    struct shared_mutex_elem *sme;

    LIST_FOR_EACH_ENTRY(sme, &shared_mutex_list, struct shared_mutex_elem, entry)
    {
        if (sme->ptr == ptr)
            return sme;
    }
    return NULL;
}

shared_mutex* __stdcall __std_acquire_shared_mutex_for_instance(void *ptr)
{
    struct shared_mutex_elem *sme;

    TRACE("(%p)\n", ptr);

    EnterCriticalSection(&shared_mutex_cs);
    sme = find_shared_mutex(ptr);
    if (sme)
    {
        sme->ref++;
        LeaveCriticalSection(&shared_mutex_cs);
        return &sme->mutex;
    }

    sme = malloc(sizeof(*sme));
    sme->ref = 1;
    sme->ptr = ptr;
    InitializeSRWLock(&sme->mutex.srwlock);
    list_add_head(&shared_mutex_list, &sme->entry);
    LeaveCriticalSection(&shared_mutex_cs);
    return &sme->mutex;
}

void __stdcall __std_release_shared_mutex_for_instance(void *ptr)
{
    struct shared_mutex_elem *sme;

    TRACE("(%p)\n", ptr);

    EnterCriticalSection(&shared_mutex_cs);
    sme = find_shared_mutex(ptr);
    if (!sme)
    {
        LeaveCriticalSection(&shared_mutex_cs);
        return;
    }

    sme->ref--;
    if (!sme->ref)
    {
        list_remove(&sme->entry);
        free(sme);
    }
    LeaveCriticalSection(&shared_mutex_cs);
}

void* __stdcall __std_calloc_crt(size_t count, size_t size)
{
    return calloc(count, size);
}

void __stdcall __std_free_crt(void *ptr)
{
    free(ptr);
}

enum tzdb_error
{
    TZDB_ERROR_SUCCESS,
    TZDB_ERROR_WIN,
    TZDB_ERROR_ICU,
};

struct tzdb_time_zones
{
    enum tzdb_error error;
    char *ver;
    unsigned int count;
    char **names;
    char **links;
};

struct tzdb_current_zone
{
    enum tzdb_error error;
    char *name;
};

struct tzdb_leap_second
{
    uint16_t year;
    uint16_t month;
    uint16_t day;
    uint16_t hour;
    uint16_t negative;
    uint16_t reserved;
};

/* times and durations are in milliseconds */
struct tzdb_sys_info
{
    enum tzdb_error error;
    double begin;
    double end;
    int32_t offset;
    int32_t save;
    char *abbrev;
};

static BOOL WINAPI load_icu(INIT_ONCE *once, void *param, void **context)
{
    return !!LoadLibraryExW(L"icu.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

/* icu.dll is large, so it is only loaded once a program asks for time zones */
static BOOL init_icu(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

    if (InitOnceExecuteOnce(&once, load_icu, NULL, NULL)) return TRUE;
    WARN("Failed to load icu.dll, error %lu.\n", GetLastError());
    return FALSE;
}

static char *strdup_utf8(const WCHAR *str, int len)
{
    int size = WideCharToMultiByte(CP_UTF8, 0, str, len, NULL, 0, NULL, NULL);
    char *ret;

    if (!(ret = malloc(size + 1))) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, str, len, ret, size, NULL, NULL);
    ret[size] = 0;
    return ret;
}

/* time zone IDs are at most 32 characters long in ICU */
#define MAX_ZONE_ID 128

static BOOL get_canonical_id(const WCHAR *id, int len, WCHAR *canonical, int *canonical_len)
{
    UErrorCode status = U_ZERO_ERROR;
    UBool system_id = FALSE;

    *canonical_len = ucal_getCanonicalTimeZoneID(id, len, canonical, MAX_ZONE_ID, &system_id, &status);
    return status <= U_ZERO_ERROR && system_id && *canonical_len < MAX_ZONE_ID;
}

void __stdcall __std_tzdb_delete_time_zones(struct tzdb_time_zones *z)
{
    unsigned int i;

    TRACE("(%p)\n", z);

    if (!z) return;
    for (i = 0; i < z->count; ++i)
    {
        if (z->names) free(z->names[i]);
        if (z->links) free(z->links[i]);
    }
    free(z->names);
    free(z->links);
    free(z);
}

struct tzdb_time_zones * __stdcall __std_tzdb_get_time_zones(void)
{
    UErrorCode status = U_ZERO_ERROR;
    WCHAR canonical[MAX_ZONE_ID];
    struct tzdb_time_zones *z;
    int count, len, canonical_len;
    UEnumeration *zones;
    const WCHAR *id;

    TRACE("()\n");

    if (!(z = calloc(1, sizeof(*z)))) return NULL;
    if (!init_icu())
    {
        z->error = TZDB_ERROR_WIN;
        return z;
    }

    z->ver = (char *)ucal_getTZDataVersion(&status);
    zones = ucal_openTimeZoneIDEnumeration(UCAL_ZONE_TYPE_ANY, NULL, NULL, &status);
    if (status > U_ZERO_ERROR)
    {
        WARN("Failed to enumerate time zones, status %d.\n", status);
        z->error = TZDB_ERROR_ICU;
        return z;
    }

    count = uenum_count(zones, &status);
    if (status > U_ZERO_ERROR) goto icu_error;
    z->names = calloc(count, sizeof(*z->names));
    z->links = calloc(count, sizeof(*z->links));
    if (!z->names || !z->links) goto no_memory;

    while (z->count < count && (id = uenum_unext(zones, &len, &status)))
    {
        if (!get_canonical_id(id, len, canonical, &canonical_len)) continue;
        if (!(z->names[z->count++] = strdup_utf8(id, len))) goto no_memory;
        if ((len != canonical_len || memcmp(id, canonical, len * sizeof(*id)))
                && !(z->links[z->count - 1] = strdup_utf8(canonical, canonical_len)))
            goto no_memory;
    }
    if (status > U_ZERO_ERROR) goto icu_error;

    uenum_close(zones);
    return z;

icu_error:
    WARN("Failed to enumerate time zones, status %d.\n", status);
    uenum_close(zones);
    z->error = TZDB_ERROR_ICU;
    return z;

no_memory:
    uenum_close(zones);
    __std_tzdb_delete_time_zones(z);
    return NULL;
}

struct tzdb_current_zone * __stdcall __std_tzdb_get_current_zone(void)
{
    UErrorCode status = U_ZERO_ERROR;
    struct tzdb_current_zone *c;
    WCHAR id[MAX_ZONE_ID];
    int len;

    TRACE("()\n");

    if (!(c = calloc(1, sizeof(*c)))) return NULL;
    if (!init_icu())
    {
        c->error = TZDB_ERROR_WIN;
        return c;
    }

    len = ucal_getDefaultTimeZone(id, ARRAY_SIZE(id), &status);
    if (status > U_ZERO_ERROR || len >= ARRAY_SIZE(id))
    {
        WARN("Failed to get the time zone, status %d.\n", status);
        c->error = TZDB_ERROR_ICU;
        return c;
    }

    if (!(c->name = strdup_utf8(id, len)))
    {
        free(c);
        return NULL;
    }
    return c;
}

void __stdcall __std_tzdb_delete_current_zone(struct tzdb_current_zone *c)
{
    TRACE("(%p)\n", c);

    if (!c) return;
    free(c->name);
    free(c);
}

/* Newer programs put a hint about the fields they need in name[len]. All fields are always set here. */
struct tzdb_sys_info * __stdcall __std_tzdb_get_sys_info(const char *name, size_t len, double time)
{
    WCHAR id[MAX_ZONE_ID], canonical[MAX_ZONE_ID], abbrev[64];
    UErrorCode status = U_ZERO_ERROR;
    struct tzdb_sys_info *info;
    int id_len = 0, ret;
    UCalendar *cal;

    TRACE("(%s %f)\n", debugstr_an(name, len), time);

    if (!(info = calloc(1, sizeof(*info)))) return NULL;
    if (!init_icu())
    {
        info->error = TZDB_ERROR_WIN;
        return info;
    }

    if (len < ARRAY_SIZE(id)) id_len = MultiByteToWideChar(CP_UTF8, 0, name, len, id, ARRAY_SIZE(id));
    /* ucal_open() takes unknown time zones as GMT */
    if (!id_len || !get_canonical_id(id, id_len, canonical, &ret))
    {
        WARN("Unknown time zone %s.\n", debugstr_an(name, len));
        info->error = TZDB_ERROR_ICU;
        return info;
    }

    cal = ucal_open(id, id_len, NULL, UCAL_DEFAULT, &status);
    if (status > U_ZERO_ERROR)
    {
        WARN("Failed to open a calendar, status %d.\n", status);
        info->error = TZDB_ERROR_ICU;
        return info;
    }

    ucal_setMillis(cal, time, &status);
    info->save = ucal_get(cal, UCAL_DST_OFFSET, &status);
    info->offset = ucal_get(cal, UCAL_ZONE_OFFSET, &status) + info->save;
    if (!ucal_getTimeZoneTransitionDate(cal, UCAL_TZ_TRANSITION_PREVIOUS_INCLUSIVE, &info->begin, &status))
        info->begin = -DBL_MAX;
    if (!ucal_getTimeZoneTransitionDate(cal, UCAL_TZ_TRANSITION_NEXT, &info->end, &status))
        info->end = DBL_MAX;
    ret = ucal_getTimeZoneDisplayName(cal, info->save ? UCAL_SHORT_DST : UCAL_SHORT_STANDARD, "en_US",
                                      abbrev, ARRAY_SIZE(abbrev), &status);
    ucal_close(cal);

    if (status > U_ZERO_ERROR || ret >= ARRAY_SIZE(abbrev))
    {
        WARN("Failed to get time zone information, status %d.\n", status);
        info->error = TZDB_ERROR_ICU;
        return info;
    }
    if (!(info->abbrev = strdup_utf8(abbrev, ret)))
    {
        free(info);
        return NULL;
    }
    return info;
}

void __stdcall __std_tzdb_delete_sys_info(struct tzdb_sys_info *info)
{
    TRACE("(%p)\n", info);

    if (!info) return;
    free(info->abbrev);
    free(info);
}

struct tzdb_leap_second * __stdcall __std_tzdb_get_leap_seconds(size_t prev_size, size_t *new_size)
{
    FIXME("(%#Ix %p) stub\n", prev_size, new_size);

    *new_size = 0;
    return NULL;
}

void __stdcall __std_tzdb_delete_leap_seconds(struct tzdb_leap_second *l)
{
    TRACE("(%p)\n", l);

    free(l);
}
