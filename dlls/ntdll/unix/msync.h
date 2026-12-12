/*
 * msync client shared state
 * WineForge-Internal: msync-v6.
 *
 * Ported from WineForge's USync 6 (dlls/ntdll/unix/usync.h); MetalSharp Wine renamed it msync and modified it.
 *
 * Copyright (C) 2026 Radim Vesely
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_NTDLL_UNIX_MSYNC_H
#define __WINE_NTDLL_UNIX_MSYNC_H

#include <pthread.h>
#include "ntstatus.h"
#include "windef.h"

struct msync_fast_state
{
    int type;
    unsigned int access;
    unsigned int shm_idx;
    void *ptr;
    unsigned int generation;
};

/* One NtWaitFor*Object(s) call. Once an msync wait parks on its objects, closing a handle it waits on
 * first duplicates the handle into keep[], so the wait goes on with the object, as on Windows. */
struct msync_wait_ref
{
    struct msync_wait_ref *next;     /* parked waits, under the msync cache lock */
    struct msync_wait_ref *outer;    /* enclosing wait of this thread */
    const HANDLE *handles;           /* the caller's handles */
    DWORD count;
    BOOL parked;
    LONG kept;                       /* number of handles duplicated into keep[] */
    pthread_t owner;
    HANDLE parked_handles[MAXIMUM_WAIT_OBJECTS];
    HANDLE keep[MAXIMUM_WAIT_OBJECTS];
};

extern int do_msync(void);
extern void msync_wait_begin( struct msync_wait_ref *ref, DWORD count, const HANDLE *handles );
extern const HANDLE *msync_wait_handles( struct msync_wait_ref *ref, HANDLE *buffer );
extern LONG msync_wait_kept( struct msync_wait_ref *ref );
extern void msync_wait_end( struct msync_wait_ref *ref );
extern void msync_thread_exit(void);
extern void msync_mark_local_event( HANDLE handle );
extern void msync_mark_local_mutex( HANDLE handle );
extern void msync_mark_local_semaphore( HANDLE handle );
extern BOOL msync_handle_is_local_event( HANDLE handle );
extern BOOL msync_handle_is_local_mutex( HANDLE handle );
extern BOOL msync_handle_is_local_semaphore( HANDLE handle );
extern BOOL msync_get_cached_state( HANDLE handle, struct msync_fast_state *state );
extern void msync_cache_inproc_sync( HANDLE handle, int type, unsigned int access, unsigned int shm_idx, int fd );
extern void msync_drop_handle( HANDLE handle );
extern void msync_note_fallback( HANDLE handle, NTSTATUS status );
extern NTSTATUS msync_set_event( HANDLE handle, LONG *prev_state );
extern NTSTATUS msync_reset_event( HANDLE handle, LONG *prev_state );
extern NTSTATUS msync_query_event( HANDLE handle, EVENT_BASIC_INFORMATION *info );
extern NTSTATUS msync_wait_event( HANDLE handle, BOOLEAN alertable, const LARGE_INTEGER *timeout );
extern NTSTATUS msync_release_mutex( HANDLE handle, LONG *prev_count );
extern NTSTATUS msync_query_mutex( HANDLE handle, MUTANT_BASIC_INFORMATION *info );
extern NTSTATUS msync_wait_mutex( HANDLE handle, BOOLEAN alertable, const LARGE_INTEGER *timeout );
extern NTSTATUS msync_wait_multiple( DWORD count, const HANDLE *handles, WAIT_TYPE type,
                                       BOOLEAN alertable, const LARGE_INTEGER *timeout );
extern NTSTATUS msync_release_semaphore( HANDLE handle, ULONG count, ULONG *previous );
extern NTSTATUS msync_query_semaphore( HANDLE handle, SEMAPHORE_BASIC_INFORMATION *info );
extern NTSTATUS msync_wait_semaphore( HANDLE handle, BOOLEAN alertable, const LARGE_INTEGER *timeout );

#endif
