/*
 * I/O rings
 *
 * Copyright 2026 the MetalSharp Wine contributors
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

/* This is the user mode emulation that Windows also has (IORING_FEATURE_UM_EMULATION): the operations of a ring run
 * one after the other in SubmitIoRing(), so all of them are complete when it returns. */

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "ioringapi.h"

#include "kernelbase.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(file);

#define IORING_MAGIC          0x474e4952  /* RING */
#define MAX_SUBMISSION_SIZE   0x10000
#define MAX_COMPLETION_SIZE   0x20000
#define MIN_QUEUE_SIZE        8

struct ioring_op
{
    IORING_OP_CODE    code;
    IORING_HANDLE_REF file;
    IORING_BUFFER_REF buffer;
    UINT32            size;    /* bytes to transfer, or number of entries to register */
    UINT32            flags;   /* FILE_WRITE_FLAGS or FILE_FLUSH_MODE */
    UINT64            offset;
    const void       *entries; /* handles or buffers to register, read when the operation runs */
    UINT_PTR          user_data;
};

struct ioring
{
    DWORD               magic;
    IORING_VERSION      version;
    IORING_CREATE_FLAGS flags;
    CRITICAL_SECTION    submit_cs;  /* held while operations run; protects the registered files and buffers */
    CRITICAL_SECTION    cs;         /* protects the two queues and the completion event */
    HANDLE              io_event;
    HANDLE              completion_event;
    struct ioring_op   *sq;
    UINT32              sq_size, sq_count;
    IORING_CQE         *cq;
    UINT32              cq_size, cq_head, cq_count;
    HANDLE             *files;
    UINT32              file_count;
    IORING_BUFFER_INFO *buffers;
    UINT32              buffer_count;
};

static struct ioring *get_ioring( HIORING handle )
{
    struct ioring *ring = (struct ioring *)handle;

    if (!ring || ring->magic != IORING_MAGIC) return NULL;
    return ring;
}

static HRESULT hresult_from_status( NTSTATUS status )
{
    return HRESULT_FROM_WIN32( RtlNtStatusToDosError( status ));
}

static UINT32 round_queue_size( UINT32 size )
{
    UINT32 ret = MIN_QUEUE_SIZE;

    while (ret < size) ret *= 2;
    return ret;
}

static BOOL is_op_supported( const struct ioring *ring, IORING_OP_CODE op )
{
    switch (op)
    {
    case IORING_OP_NOP:
    case IORING_OP_READ:
    case IORING_OP_REGISTER_FILES:
    case IORING_OP_REGISTER_BUFFERS:
    case IORING_OP_CANCEL:
        return TRUE;
    case IORING_OP_WRITE:
    case IORING_OP_FLUSH:
        return ring->version >= IORING_VERSION_3;
    default:
        return FALSE;
    }
}

static HRESULT queue_op( struct ioring *ring, const struct ioring_op *op )
{
    HRESULT hr = S_OK;

    if (!is_op_supported( ring, op->code )) return IORING_E_VERSION_NOT_SUPPORTED;

    RtlEnterCriticalSection( &ring->cs );
    if (ring->sq_count < ring->sq_size) ring->sq[ring->sq_count++] = *op;
    else hr = IORING_E_SUBMISSION_QUEUE_FULL;
    RtlLeaveCriticalSection( &ring->cs );
    return hr;
}

static NTSTATUS get_op_file( const struct ioring *ring, const struct ioring_op *op, HANDLE *file )
{
    if (op->file.Kind == IORING_REF_RAW) *file = op->file.Handle.Handle;
    else if (op->file.Handle.Index < ring->file_count) *file = ring->files[op->file.Handle.Index];
    else return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS get_op_buffer( const struct ioring *ring, const struct ioring_op *op, void **buffer )
{
    const IORING_REGISTERED_BUFFER *ref = &op->buffer.Buffer.IndexAndOffset;
    const IORING_BUFFER_INFO *info;

    if (op->buffer.Kind == IORING_REF_RAW)
    {
        *buffer = op->buffer.Buffer.Address;
        return STATUS_SUCCESS;
    }
    if (ref->BufferIndex >= ring->buffer_count) return STATUS_INVALID_PARAMETER;
    info = &ring->buffers[ref->BufferIndex];
    if (ref->Offset > info->Length || op->size > info->Length - ref->Offset) return STATUS_INVALID_PARAMETER;
    *buffer = (char *)info->Address + ref->Offset;
    return STATUS_SUCCESS;
}

/* replace a table of registered files or buffers */
static NTSTATUS register_entries( void **table, UINT32 *table_count, const void *entries, UINT32 count, SIZE_T size )
{
    void *new_table = NULL;

    if (count)
    {
        if (!(new_table = HeapAlloc( GetProcessHeap(), 0, count * size ))) return STATUS_NO_MEMORY;
        memcpy( new_table, entries, count * size );
    }
    HeapFree( GetProcessHeap(), 0, *table );
    *table = new_table;
    *table_count = count;
    return STATUS_SUCCESS;
}

static NTSTATUS run_op( struct ioring *ring, const struct ioring_op *op, ULONG_PTR *information )
{
    IO_STATUS_BLOCK io = {0};
    LARGE_INTEGER offset;
    NTSTATUS status;
    void *buffer;
    HANDLE file;

    *information = 0;
    offset.QuadPart = op->offset;

    switch (op->code)
    {
    case IORING_OP_READ:
    case IORING_OP_WRITE:
        if ((status = get_op_file( ring, op, &file ))) return status;
        if ((status = get_op_buffer( ring, op, &buffer ))) return status;
        if (op->code == IORING_OP_READ)
            status = NtReadFile( file, ring->io_event, NULL, NULL, &io, buffer, op->size, &offset, NULL );
        else
            status = NtWriteFile( file, ring->io_event, NULL, NULL, &io, buffer, op->size, &offset, NULL );
        if (status == STATUS_PENDING)
        {
            NtWaitForSingleObject( ring->io_event, FALSE, NULL );
            status = io.Status;
        }
        if (NT_ERROR(status)) return status;
        *information = io.Information;
        if (op->code == IORING_OP_WRITE && (op->flags & FILE_WRITE_FLAGS_WRITE_THROUGH))
            return NtFlushBuffersFile( file, &io );
        return STATUS_SUCCESS;

    case IORING_OP_FLUSH:
        if ((status = get_op_file( ring, op, &file ))) return status;
        return NtFlushBuffersFile( file, &io );

    case IORING_OP_REGISTER_FILES:
        return register_entries( (void **)&ring->files, &ring->file_count, op->entries, op->size,
                                 sizeof(*ring->files) );

    case IORING_OP_REGISTER_BUFFERS:
        return register_entries( (void **)&ring->buffers, &ring->buffer_count, op->entries, op->size,
                                 sizeof(*ring->buffers) );

    case IORING_OP_CANCEL:
        return STATUS_NOT_FOUND;  /* the operations before this one are complete */

    default:
        return STATUS_SUCCESS;
    }
}


/***********************************************************************
 *	QueryIoRingCapabilities   (kernelbase.@)
 */
HRESULT WINAPI QueryIoRingCapabilities( IORING_CAPABILITIES *caps )
{
    TRACE( "caps %p.\n", caps );

    if (!caps) return E_POINTER;
    caps->MaxVersion = IORING_VERSION_3;
    caps->MaxSubmissionQueueSize = MAX_SUBMISSION_SIZE;
    caps->MaxCompletionQueueSize = MAX_COMPLETION_SIZE;
    caps->FeatureFlags = IORING_FEATURE_UM_EMULATION | IORING_FEATURE_SET_COMPLETION_EVENT;
    return S_OK;
}


/***********************************************************************
 *	CreateIoRing   (kernelbase.@)
 */
HRESULT WINAPI CreateIoRing( IORING_VERSION version, IORING_CREATE_FLAGS flags, UINT32 submission_size,
                             UINT32 completion_size, HIORING *handle )
{
    struct ioring *ring;
    NTSTATUS status;

    TRACE( "version %d, flags %#x/%#x, submission_size %u, completion_size %u, handle %p.\n",
           version, flags.Required, flags.Advisory, submission_size, completion_size, handle );

    if (!handle) return E_POINTER;
    *handle = NULL;
    if (version != IORING_VERSION_1 && version != IORING_VERSION_2 && version != IORING_VERSION_3)
        return IORING_E_VERSION_NOT_SUPPORTED;
    if (flags.Required) return IORING_E_REQUIRED_FLAG_NOT_SUPPORTED;
    if (submission_size > MAX_SUBMISSION_SIZE) return IORING_E_SUBMISSION_QUEUE_TOO_BIG;
    if (completion_size > MAX_COMPLETION_SIZE) return IORING_E_COMPLETION_QUEUE_TOO_BIG;

    if (!(ring = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ring) ))) return E_OUTOFMEMORY;
    ring->version = version;
    ring->flags = flags;
    ring->sq_size = round_queue_size( submission_size );
    ring->cq_size = round_queue_size( max( completion_size, ring->sq_size ));
    ring->sq = HeapAlloc( GetProcessHeap(), 0, ring->sq_size * sizeof(*ring->sq) );
    ring->cq = HeapAlloc( GetProcessHeap(), 0, ring->cq_size * sizeof(*ring->cq) );
    if (!ring->sq || !ring->cq) status = STATUS_NO_MEMORY;
    else status = NtCreateEvent( &ring->io_event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE );
    if (status)
    {
        HeapFree( GetProcessHeap(), 0, ring->sq );
        HeapFree( GetProcessHeap(), 0, ring->cq );
        HeapFree( GetProcessHeap(), 0, ring );
        return hresult_from_status( status );
    }
    RtlInitializeCriticalSection( &ring->submit_cs );
    RtlInitializeCriticalSection( &ring->cs );
    ring->magic = IORING_MAGIC;
    *handle = (HIORING)ring;
    return S_OK;
}


/***********************************************************************
 *	CloseIoRing   (kernelbase.@)
 */
HRESULT WINAPI CloseIoRing( HIORING handle )
{
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p.\n", handle );

    if (!ring) return E_INVALIDARG;
    ring->magic = 0;
    RtlDeleteCriticalSection( &ring->submit_cs );
    RtlDeleteCriticalSection( &ring->cs );
    NtClose( ring->io_event );
    if (ring->completion_event) NtClose( ring->completion_event );
    HeapFree( GetProcessHeap(), 0, ring->files );
    HeapFree( GetProcessHeap(), 0, ring->buffers );
    HeapFree( GetProcessHeap(), 0, ring->sq );
    HeapFree( GetProcessHeap(), 0, ring->cq );
    HeapFree( GetProcessHeap(), 0, ring );
    return S_OK;
}


/***********************************************************************
 *	GetIoRingInfo   (kernelbase.@)
 */
HRESULT WINAPI GetIoRingInfo( HIORING handle, IORING_INFO *info )
{
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, info %p.\n", handle, info );

    if (!ring) return E_INVALIDARG;
    if (!info) return E_POINTER;
    info->IoRingVersion = ring->version;
    info->Flags = ring->flags;
    info->SubmissionQueueSize = ring->sq_size;
    info->CompletionQueueSize = ring->cq_size;
    return S_OK;
}


/***********************************************************************
 *	IsIoRingOpSupported   (kernelbase.@)
 */
BOOL WINAPI IsIoRingOpSupported( HIORING handle, IORING_OP_CODE op )
{
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, op %d.\n", handle, op );

    return ring && is_op_supported( ring, op );
}


/***********************************************************************
 *	SetIoRingCompletionEvent   (kernelbase.@)
 */
HRESULT WINAPI SetIoRingCompletionEvent( HIORING handle, HANDLE event )
{
    struct ioring *ring = get_ioring( handle );
    HANDLE old, copy = NULL;

    TRACE( "handle %p, event %p.\n", handle, event );

    if (!ring) return E_INVALIDARG;
    if (event && !DuplicateHandle( GetCurrentProcess(), event, GetCurrentProcess(), &copy, 0, FALSE,
                                   DUPLICATE_SAME_ACCESS ))
        return HRESULT_FROM_WIN32( GetLastError() );

    RtlEnterCriticalSection( &ring->cs );
    old = ring->completion_event;
    ring->completion_event = copy;
    if (copy && ring->cq_count) NtSetEvent( copy, NULL );
    RtlLeaveCriticalSection( &ring->cs );
    if (old) NtClose( old );
    return S_OK;
}


/***********************************************************************
 *	BuildIoRingReadFile   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingReadFile( HIORING handle, IORING_HANDLE_REF file, IORING_BUFFER_REF buffer, UINT32 size,
                                    UINT64 offset, UINT_PTR user_data, IORING_SQE_FLAGS flags )
{
    struct ioring_op op = { IORING_OP_READ, file, buffer, size, 0, offset, NULL, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, file %d/%p, buffer %d/%p, size %u, offset %s, user_data %#Ix, flags %#x.\n", handle,
           file.Kind, file.Handle.Handle, buffer.Kind, buffer.Buffer.Address, size, wine_dbgstr_longlong(offset),
           user_data, flags );

    if (!ring) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	BuildIoRingWriteFile   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingWriteFile( HIORING handle, IORING_HANDLE_REF file, IORING_BUFFER_REF buffer, UINT32 size,
                                     UINT64 offset, FILE_WRITE_FLAGS write_flags, UINT_PTR user_data,
                                     IORING_SQE_FLAGS flags )
{
    struct ioring_op op = { IORING_OP_WRITE, file, buffer, size, write_flags, offset, NULL, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, file %d/%p, buffer %d/%p, size %u, offset %s, write_flags %#x, user_data %#Ix, flags %#x.\n",
           handle, file.Kind, file.Handle.Handle, buffer.Kind, buffer.Buffer.Address, size,
           wine_dbgstr_longlong(offset), write_flags, user_data, flags );

    if (!ring) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	BuildIoRingFlushFile   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingFlushFile( HIORING handle, IORING_HANDLE_REF file, FILE_FLUSH_MODE mode,
                                     UINT_PTR user_data, IORING_SQE_FLAGS flags )
{
    struct ioring_op op = { IORING_OP_FLUSH, file, {0}, 0, mode, 0, NULL, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, file %d/%p, mode %d, user_data %#Ix, flags %#x.\n", handle, file.Kind, file.Handle.Handle,
           mode, user_data, flags );

    if (!ring) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	BuildIoRingCancelRequest   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingCancelRequest( HIORING handle, IORING_HANDLE_REF file, UINT_PTR cancel, UINT_PTR user_data )
{
    struct ioring_op op = { IORING_OP_CANCEL, file, {0}, 0, 0, 0, NULL, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, file %d/%p, cancel %#Ix, user_data %#Ix.\n", handle, file.Kind, file.Handle.Handle,
           cancel, user_data );

    if (!ring) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	BuildIoRingRegisterFileHandles   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingRegisterFileHandles( HIORING handle, UINT32 count, const HANDLE *handles,
                                               UINT_PTR user_data )
{
    struct ioring_op op = { IORING_OP_REGISTER_FILES, {0}, {0}, count, 0, 0, handles, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, count %u, handles %p, user_data %#Ix.\n", handle, count, handles, user_data );

    if (!ring || (count && !handles)) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	BuildIoRingRegisterBuffers   (kernelbase.@)
 */
HRESULT WINAPI BuildIoRingRegisterBuffers( HIORING handle, UINT32 count, const IORING_BUFFER_INFO *buffers,
                                           UINT_PTR user_data )
{
    struct ioring_op op = { IORING_OP_REGISTER_BUFFERS, {0}, {0}, count, 0, 0, buffers, user_data };
    struct ioring *ring = get_ioring( handle );

    TRACE( "handle %p, count %u, buffers %p, user_data %#Ix.\n", handle, count, buffers, user_data );

    if (!ring || (count && !buffers)) return E_INVALIDARG;
    return queue_op( ring, &op );
}


/***********************************************************************
 *	SubmitIoRing   (kernelbase.@)
 */
HRESULT WINAPI SubmitIoRing( HIORING handle, UINT32 wait_count, UINT32 timeout, UINT32 *submitted )
{
    struct ioring *ring = get_ioring( handle );
    UINT32 i, count;
    HRESULT hr = S_OK;

    TRACE( "handle %p, wait_count %u, timeout %u, submitted %p.\n", handle, wait_count, timeout, submitted );

    if (submitted) *submitted = 0;
    if (!ring) return E_INVALIDARG;

    RtlEnterCriticalSection( &ring->submit_cs );

    RtlEnterCriticalSection( &ring->cs );
    count = ring->sq_count;
    if (count > ring->cq_size - ring->cq_count)
    {
        hr = IORING_E_COMPLETION_QUEUE_TOO_FULL;
        count = 0;
    }
    RtlLeaveCriticalSection( &ring->cs );

    for (i = 0; i < count; i++)
    {
        struct ioring_op op = ring->sq[i];
        NTSTATUS status;
        IORING_CQE cqe;

        status = run_op( ring, &op, &cqe.Information );
        cqe.UserData = op.user_data;
        cqe.ResultCode = NT_ERROR(status) ? hresult_from_status( status ) : S_OK;
        TRACE( "op %d, user_data %#Ix: status %#lx, information %#Ix.\n", op.code, op.user_data, status,
               cqe.Information );

        RtlEnterCriticalSection( &ring->cs );
        ring->cq[(ring->cq_head + ring->cq_count) & (ring->cq_size - 1)] = cqe;
        if (!ring->cq_count++ && ring->completion_event) NtSetEvent( ring->completion_event, NULL );
        RtlLeaveCriticalSection( &ring->cs );
    }

    if (count)
    {
        RtlEnterCriticalSection( &ring->cs );
        ring->sq_count -= count;
        memmove( ring->sq, ring->sq + count, ring->sq_count * sizeof(*ring->sq) );
        RtlLeaveCriticalSection( &ring->cs );
    }

    RtlLeaveCriticalSection( &ring->submit_cs );

    if (submitted) *submitted = count;
    return hr;
}


/***********************************************************************
 *	PopIoRingCompletion   (kernelbase.@)
 */
HRESULT WINAPI PopIoRingCompletion( HIORING handle, IORING_CQE *cqe )
{
    struct ioring *ring = get_ioring( handle );
    HRESULT hr = S_FALSE;

    TRACE( "handle %p, cqe %p.\n", handle, cqe );

    if (!ring || !cqe) return E_INVALIDARG;

    RtlEnterCriticalSection( &ring->cs );
    if (ring->cq_count)
    {
        *cqe = ring->cq[ring->cq_head];
        ring->cq_head = (ring->cq_head + 1) & (ring->cq_size - 1);
        ring->cq_count--;
        hr = S_OK;
    }
    RtlLeaveCriticalSection( &ring->cs );
    return hr;
}
