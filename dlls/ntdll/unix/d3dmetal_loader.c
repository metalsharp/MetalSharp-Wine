/*
 * D3DMetal runtime loader helpers
 *
 * WineForge-Internal: d3dmetal-runtime-loader-paths-v1.
 *
 * Copyright (C) 2026 Radim Vesely for WineForge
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

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "windef.h"
#include "unix_private.h"
#include "wine/debug.h"

#ifdef __APPLE__

WINE_DEFAULT_DEBUG_CHANNEL(module);

/* Apple's D3DMetal has arm64 code from Game Porting Toolkit 4.0 beta 4 on: its Windows side
 * (wine/aarch64-windows) is ARM64X, so that, as with Mullion, one DLL serves native ARM64 programs and x86_64
 * ones, whose own code FEX runs. its Unix side (wine/aarch64-unix) is external/libd3dshared.dylib under each
 * DLL's name. it has no 32-bit side. The libcrossarchitecture it comes with is another x86_64 emulator, which
 * runs a program's code in place of FEX when METALSHARP_CROSSARCHITECTURE=1 (load_arm64ec_module). */
static const char *const d3dmetal_module_names[] =
{
    "dxgi.dll",
    "d3d10.dll",
    "d3d11.dll",
    "d3d12.dll",
    "d3d12core.dll",
    "nvapi64.dll",
    "nvngx.dll",
    "nvngx-on-metalfx.dll",
};

/* <D3DMETAL_RUNTIME_DIR>/<format of name>, when it is there */
static char *d3dmetal_runtime_file( const char *dir, const char *name )
{
    const char *runtime_dir = getenv( "D3DMETAL_RUNTIME_DIR" );
    char *path;

    if (!runtime_dir || !runtime_dir[0]) return NULL;
    if (asprintf( &path, "%s/%s/%s", runtime_dir, dir, name ) == -1) return NULL;
    if (!access( path, R_OK )) return path;
    free( path );
    return NULL;
}

BOOL d3dmetal_runtime_available(void)
{
    static const char *const required_files[][2] =
    {
        { "external/D3DMetal.framework/Versions/A", "D3DMetal" },
        { "wine/aarch64-windows", "dxgi.dll" },
        { "wine/aarch64-windows", "d3d12.dll" },
        { "wine/aarch64-unix", "d3d12.so" },
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(required_files); i++)
    {
        char *path = d3dmetal_runtime_file( required_files[i][0], required_files[i][1] );

        if (!path) return FALSE;
        free( path );
    }
    return TRUE;
}

BOOL is_d3dmetal_module_name( const char *path )
{
    const char *name = strrchr( path, '/' );
    unsigned int i;

    name = name ? name + 1 : path;
    for (i = 0; i < ARRAY_SIZE(d3dmetal_module_names); i++)
        if (!strcasecmp( name, d3dmetal_module_names[i] )) return TRUE;
    return FALSE;
}

char *resolve_d3dmetal_pe_path( const char *module, USHORT machine )
{
    const char *name = strrchr( module, '/' );

    if (!d3dmetal_graphics_backend_enabled()) return NULL;
    /* x86_64 processes are ARM64EC here and search builtins as ARM64 */
    if (machine != IMAGE_FILE_MACHINE_AMD64 && machine != IMAGE_FILE_MACHINE_ARM64) return NULL;
    name = name ? name + 1 : module;
    /* NVIDIA's NGX, which DLSS games load, is D3DMetal's on MetalFX */
    if (!strcasecmp( name, "nvngx.dll" )) name = "nvngx-on-metalfx.dll";
    return d3dmetal_runtime_file( "wine/aarch64-windows", name );
}

/* the Unix side of a DLL of D3DMetal's, by the DLL's path or its .so's */
char *resolve_d3dmetal_unixlib_path( const char *path )
{
    const char *name = strrchr( path, '/' );
    char file[64], *ext;

    name = name ? name + 1 : path;
    if (strlen( name ) >= sizeof(file)) return NULL;
    strcpy( file, name );
    if (!(ext = strrchr( file, '.' ))) return NULL;
    *ext = 0;
    if (!strcasecmp( file, "nvngx" )) strcpy( file, "nvngx-on-metalfx" );
    strcat( file, ".so" );
    return d3dmetal_runtime_file( "wine/aarch64-unix", file );
}

/* Apple's x86_64 emulator, whatever the graphics backend. Its Unix side and CrossArchitecture.framework need
 * macOS 27: where they don't load there is no DLL either, and ntdll takes FEX. */
char *resolve_crossarchitecture_pe_path( const char *name )
{
    static BOOL fixed;
    char *unixlib;
    void *handle;

    if (strcasecmp( name, "libcrossarchitecture.dll" )) return NULL;
    if (!(unixlib = d3dmetal_runtime_file( "wine/aarch64-unix", "libcrossarchitecture.so" ))) return NULL;
    if (!(handle = dlopen( unixlib, RTLD_NOW ))) ERR( "failed to load %s: %s\n", debugstr_a(unixlib), dlerror() );
    free( unixlib );
#ifdef __aarch64__
    if (handle && !fixed)
    {
        void *func = dlsym( handle, "convert_to_x86_context" );
        Dl_info info;

        if (func && dladdr( func, &info )) fix_crossarchitecture_leak( info.dli_fbase );
        fixed = TRUE;
    }
#endif
    return handle ? d3dmetal_runtime_file( "wine/aarch64-windows", "libcrossarchitecture.dll" ) : NULL;
}

#endif
