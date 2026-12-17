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

#include <stdarg.h>
#include <stdlib.h>

#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winerror.h>
#include <ioringapi.h>

#include "wine/test.h"

static HRESULT (WINAPI *pBuildIoRingReadFile)(HIORING,IORING_HANDLE_REF,IORING_BUFFER_REF,UINT32,UINT64,UINT_PTR,
                                              IORING_SQE_FLAGS);
static HRESULT (WINAPI *pBuildIoRingRegisterBuffers)(HIORING,UINT32,const IORING_BUFFER_INFO *,UINT_PTR);
static HRESULT (WINAPI *pBuildIoRingRegisterFileHandles)(HIORING,UINT32,const HANDLE *,UINT_PTR);
static HRESULT (WINAPI *pCloseIoRing)(HIORING);
static HRESULT (WINAPI *pCreateIoRing)(IORING_VERSION,IORING_CREATE_FLAGS,UINT32,UINT32,HIORING *);
static HRESULT (WINAPI *pGetIoRingInfo)(HIORING,IORING_INFO *);
static BOOL    (WINAPI *pIsIoRingOpSupported)(HIORING,IORING_OP_CODE);
static HRESULT (WINAPI *pPopIoRingCompletion)(HIORING,IORING_CQE *);
static HRESULT (WINAPI *pQueryIoRingCapabilities)(IORING_CAPABILITIES *);
static HRESULT (WINAPI *pSetIoRingCompletionEvent)(HIORING,HANDLE);
static HRESULT (WINAPI *pSubmitIoRing)(HIORING,UINT32,UINT32,UINT32 *);

static void test_ioring_caps(void)
{
    IORING_CAPABILITIES caps;
    HRESULT hr;

    memset(&caps, 0xcc, sizeof(caps));
    hr = pQueryIoRingCapabilities(&caps);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(caps.MaxVersion >= IORING_VERSION_1, "got %d.\n", caps.MaxVersion);
    ok(caps.MaxSubmissionQueueSize, "got no submission queue.\n");
    ok(caps.MaxCompletionQueueSize >= caps.MaxSubmissionQueueSize, "got %u, %u.\n",
       caps.MaxSubmissionQueueSize, caps.MaxCompletionQueueSize);
}

static HRESULT pop_result(HIORING ring, UINT_PTR user_data, ULONG_PTR *information)
{
    IORING_CQE cqe;
    HRESULT hr;

    memset(&cqe, 0xcc, sizeof(cqe));
    hr = pPopIoRingCompletion(ring, &cqe);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(cqe.UserData == user_data, "got %#Ix, expected %#Ix.\n", cqe.UserData, user_data);
    if (information) *information = cqe.Information;
    return cqe.ResultCode;
}

static void test_ioring_read(DWORD file_flags)
{
    IORING_CREATE_FLAGS flags = {IORING_CREATE_REQUIRED_FLAGS_NONE, IORING_CREATE_ADVISORY_FLAGS_NONE};
    char path[MAX_PATH], data[256], buffer[256], buffer2[64];
    IORING_BUFFER_INFO buffers[2];
    IORING_HANDLE_REF file_ref;
    IORING_BUFFER_REF buf_ref;
    ULONG_PTR information;
    IORING_INFO info;
    HANDLE file, event;
    IORING_CQE cqe;
    UINT32 count;
    HIORING ring;
    HRESULT hr;
    DWORD size;
    BOOL ret;
    int i;

    for (i = 0; i < sizeof(data); i++) data[i] = i;
    GetTempPathA(sizeof(path), path);
    strcat(path, "ioring_test.dat");
    file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(file != INVALID_HANDLE_VALUE, "got error %lu.\n", GetLastError());
    ret = WriteFile(file, data, sizeof(data), &size, NULL);
    ok(ret && size == sizeof(data), "got %d, size %lu.\n", ret, size);
    CloseHandle(file);
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, file_flags, NULL);
    ok(file != INVALID_HANDLE_VALUE, "got error %lu.\n", GetLastError());

    ring = NULL;
    hr = pCreateIoRing(IORING_VERSION_1, flags, 8, 16, &ring);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(!!ring, "got no ring.\n");
    hr = pGetIoRingInfo(ring, &info);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(info.IoRingVersion == IORING_VERSION_1, "got %d.\n", info.IoRingVersion);
    ok(info.SubmissionQueueSize >= 8, "got %u.\n", info.SubmissionQueueSize);
    ok(info.CompletionQueueSize >= 16, "got %u.\n", info.CompletionQueueSize);
    ok(pIsIoRingOpSupported(ring, IORING_OP_READ), "read is not supported.\n");

    event = CreateEventA(NULL, FALSE, FALSE, NULL);
    hr = pSetIoRingCompletionEvent(ring, event);
    ok(hr == S_OK, "got %#lx.\n", hr);

    hr = pPopIoRingCompletion(ring, &cqe);
    ok(hr == S_FALSE, "got %#lx.\n", hr);

    /* plain handle and pointer; the second read goes past the end of the file, the third starts there */
    file_ref.Kind = IORING_REF_RAW;
    file_ref.Handle.Handle = file;
    buf_ref.Kind = IORING_REF_RAW;
    memset(buffer, 0xcc, sizeof(buffer));
    memset(buffer2, 0xcc, sizeof(buffer2));
    buf_ref.Buffer.Address = buffer;
    hr = pBuildIoRingReadFile(ring, file_ref, buf_ref, 100, 10, 1, IOSQE_FLAGS_NONE);
    ok(hr == S_OK, "got %#lx.\n", hr);
    buf_ref.Buffer.Address = buffer2;
    hr = pBuildIoRingReadFile(ring, file_ref, buf_ref, sizeof(buffer2), sizeof(data) - 16, 2, IOSQE_FLAGS_NONE);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pBuildIoRingReadFile(ring, file_ref, buf_ref, 16, sizeof(data), 3, IOSQE_FLAGS_NONE);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pPopIoRingCompletion(ring, &cqe);
    ok(hr == S_FALSE, "got %#lx.\n", hr);
    count = 0xdeadbeef;
    hr = pSubmitIoRing(ring, 3, INFINITE, &count);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(count == 3, "got %u.\n", count);
    ok(!WaitForSingleObject(event, 1000), "event is not signaled.\n");
    hr = pop_result(ring, 1, &information);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(information == 100, "got %Iu.\n", information);
    ok(!memcmp(buffer, data + 10, 100), "data does not match.\n");
    ok((BYTE)buffer[100] == 0xcc, "got %#x.\n", buffer[100]);
    hr = pop_result(ring, 2, &information);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(information == 16, "got %Iu.\n", information);
    ok(!memcmp(buffer2, data + sizeof(data) - 16, 16), "data does not match.\n");
    hr = pop_result(ring, 3, NULL);
    ok(FAILED(hr), "got %#lx.\n", hr);
    hr = pPopIoRingCompletion(ring, &cqe);
    ok(hr == S_FALSE, "got %#lx.\n", hr);

    /* registered handle and buffers */
    memset(buffer, 0xcc, sizeof(buffer));
    memset(buffer2, 0xcc, sizeof(buffer2));
    buffers[0].Address = buffer;
    buffers[0].Length = sizeof(buffer);
    buffers[1].Address = buffer2;
    buffers[1].Length = sizeof(buffer2);
    hr = pBuildIoRingRegisterFileHandles(ring, 1, &file, 4);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pBuildIoRingRegisterBuffers(ring, 2, buffers, 5);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pSubmitIoRing(ring, 2, INFINITE, NULL);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pop_result(ring, 4, NULL);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pop_result(ring, 5, NULL);
    ok(hr == S_OK, "got %#lx.\n", hr);
    file_ref.Kind = IORING_REF_REGISTERED;
    file_ref.Handle.Index = 0;
    buf_ref.Kind = IORING_REF_REGISTERED;
    buf_ref.Buffer.IndexAndOffset.BufferIndex = 1;
    buf_ref.Buffer.IndexAndOffset.Offset = 8;
    hr = pBuildIoRingReadFile(ring, file_ref, buf_ref, 32, 64, 6, IOSQE_FLAGS_NONE);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pSubmitIoRing(ring, 1, INFINITE, NULL);
    ok(hr == S_OK, "got %#lx.\n", hr);
    hr = pop_result(ring, 6, &information);
    ok(hr == S_OK, "got %#lx.\n", hr);
    ok(information == 32, "got %Iu.\n", information);
    ok((BYTE)buffer2[7] == 0xcc, "got %#x.\n", buffer2[7]);
    ok(!memcmp(buffer2 + 8, data + 64, 32), "data does not match.\n");
    ok((BYTE)buffer2[40] == 0xcc, "got %#x.\n", buffer2[40]);

    hr = pCloseIoRing(ring);
    ok(hr == S_OK, "got %#lx.\n", hr);
    CloseHandle(event);
    CloseHandle(file);
    DeleteFileA(path);
}

START_TEST(file)
{
    HMODULE hmod;

    hmod = LoadLibraryA("kernel32.dll");
#define X(f) p##f = (void *)GetProcAddress(hmod, #f)
    X(BuildIoRingReadFile);
    X(BuildIoRingRegisterBuffers);
    X(BuildIoRingRegisterFileHandles);
    X(CloseIoRing);
    X(CreateIoRing);
    X(GetIoRingInfo);
    X(IsIoRingOpSupported);
    X(PopIoRingCompletion);
    X(QueryIoRingCapabilities);
    X(SetIoRingCompletionEvent);
    X(SubmitIoRing);
#undef X

    if (!pCreateIoRing)
    {
        win_skip("I/O rings are not available, skipping tests.\n");
        return;
    }

    test_ioring_caps();
    test_ioring_read(0);
    test_ioring_read(FILE_FLAG_OVERLAPPED);
}
