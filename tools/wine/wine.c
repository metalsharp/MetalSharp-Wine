/*
 * Loader for Wine installed in the bin directory
 *
 * Copyright 2025 Alexandre Julliard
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

#include "config.h"

#include "../tools.h"

#include <dlfcn.h>

static const char *bindir;
static const char *libdir;

static void *try_dlopen( const char *path, struct strarray *errors )
{
    void *handle = dlopen( path, RTLD_NOW | RTLD_NODELETE );
    if (!handle) strarray_add( errors, xstrdup( dlerror() ) );
    return handle;
}

static void *load_ntdll(void)
{
    const char *arch_dir = get_arch_dir( get_default_target() );
    struct strarray dllpath, errors = empty_strarray;
    void *handle;

    if (bindir && strendswith( bindir, "/tools/wine" ) &&
        ((handle = try_dlopen( strmake( "%s/../../dlls/ntdll/ntdll.so", bindir ), &errors ))))
        return handle;

    if ((handle = try_dlopen( strmake( "%s/wine%s/ntdll.so", libdir, arch_dir ), &errors )))
        return handle;

    dllpath = strarray_frompath( getenv( "WINEDLLPATH" ));
    STRARRAY_FOR_EACH( dir, &dllpath )
    {
        if ((handle = try_dlopen( strmake( "%s%s/ntdll.so", dir, arch_dir ), &errors )))
            return handle;
        if ((handle = try_dlopen( strmake( "%s/ntdll.so", dir ), &errors )))
            return handle;
    }
    fprintf( stderr, "wine: could not load ntdll.so:\n" );
    STRARRAY_FOR_EACH( error, &errors ) fprintf( stderr, "  %s\n", error );
    exit(1);
}

#ifdef __APPLE__
#include <errno.h>
#include <unistd.h>

/* MetalSharp: wine -linuxhost runs the program on the Linux engine (lib/linuxhost: MetalSharp's Wine for x86-64 Linux,
 * which voile-lkd runs in native processes), for games whose anti-cheat supports Linux. Asked for by "-linuxhost" as
 * the first argument, by a Wine named wine-linuxhost (for callers that take only a Wine's path), or by
 * WINE_LINUXHOST=1. This execs the engine's front end, <libdir>/linuxhost/bin/linuxhost (or bin/linuxhost in
 * WINE_LINUXHOST_RUNTIME, another runtime), with the remaining arguments; nothing of this Wine starts. */
static void exec_linuxhost( int argc, char *argv[] )
{
    const char *runtime = getenv( "WINE_LINUXHOST_RUNTIME" ), *env = getenv( "WINE_LINUXHOST" );
    const char *name = argv[0] ? strrchr( argv[0], '/' ) : NULL;
    char *path, **args;
    int skip = 0, i, n;

    name = name ? name + 1 : argv[0];
    if (argc > 1 && !strcmp( argv[1], "-linuxhost" )) skip = 1;
    else if (!(name && !strcmp( name, "wine-linuxhost" )) && !(env && !strcmp( env, "1" ))) return;
    unsetenv( "WINE_LINUXHOST" );

    if (runtime && *runtime) path = strmake( "%s/bin/linuxhost", runtime );
    else if (libdir) path = strmake( "%s/linuxhost/bin/linuxhost", libdir );
    else path = NULL;
    if (!path || access( path, X_OK ))
    {
        fprintf( stderr, "wine: -linuxhost: this MetalSharp Wine has no Linux engine (lib/linuxhost)\n" );
        exit( 1 );
    }
    args = xmalloc( (argc + 1) * sizeof(*args) );
    args[0] = path;
    for (i = 1 + skip, n = 1; i < argc; i++) args[n++] = argv[i];
    args[n] = NULL;
    execv( path, args );
    fprintf( stderr, "wine: -linuxhost: cannot run %s: %s\n", path, strerror( errno ) );
    exit( 1 );
}
#endif

int main( int argc, char *argv[] )
{
    void (*init_func)(int, char **);

    bindir = get_bindir( argv[0] );
    libdir = get_libdir( bindir );
#ifdef __APPLE__
    exec_linuxhost( argc, argv );
#endif
    init_func = dlsym( load_ntdll(), "__wine_main" );
    if (init_func) init_func( argc, argv );

    fprintf( stderr, "wine: __wine_main function not found in ntdll.so\n" );
    exit(1);
}
