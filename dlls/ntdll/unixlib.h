/*
 * Ntdll Unix interface
 *
 * Copyright (C) 2020 Alexandre Julliard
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

#ifndef __NTDLL_UNIXLIB_H
#define __NTDLL_UNIXLIB_H

#include "wine/unixlib.h"

struct _DISPATCHER_CONTEXT;

struct wine_dbg_write_params
{
    const char  *str;
    unsigned int len;
};

struct wine_server_fd_to_handle_params
{
    int          fd;
    unsigned int access;
    unsigned int attributes;
    HANDLE      *handle;
};

struct wine_server_handle_to_fd_params
{
    HANDLE        handle;
    unsigned int  access;
    int          *unix_fd;
    unsigned int *options;
};

struct wine_spawnvp_params
{
    char       **argv;
    int          wait;
};

struct load_so_dll_params
{
    UNICODE_STRING              nt_name;
    void                      **module;
};

struct unwind_builtin_dll_params
{
    ULONG                       type;
    struct _DISPATCHER_CONTEXT *dispatch;
    CONTEXT                    *context;
};

struct wine_set_unix_env_params
{
    const char *name;
    const char *val;
};

struct compat_wine_nt_to_unix_file_name_params
{
    const OBJECT_ATTRIBUTES *attr;
    char *nameA;
    ULONG *size;
    unsigned int disposition;
};

/* __wine_qpc_arm64_info, exported by the ARM64EC ntdll: QueryPerformanceCounter as a function of the
 * counter register, which an emulator (FEX) evaluates in place of RtlQueryPerformanceCounter:
 * qpc = base_qpc + (cnt - base_cnt) * mult >> (shift64 ? 64 : 32). Its layout is FEX's WineQpcArm64Info. */
struct qpc_arm64_info
{
    UINT      version;   /* QPC_ARM64_INFO_VERSION */
    LONG      state;     /* QPC_ARM64_* */
    UINT      use_ecv;   /* read CNTVCTSS_EL0 rather than ISB + CNTVCT_EL0 */
    UINT      shift64;
    ULONGLONG base_cnt;
    ULONGLONG mult;
    LONGLONG  base_qpc;  /* only ever moves forward, while the rest stays as it was set up */
    LONG      probes;
};

#define QPC_ARM64_INFO_VERSION 1
#define QPC_ARM64_DISABLED     (-1)
#define QPC_ARM64_READY        2

enum ntdll_unix_funcs
{
    unix_load_so_dll,
    unix_unwind_builtin_dll,
    unix_wine_dbg_write,
    unix_wine_server_call,
    unix_wine_server_fd_to_handle,
    unix_wine_server_handle_to_fd,
    unix_wine_spawnvp,
    unix_system_time_precise,
    unix_wine_set_unix_env,
    unix_compat_wine_nt_to_unix_file_name,
};

extern unixlib_handle_t __wine_unixlib_handle;

#endif /* __NTDLL_UNIXLIB_H */
