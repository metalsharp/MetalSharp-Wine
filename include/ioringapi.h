/*
 * Copyright (C) 2023 Paul Gofman for CodeWeavers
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

#ifndef __IORINGAPI_H_
#define __IORINGAPI_H_

#include <ntioring_x.h>

DECLARE_HANDLE(HIORING);

enum IORING_SQE_FLAGS
{
    IOSQE_FLAGS_NONE                = 0,
    IOSQE_FLAGS_DRAIN_PRECEDING_OPS = 0x00000001,
};
typedef enum IORING_SQE_FLAGS IORING_SQE_FLAGS;

enum IORING_CREATE_REQUIRED_FLAGS
{
    IORING_CREATE_REQUIRED_FLAGS_NONE = 0,
};
typedef enum IORING_CREATE_REQUIRED_FLAGS IORING_CREATE_REQUIRED_FLAGS;

enum IORING_CREATE_ADVISORY_FLAGS
{
    IORING_CREATE_ADVISORY_FLAGS_NONE       = 0,
    IORING_CREATE_SKIP_BUILDER_PARAM_CHECKS = 0x00000001,
};
typedef enum IORING_CREATE_ADVISORY_FLAGS IORING_CREATE_ADVISORY_FLAGS;

struct IORING_CREATE_FLAGS
{
    IORING_CREATE_REQUIRED_FLAGS Required;
    IORING_CREATE_ADVISORY_FLAGS Advisory;
};
typedef struct IORING_CREATE_FLAGS IORING_CREATE_FLAGS;

struct IORING_INFO
{
    IORING_VERSION      IoRingVersion;
    IORING_CREATE_FLAGS Flags;
    UINT32              SubmissionQueueSize;
    UINT32              CompletionQueueSize;
};
typedef struct IORING_INFO IORING_INFO;

enum IORING_REF_KIND
{
    IORING_REF_RAW,
    IORING_REF_REGISTERED,
};
typedef enum IORING_REF_KIND IORING_REF_KIND;

struct IORING_HANDLE_REF
{
    IORING_REF_KIND Kind;
    union
    {
        HANDLE Handle;
        UINT32 Index;
    } Handle;
};
typedef struct IORING_HANDLE_REF IORING_HANDLE_REF;

struct IORING_BUFFER_REF
{
    IORING_REF_KIND Kind;
    union
    {
        void                    *Address;
        IORING_REGISTERED_BUFFER IndexAndOffset;
    } Buffer;
};
typedef struct IORING_BUFFER_REF IORING_BUFFER_REF;

struct IORING_CQE
{
    UINT_PTR  UserData;
    HRESULT   ResultCode;
    ULONG_PTR Information;
};
typedef struct IORING_CQE IORING_CQE;

enum FILE_WRITE_FLAGS
{
    FILE_WRITE_FLAGS_NONE          = 0,
    FILE_WRITE_FLAGS_WRITE_THROUGH = 0x00000001,
};
typedef enum FILE_WRITE_FLAGS FILE_WRITE_FLAGS;

enum FILE_FLUSH_MODE
{
    FILE_FLUSH_DEFAULT = 0,
    FILE_FLUSH_DATA,
    FILE_FLUSH_MIN_METADATA,
    FILE_FLUSH_NO_SYNC,
};
typedef enum FILE_FLUSH_MODE FILE_FLUSH_MODE;

struct IORING_CAPABILITIES
{
    IORING_VERSION       MaxVersion;
    UINT32               MaxSubmissionQueueSize;
    UINT32               MaxCompletionQueueSize;
    IORING_FEATURE_FLAGS FeatureFlags;
};
typedef struct IORING_CAPABILITIES IORING_CAPABILITIES;

#ifdef __cplusplus
extern "C" {
#endif

HRESULT WINAPI BuildIoRingCancelRequest(HIORING ring, IORING_HANDLE_REF file, UINT_PTR op, UINT_PTR user_data);
HRESULT WINAPI BuildIoRingFlushFile(HIORING ring, IORING_HANDLE_REF file, FILE_FLUSH_MODE mode, UINT_PTR user_data,
                                    IORING_SQE_FLAGS flags);
HRESULT WINAPI BuildIoRingReadFile(HIORING ring, IORING_HANDLE_REF file, IORING_BUFFER_REF buffer, UINT32 size,
                                   UINT64 offset, UINT_PTR user_data, IORING_SQE_FLAGS flags);
HRESULT WINAPI BuildIoRingRegisterBuffers(HIORING ring, UINT32 count, const IORING_BUFFER_INFO *buffers,
                                          UINT_PTR user_data);
HRESULT WINAPI BuildIoRingRegisterFileHandles(HIORING ring, UINT32 count, const HANDLE *handles, UINT_PTR user_data);
HRESULT WINAPI BuildIoRingWriteFile(HIORING ring, IORING_HANDLE_REF file, IORING_BUFFER_REF buffer, UINT32 size,
                                    UINT64 offset, FILE_WRITE_FLAGS write_flags, UINT_PTR user_data,
                                    IORING_SQE_FLAGS flags);
HRESULT WINAPI CloseIoRing(HIORING ring);
HRESULT WINAPI CreateIoRing(IORING_VERSION version, IORING_CREATE_FLAGS flags, UINT32 submission_size,
                            UINT32 completion_size, HIORING *ring);
HRESULT WINAPI GetIoRingInfo(HIORING ring, IORING_INFO *info);
BOOL    WINAPI IsIoRingOpSupported(HIORING ring, IORING_OP_CODE op);
HRESULT WINAPI PopIoRingCompletion(HIORING ring, IORING_CQE *cqe);
HRESULT WINAPI QueryIoRingCapabilities(IORING_CAPABILITIES *caps);
HRESULT WINAPI SetIoRingCompletionEvent(HIORING ring, HANDLE event);
HRESULT WINAPI SubmitIoRing(HIORING ring, UINT32 wait_count, UINT32 timeout, UINT32 *submitted);

#ifdef __cplusplus
}
#endif
#endif
