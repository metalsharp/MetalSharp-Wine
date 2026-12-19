/*
 * Unix interface for loader functions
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

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dlfcn.h>
#ifdef HAVE_PWD_H
# include <pwd.h>
#endif
#ifdef HAVE_ELF_H
# include <elf.h>
#endif
#ifdef HAVE_LINK_H
# include <link.h>
#endif
#ifdef HAVE_SYS_AUXV_H
# include <sys/auxv.h>
#endif
#ifdef HAVE_SYS_RESOURCE_H
# include <sys/resource.h>
#endif
#include <limits.h>
#ifdef HAVE_SYS_SYSCTL_H
# include <sys/sysctl.h>
#endif
#ifdef __APPLE__
# include <CoreFoundation/CoreFoundation.h>
# define LoadResource MacLoadResource
# define GetCurrentThread MacGetCurrentThread
# include <CoreServices/CoreServices.h>
# undef LoadResource
# undef GetCurrentThread
# include <pthread.h>
# include <mach/mach.h>
# include <mach/mach_error.h>
# include <mach/mach_vm.h>
# include <mach-o/getsect.h>
# include <crt_externs.h>
# ifndef _POSIX_SPAWN_DISABLE_ASLR
#  define _POSIX_SPAWN_DISABLE_ASLR 0x0100
# endif
# define environ (*_NSGetEnviron())
#else
  extern char **environ;
#endif

#include "ntstatus.h"
#include "windef.h"
#include "winnt.h"
#include "winbase.h"
#include "winnls.h"
#include "winioctl.h"
#include "winternl.h"
#include "unix_private.h"
#include "wine/list.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(module);

#if (defined __i386__ || defined __x86_64__) && !defined __APPLE__
#define SO_DLLS_SUPPORTED
#endif

void *pDbgUiRemoteBreakin = NULL;
void *pKiRaiseUserExceptionDispatcher = NULL;
void *pKiUserExceptionDispatcher = NULL;
void *pKiUserApcDispatcher = NULL;
void *pKiUserCallbackDispatcher = NULL;
void *pKiUserEmulationDispatcher = NULL;
void *pLdrInitializeThunk = NULL;
void *pRtlUserThreadStart = NULL;
void *p__wine_ctrl_routine = NULL;
SYSTEM_DLL_INIT_BLOCK *pLdrSystemDllInitBlock = NULL;

#ifdef __GNUC__
static void fatal_error( const char *err, ... ) __attribute__((noreturn, format(printf,1,2)));
#endif

static const char *bin_dir;
static const char *dll_dir;
static const char *ntdll_dir;
static const char *alt_build_dir;
static SIZE_T dll_path_maxlen;

const char *home_dir = NULL;
const char *data_dir = NULL;
const char *build_dir = NULL;
const char *config_dir = NULL;
const char *wineloader = NULL;
const char **dll_paths = NULL;
const char **system_dll_paths = NULL;
const char *user_name = NULL;
void *main_module = NULL;
SECTION_IMAGE_INFORMATION main_image_info = { NULL };

/* die on a fatal error; use only during initialization */
static void fatal_error( const char *err, ... )
{
    va_list args;

    va_start( args, err );
    fprintf( stderr, "wine: " );
    vfprintf( stderr, err, args );
    va_end( args );
    exit(1);
}

static void set_max_limit( int limit )
{
    struct rlimit rlimit;

    if (!getrlimit( limit, &rlimit ))
    {
        rlimit.rlim_cur = rlimit.rlim_max;
        if (!setrlimit( limit, &rlimit )) return;
#ifdef __APPLE__
        if (limit == RLIMIT_NOFILE)
        {
            /* macOS before Big Sur fails if rlim_max is larger than maxfilesperproc */
            unsigned int nlimit = 0;
            size_t size = sizeof(nlimit);
            sysctlbyname("kern.maxfilesperproc", &nlimit, &size, NULL, 0);
            rlimit.rlim_cur = max( nlimit, OPEN_MAX );
            if (!setrlimit( RLIMIT_NOFILE, &rlimit )) return;
        }
#endif
        WARN("Failed to raise limit %d\n", limit);
    }
}

/* canonicalize path and return its directory name */
static char *realpath_dirname( const char *name )
{
    char *p, *fullpath = realpath( name, NULL );

    if (fullpath)
    {
        p = strrchr( fullpath, '/' );
        if (p == fullpath) p++;
        if (p) *p = 0;
    }
    return fullpath;
}

/* if string ends with tail, remove it */
static char *remove_tail( const char *str, const char *tail )
{
    size_t len = strlen( str );
    size_t tail_len = strlen( tail );
    char *ret;

    if (len < tail_len) return NULL;
    if (strcmp( str + len - tail_len, tail )) return NULL;
    ret = malloc( len - tail_len + 1 );
    memcpy( ret, str, len - tail_len );
    ret[len - tail_len] = 0;
    return ret;
}

/* build a path from the specified dir and name */
static char *build_path( const char *dir, const char *name )
{
    size_t len = strlen( dir );
    char *ret = malloc( len + strlen( name ) + 2 );

    if (len)
    {
        memcpy( ret, dir, len );
        if (ret[len - 1] != '/') ret[len++] = '/';
        if (name[0] == '/') name++;
    }
    strcpy( ret + len, name );
    return ret;
}

/* build a path with the relative dir from 'from' to 'dest' appended to base */
static char *build_relative_path( const char *base, const char *from, const char *dest )
{
    const char *start;
    char *ret;
    unsigned int dotdots = 0;

    for (;;)
    {
        while (*from == '/') from++;
        while (*dest == '/') dest++;
        start = dest;  /* save start of next path element */
        if (!*from) break;

        while (*from && *from != '/' && *from == *dest) { from++; dest++; }
        if ((!*from || *from == '/') && (!*dest || *dest == '/')) continue;

        do  /* count remaining elements in 'from' */
        {
            dotdots++;
            while (*from && *from != '/') from++;
            while (*from == '/') from++;
        }
        while (*from);
        break;
    }

    ret = malloc( strlen(base) + 3 * dotdots + strlen(start) + 2 );
    strcpy( ret, base );
    while (dotdots--) strcat( ret, "/.." );

    if (!start[0]) return ret;
    strcat( ret, "/" );
    strcat( ret, start );
    return ret;
}

/* build a path to a binary and exec it */
static int build_path_and_exec( pid_t *pid, const char *dir, const char *name, char **argv )
{
    int ret;

    argv[0] = build_path( dir, name );
    ret = posix_spawn( pid, argv[0], NULL, NULL, argv, environ );
    free( argv[0] );
    return ret;
}


static const char *get_so_dir( WORD machine )
{
    switch (machine)
    {
    case IMAGE_FILE_MACHINE_I386:  return "/i386-unix";
    case IMAGE_FILE_MACHINE_AMD64: return "/x86_64-unix";
    case IMAGE_FILE_MACHINE_ARMNT: return "/arm-unix";
    case IMAGE_FILE_MACHINE_ARM64: return "/aarch64-unix";
    default: return "";
    }
}

static const char *get_pe_dir( WORD machine )
{
    switch(machine)
    {
    case IMAGE_FILE_MACHINE_I386:  return "/i386-windows";
    case IMAGE_FILE_MACHINE_AMD64: return "/x86_64-windows";
    case IMAGE_FILE_MACHINE_ARMNT: return "/arm-windows";
    case IMAGE_FILE_MACHINE_ARM64: return "/aarch64-windows";
    default: return "";
    }
}

static WORD get_alt_machine( WORD machine )
{
    switch (machine)
    {
    case IMAGE_FILE_MACHINE_I386:  return IMAGE_FILE_MACHINE_AMD64;
    case IMAGE_FILE_MACHINE_AMD64: return IMAGE_FILE_MACHINE_I386;
    case IMAGE_FILE_MACHINE_ARMNT: return IMAGE_FILE_MACHINE_ARM64;
    case IMAGE_FILE_MACHINE_ARM64: return IMAGE_FILE_MACHINE_ARMNT;
    default: return machine;
    }
}

static void set_dll_path(void)
{
    char *p, *path = getenv( "WINEDLLPATH" );
    /* Proton: the BattlEye runtime, whose bridge DLLs are loaded as builtins */
    char *be_runtime = getenv( "PROTON_BATTLEYE_RUNTIME" );
    int i, count = 0;

#ifdef __APPLE__
    /* a relocatable bundle's own Vulkan driver and GStreamer plugins, unless the environment
     * already chooses. The driver is MoltenVK, or KosmicKrisp (Mesa's) with SharpVK_Switch=1 */
    if (dll_dir)
    {
        const char *sharpvk = getenv( "SharpVK_Switch" );
        const struct { const char *var, *path; } bundled[] =
        {
            { "VK_DRIVER_FILES",            sharpvk && !strcmp( sharpvk, "1" )
                                            ? "../../share/vulkan/icd.d/kosmickrisp_icd.json"
                                            : "../../share/vulkan/icd.d/MoltenVK_icd.json" },
            { "GST_PLUGIN_SYSTEM_PATH_1_0", "../gstreamer-1.0" },
            { "GST_PLUGIN_SCANNER_1_0",     "../../libexec/gstreamer-1.0/gst-plugin-scanner" },
        };
        char *value;

        for (i = 0; i < ARRAY_SIZE(bundled); i++)
        {
            if (getenv( bundled[i].var ) || asprintf( &value, "%s/%s", dll_dir, bundled[i].path ) == -1) continue;
            if (!access( value, R_OK )) setenv( bundled[i].var, value, 0 );
            free( value );
        }
        if (!getenv( "VK_DRIVER_FILES" ) && sharpvk && !strcmp( sharpvk, "1" ) &&
            asprintf( &value, "%s/../../share/vulkan/icd.d/MoltenVK_icd.json", dll_dir ) != -1)
        {
            ERR( "SharpVK_Switch=1, but this bundle has no KosmicKrisp: using MoltenVK\n" );
            if (!access( value, R_OK )) setenv( "VK_DRIVER_FILES", value, 0 );
            free( value );
        }
    }
    /* MoltenVK logs its whole feature list at info level on every instance; keep errors only */
    setenv( "MVK_CONFIG_LOG_LEVEL", "1", 0 );

    /* default to the WFDXCompat launcher runtime bundled next to Wine's own modules */
    if (!getenv( "WFDXCOMPAT_RUNTIME_DIR" ) && dll_dir)
    {
        char *runtime, *check;

        if (asprintf( &runtime, "%s/../wfdxcompat", dll_dir ) != -1)
        {
            if (asprintf( &check, "%s/aarch64-windows/wfdx-launchers-v1.dll", runtime ) != -1)
            {
                if (!access( check, R_OK )) setenv( "WFDXCOMPAT_RUNTIME_DIR", runtime, 0 );
                free( check );
            }
            free( runtime );
        }
    }

    /* default to the D3DMetal runtime bundled with the app */
    if (!getenv( "D3DMETAL_RUNTIME_DIR" ) && dll_dir)
    {
        char *runtime, *real = NULL;

        if (asprintf( &runtime, "%s/../../share/metalsharp/runtime/d3dmetal-gptk4-beta4", dll_dir ) != -1)
        {
            if ((real = realpath( runtime, NULL ))) setenv( "D3DMETAL_RUNTIME_DIR", real, 0 );
            free( real );
            free( runtime );
        }
    }

    /* default to the Mullion (DXMT) runtime bundled next to Wine's own modules */
    if (!getenv( "DXMT_RUNTIME_DIR" ) && dll_dir)
    {
        char *runtime, *check;

        if (asprintf( &runtime, "%s/../mullion", dll_dir ) != -1)
        {
            if (asprintf( &check, "%s/aarch64-unix/winemetal.so", runtime ) != -1)
            {
                if (!access( check, R_OK )) setenv( "DXMT_RUNTIME_DIR", runtime, 0 );
                free( check );
            }
            free( runtime );
        }
    }
#endif

    if (path) for (p = path, count = 1; *p; p++) if (*p == ':') count++;

    if (be_runtime) count += 2;

    dll_paths = malloc( (count + 2) * sizeof(*dll_paths) );
    count = 0;

    if (!build_dir) dll_paths[count++] = dll_dir;

    if (path)
    {
        path = strdup(path);
        for (p = strtok( path, ":" ); p; p = strtok( NULL, ":" )) dll_paths[count++] = strdup( p );
        free( path );
    }

    if (be_runtime)
    {
        if (asprintf( &p, "%s/v1/lib/wine/", be_runtime ) != -1) dll_paths[count++] = p;
        if (asprintf( &p, "%s/v1/lib64/wine/", be_runtime ) != -1) dll_paths[count++] = p;
    }

    for (i = 0; i < count; i++) dll_path_maxlen = max( dll_path_maxlen, strlen(dll_paths[i]) );
    dll_paths[count] = NULL;
}


static void set_system_dll_path(void)
{
    const char *p, *path = SYSTEMDLLPATH;
    int count = 0;

    if (path && *path) for (p = path, count = 1; *p; p++) if (*p == ':') count++;

    system_dll_paths = malloc( (count + 1) * sizeof(*system_dll_paths) );
    count = 0;

    if (path && *path)
    {
        char *path_copy = strdup(path);
        for (p = strtok( path_copy, ":" ); p; p = strtok( NULL, ":" ))
            system_dll_paths[count++] = strdup( p );
        free( path_copy );
    }
    system_dll_paths[count] = NULL;
}


static void set_home_dir(void)
{
    const char *home = getenv( "HOME" );
    const char *name = getenv( "USER" );
    const char *p;

    if (!home || !name)
    {
        struct passwd *pwd = getpwuid( getuid() );
        if (pwd)
        {
            if (!home) home = pwd->pw_dir;
            if (!name) name = pwd->pw_name;
        }
        if (!name) name = "wine";
    }
    if ((p = strrchr( name, '/' ))) name = p + 1;
    if ((p = strrchr( name, '\\' ))) name = p + 1;
    home_dir = strdup( home );
    user_name = strdup( name );
}


static void set_config_dir(void)
{
    char *p, *dir;
    const char *prefix = getenv( "WINEPREFIX" );

    if (prefix)
    {
        if (prefix[0] != '/')
            fatal_error( "invalid directory %s in WINEPREFIX: not an absolute path\n", prefix );
        config_dir = dir = strdup( prefix );
        for (p = dir + strlen(dir) - 1; p > dir && *p == '/'; p--) *p = 0;
    }
    else
    {
        if (!home_dir) fatal_error( "could not determine your home directory\n" );
        if (home_dir[0] != '/') fatal_error( "the home directory %s is not an absolute path\n", home_dir );
        config_dir = build_path( home_dir, ".wine" );
    }
}

static void init_paths(void)
{
    Dl_info info;

    if (!dladdr( init_paths, &info ) || !(ntdll_dir = realpath_dirname( info.dli_fname )))
        fatal_error( "cannot get path to ntdll.so\n" );

    if ((build_dir = remove_tail( ntdll_dir, "/dlls/ntdll" )))
    {
        wineloader = build_path( build_dir, "loader/wine" );
        alt_build_dir = realpath_dirname( build_path( build_dir, "loader-wow64" ));
    }
    else
    {
        if (!(dll_dir = remove_tail( ntdll_dir, get_so_dir(current_machine) ))) dll_dir = ntdll_dir;
        bin_dir = build_relative_path( dll_dir, LIBDIR "/wine", BINDIR );
        data_dir = build_relative_path( dll_dir, LIBDIR "/wine", DATADIR "/wine" );
        wineloader = build_path( ntdll_dir, "wine" );
#ifdef __APPLE__
        /* A signed app ships the loader as a bundle of its own (wine.app next to ntdll.so): its
         * restricted entitlements (4K pages) are only granted under a provisioning profile, and
         * macOS only finds one embedded in the executable's bundle. */
        {
            char *bundle_loader = build_path( ntdll_dir, "wine.app/Contents/MacOS/wine" );
            if (!access( bundle_loader, X_OK )) wineloader = bundle_loader;
            else free( bundle_loader );
        }
#endif
    }

    set_dll_path();
    set_system_dll_path();
    set_home_dir();
    set_config_dir();
}


/***********************************************************************
 *           get_alternate_wineloader
 */
char *get_alternate_wineloader( WORD machine )
{
    const char *arch;
    BOOL force_wow64 = (arch = getenv( "WINEARCH" )) && !strcmp( arch, "wow64" );
    char *ret = NULL;

    if (is_win64)
    {
        if (force_wow64) return NULL;
        if (machine != get_alt_machine( current_machine )) return NULL;
    }
    else
    {
        if (!force_wow64 && machine == current_machine) return NULL;
        machine = get_alt_machine( current_machine );
    }

    if (!build_dir)
        asprintf( &ret, "%s%s/wine", dll_dir, get_so_dir( machine ));
    else if (alt_build_dir)
        asprintf( &ret, "%s/loader/wine", alt_build_dir );

    return ret;
}


#if defined(__APPLE__) && defined(__aarch64__)
/* With the cross-architecture entitlement, PAGEZERO is an ordinary no-access reservation starting
 * below 64K instead of a hard limit. virtual_init() records it before releasing that reservation
 * (see release_low_pagezero()), which also covers children forked after it. */
static BOOL has_cross_arch_entitlement(void)
{
    mach_vm_address_t address = 0x10000;
    mach_vm_size_t size;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t dummy_object_name = MACH_PORT_NULL;

    if (cross_arch_entitled) return TRUE;
    if (mach_vm_region( mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64,
                        (vm_region_info_t)&info, &count, &dummy_object_name ))
        return FALSE;
    return address <= 0x10000 && address + size > 0x100000000 && !info.protection && !info.max_protection;
}
#endif

static void preloader_exec( char **argv )
{
#ifdef HAVE_WINE_PRELOADER
    asprintf( &argv[0], "%s-preloader", argv[1] );
#ifdef __APPLE__
    {
        posix_spawnattr_t attr;
        posix_spawnattr_init( &attr );
        posix_spawnattr_setflags( &attr, POSIX_SPAWN_SETEXEC | _POSIX_SPAWN_DISABLE_ASLR );
        posix_spawn( NULL, argv[0], NULL, &attr, argv, *_NSGetEnviron() );
        posix_spawnattr_destroy( &attr );
    }
#endif
    execv( argv[0], argv );
    free( argv[0] );
#endif
#if defined(__APPLE__) && defined(__aarch64__)
    /* Windows has 4K pages; macOS 26 can run a process with them, which avoids all 16K page
     * emulation. It requires the cross-architecture entitlement: without it the kernel kills the
     * process during the exec, so it is the default only when this process is entitled (the
     * loaders are signed together). WINE_4K_PAGES=0/1 overrides. */
    if (__builtin_available( macOS 26.0, * ))
    {
        const char *use4k = getenv( "WINE_4K_PAGES" );
        if (use4k ? atoi( use4k ) : has_cross_arch_entitlement())
        {
            posix_spawnattr_t attr;
            int err;

            posix_spawnattr_init( &attr );
            posix_spawnattr_setflags( &attr, POSIX_SPAWN_SETEXEC );
            if (!posix_spawnattr_set_4k_page_size_np( &attr ))
            {
                err = posix_spawn( NULL, argv[1], NULL, &attr, argv + 1, *_NSGetEnviron() );
                TRACE( "4K page spawn of %s failed: %s\n", argv[1], strerror( err ));
            }
            posix_spawnattr_destroy( &attr );
        }
    }
#endif
    execv( argv[1], argv + 1 );
}

/* exec the appropriate wine loader for the specified machine */
static NTSTATUS loader_exec( char **argv, WORD machine )
{
    static char noexec[] = "WINELOADERNOEXEC=1";

    putenv( noexec );

    if (((argv[1] = get_alternate_wineloader( machine )))) preloader_exec( argv );

    argv[1] = strdup( wineloader );
    preloader_exec( argv );
    return STATUS_INVALID_IMAGE_FORMAT;
}


/***********************************************************************
 *           exec_wineloader
 *
 * argv[0] and argv[1] must be reserved for the preloader and loader respectively.
 */
NTSTATUS exec_wineloader( char **argv, int socketfd, const struct pe_image_info *pe_info )
{
    WORD machine = pe_info->machine;
    char preloader_reserve[64], socket_env[64];

    if (pe_info->image_flags & IMAGE_FLAGS_ComPlusNativeReady)
        machine = is_machine_64bit( native_machine ) ? IMAGE_FILE_MACHINE_AMD64 : native_machine;

    signal( SIGPIPE, SIG_DFL );

    snprintf( socket_env, sizeof(socket_env), "WINESERVERSOCKET=%u", socketfd );
    putenv( socket_env );

    if (!is_machine_64bit( pe_info->machine ) && pe_info->base && !pe_info->wine_fakedll)
    {
        snprintf( preloader_reserve, sizeof(preloader_reserve), "WINEPRELOADRESERVE=%x-%x",
                  (UINT)pe_info->base, (UINT)(pe_info->base + pe_info->map_size) );
        putenv( preloader_reserve );
    }

    return loader_exec( argv, machine );
}


#ifdef __APPLE__

/* `env` with each of `vars` (NAME=value, NULL entries skipped) in place of the variable of its name */
static char **spawn_environment( char **env, char * const *vars, int nb_vars )
{
    char **ret;
    int i, j, count = 0, pos = 0;

    while (env[count]) count++;
    if (!(ret = malloc( (count + nb_vars + 1) * sizeof(*ret) ))) return NULL;
    for (i = 0; i < count; i++)
    {
        for (j = 0; j < nb_vars; j++)
        {
            const char *eq;
            if (!vars[j] || !(eq = strchr( vars[j], '=' ))) continue;
            if (!strncmp( env[i], vars[j], eq - vars[j] + 1 )) break;
        }
        if (j == nb_vars) ret[pos++] = env[i];
    }
    for (j = 0; j < nb_vars; j++) if (vars[j]) ret[pos++] = vars[j];
    ret[pos] = NULL;
    return ret;
}

/* posix_spawn the loader at `path` (argv[1]) as preloader_exec execs it: its preloader if there is one, with
 * 4K pages on aarch64 when entitled, else as it is */
static int spawn_loader( pid_t *pid, char **argv, char **env, const posix_spawn_file_actions_t *actions,
                         short flags, const sigset_t *sigdefault )
{
    posix_spawnattr_t attr;
    int err = ENOEXEC;

#ifdef HAVE_WINE_PRELOADER
    if (asprintf( &argv[0], "%s-preloader", argv[1] ) != -1)
    {
        posix_spawnattr_init( &attr );
        posix_spawnattr_setflags( &attr, flags | _POSIX_SPAWN_DISABLE_ASLR );
        posix_spawnattr_setsigdefault( &attr, sigdefault );
        err = posix_spawn( pid, argv[0], actions, &attr, argv, env );
        posix_spawnattr_destroy( &attr );
        free( argv[0] );
        if (!err) return 0;
    }
#endif
#ifdef __aarch64__
    if (__builtin_available( macOS 26.0, * ))
    {
        const char *use4k = getenv( "WINE_4K_PAGES" );
        if (use4k ? atoi( use4k ) : has_cross_arch_entitlement())
        {
            posix_spawnattr_init( &attr );
            posix_spawnattr_setflags( &attr, flags );
            posix_spawnattr_setsigdefault( &attr, sigdefault );
            if (!posix_spawnattr_set_4k_page_size_np( &attr ))
            {
                err = posix_spawn( pid, argv[1], actions, &attr, argv + 1, env );
                TRACE( "4K page spawn of %s: %s\n", argv[1], err ? strerror( err ) : "ok" );
            }
            posix_spawnattr_destroy( &attr );
            if (!err) return 0;
        }
    }
#endif
    posix_spawnattr_init( &attr );
    posix_spawnattr_setflags( &attr, flags );
    posix_spawnattr_setsigdefault( &attr, sigdefault );
    err = posix_spawn( pid, argv[1], actions, &attr, argv + 1, env );
    posix_spawnattr_destroy( &attr );
    return err;
}

/***********************************************************************
 *           spawn_wineloader
 *
 * MetalSharp: exec_wineloader as a posix_spawn, for spawn_process on macOS. A fork copies the address
 * space map of the whole process, which takes seconds in a game that maps tens of thousands of regions,
 * and libc and the Objective-C runtime hold their locks for all of it: every thread that allocates waits
 * (Black Myth: Wukong froze for 4 s and more each time it started a program). posix_spawn copies nothing
 * and takes no lock. The new process gets the environment exec_wineloader gives it (`winedebug`, the
 * server socket, the preload reservation, WINELOADERNOEXEC) and SIGPIPE's default action; `actions` and
 * `flags` set up its stdio, directory and session. argv[0] and argv[1] are reserved as for exec_wineloader.
 */
NTSTATUS spawn_wineloader( pid_t *pid, char **argv, int socketfd, const struct pe_image_info *pe_info,
                           char *winedebug, const posix_spawn_file_actions_t *actions, short flags )
{
    static char noexec[] = "WINELOADERNOEXEC=1";
    WORD machine = pe_info->machine;
    char preloader_reserve[64], socket_env[64], *vars[4], **env;
    sigset_t sigdefault;
    int err;

    if (pe_info->image_flags & IMAGE_FLAGS_ComPlusNativeReady)
        machine = is_machine_64bit( native_machine ) ? IMAGE_FILE_MACHINE_AMD64 : native_machine;

    snprintf( socket_env, sizeof(socket_env), "WINESERVERSOCKET=%u", socketfd );
    vars[0] = socket_env;
    vars[1] = NULL;
    if (!is_machine_64bit( pe_info->machine ) && pe_info->base && !pe_info->wine_fakedll)
    {
        snprintf( preloader_reserve, sizeof(preloader_reserve), "WINEPRELOADRESERVE=%x-%x",
                  (UINT)pe_info->base, (UINT)(pe_info->base + pe_info->map_size) );
        vars[1] = preloader_reserve;
    }
    vars[2] = noexec;
    vars[3] = winedebug;
    if (!(env = spawn_environment( *_NSGetEnviron(), vars, ARRAY_SIZE(vars) ))) return STATUS_NO_MEMORY;

    sigemptyset( &sigdefault );
    sigaddset( &sigdefault, SIGPIPE );
    flags |= POSIX_SPAWN_SETSIGDEF;

    err = ENOEXEC;
    if ((argv[1] = get_alternate_wineloader( machine )))
    {
        err = spawn_loader( pid, argv, env, actions, flags, &sigdefault );
        free( argv[1] );
    }
    if (err && (argv[1] = strdup( wineloader )))
    {
        err = spawn_loader( pid, argv, env, actions, flags, &sigdefault );
        free( argv[1] );
    }
    free( env );
    if (err) ERR( "could not start the loader: %s\n", strerror( err ));
    return err ? STATUS_INVALID_IMAGE_FORMAT : STATUS_SUCCESS;
}

#endif


/***********************************************************************
 *           exec_wineserver
 *
 * Exec a new wine server.
 */
static int exec_wineserver( pid_t *pid, char **argv )
{
    char *path;

    if (!is_win64 && alt_build_dir)  /* look for 64-bit server */
        return build_path_and_exec( pid, alt_build_dir, "server/wineserver", argv );

    if (build_dir)
        return build_path_and_exec( pid, build_dir, "server/wineserver", argv );

    if (!build_path_and_exec( pid, bin_dir, "wineserver", argv )) return 0;
    if ((path = getenv( "WINESERVER" )) && !build_path_and_exec( pid, "", path, argv )) return 0;

    if ((path = getenv( "PATH" )))
    {
        for (path = strtok( strdup( path ), ":" ); path; path = strtok( NULL, ":" ))
            if (!build_path_and_exec( pid, path, "wineserver", argv )) return 0;
    }
    return build_path_and_exec( pid, BINDIR, "wineserver", argv );
}


/***********************************************************************
 *           start_server
 *
 * Start a new wine server.
 */
void start_server( BOOL debug )
{
    static BOOL started;  /* we only try once */
    char *argv[3];
    static char debug_flag[] = "-d";

    if (!started)
    {
        int status;
        pid_t pid;

        argv[1] = debug ? debug_flag : NULL;
        argv[2] = NULL;
        if (exec_wineserver( &pid, argv )) fatal_error( "could not exec wineserver\n" );
        waitpid( pid, &status, 0 );
        status = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        if (status == 2) return;  /* server lock held by someone else, will retry later */
        if (status) exit(status);  /* server failed */
        started = TRUE;
    }
}


#ifdef SO_DLLS_SUPPORTED

/* adjust an array of pointers to make them into RVAs */
static inline void fixup_rva_ptrs( void *array, BYTE *base, unsigned int count )
{
    BYTE **src = array;
    DWORD *dst = array;

    for ( ; count; count--, src++, dst++) *dst = *src ? *src - base : 0;
}

/* fixup an array of RVAs by adding the specified delta */
static inline void fixup_rva_dwords( DWORD *ptr, int delta, unsigned int count )
{
    for ( ; count; count--, ptr++) if (*ptr) *ptr += delta;
}


/* fixup an array of name/ordinal RVAs by adding the specified delta */
static inline void fixup_rva_names( UINT_PTR *ptr, int delta )
{
    for ( ; *ptr; ptr++) if (!(*ptr & IMAGE_ORDINAL_FLAG)) *ptr += delta;
}


/* fixup RVAs in the resource directory */
static void fixup_so_resources( IMAGE_RESOURCE_DIRECTORY *dir, BYTE *root, int delta )
{
    IMAGE_RESOURCE_DIRECTORY_ENTRY *entry = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    unsigned int i;

    for (i = 0; i < dir->NumberOfNamedEntries + dir->NumberOfIdEntries; i++, entry++)
    {
        void *ptr = root + entry->OffsetToDirectory;
        if (entry->DataIsDirectory) fixup_so_resources( ptr, root, delta );
        else fixup_rva_dwords( &((IMAGE_RESOURCE_DATA_ENTRY *)ptr)->OffsetToData, delta, 1 );
    }
}

/***********************************************************************
 *           fill_builtin_image_info
 */
static void fill_builtin_image_info( void *module, struct pe_image_info *info )
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)module;
    const IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((const BYTE *)dos + dos->e_lfanew);

    memset( info, 0, sizeof(*info) );
    info->base            = nt->OptionalHeader.ImageBase;
    info->entry_point     = nt->OptionalHeader.AddressOfEntryPoint;
    info->map_size        = nt->OptionalHeader.SizeOfImage;
    info->stack_size      = nt->OptionalHeader.SizeOfStackReserve;
    info->stack_commit    = nt->OptionalHeader.SizeOfStackCommit;
    info->subsystem       = nt->OptionalHeader.Subsystem;
    info->subsystem_minor = nt->OptionalHeader.MinorSubsystemVersion;
    info->subsystem_major = nt->OptionalHeader.MajorSubsystemVersion;
    info->osversion_major = nt->OptionalHeader.MajorOperatingSystemVersion;
    info->osversion_minor = nt->OptionalHeader.MinorOperatingSystemVersion;
    info->image_charact   = nt->FileHeader.Characteristics;
    info->dll_charact     = nt->OptionalHeader.DllCharacteristics;
    info->machine         = nt->FileHeader.Machine;
    info->contains_code   = TRUE;
    info->wine_builtin    = TRUE;
    info->header_size     = nt->OptionalHeader.SizeOfHeaders;
    info->file_size       = nt->OptionalHeader.SizeOfImage;
    info->checksum        = nt->OptionalHeader.CheckSum;
}

/*************************************************************************
 *		map_so_dll
 *
 * Map a builtin dll in memory and fixup RVAs.
 */
static NTSTATUS map_so_dll( const IMAGE_NT_HEADERS *nt_descr, HMODULE module )
{
    static const char builtin_signature[32] = "Wine builtin DLL";
    IMAGE_DATA_DIRECTORY *dir;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS *nt;
    IMAGE_SECTION_HEADER *sec;
    BYTE *addr = (BYTE *)module;
    DWORD code_start, code_end, data_start, data_end;
    DWORD align_mask = nt_descr->OptionalHeader.SectionAlignment - 1;
    int delta, nb_sections = 2;  /* code + data */
    unsigned int i;

    code_start = (sizeof(IMAGE_DOS_HEADER)
                  + sizeof(builtin_signature)
                  + sizeof(IMAGE_NT_HEADERS)
                  + nb_sections * sizeof(IMAGE_SECTION_HEADER)
                  + align_mask) & ~align_mask;

    if (anon_mmap_fixed( addr, code_start, PROT_READ | PROT_WRITE, 0 ) != addr) return STATUS_NO_MEMORY;

    dos = (IMAGE_DOS_HEADER *)addr;
    nt  = (IMAGE_NT_HEADERS *)((BYTE *)(dos + 1) + sizeof(builtin_signature));
    sec = (IMAGE_SECTION_HEADER *)(nt + 1);

    /* build the DOS and NT headers */

    dos->e_magic    = IMAGE_DOS_SIGNATURE;
    dos->e_cblp     = 0x90;
    dos->e_cp       = 3;
    dos->e_cparhdr  = (sizeof(*dos) + 0xf) / 0x10;
    dos->e_minalloc = 0;
    dos->e_maxalloc = 0xffff;
    dos->e_ss       = 0x0000;
    dos->e_sp       = 0x00b8;
    dos->e_lfanew   = sizeof(*dos) + sizeof(builtin_signature);
    memcpy( dos + 1, builtin_signature, sizeof(builtin_signature) );

    *nt = *nt_descr;

    delta      = (const BYTE *)nt_descr - addr;
    data_start = delta & ~align_mask;
    code_end   = data_start;
    data_end   = (nt->OptionalHeader.SizeOfImage + delta + align_mask) & ~align_mask;

    fixup_rva_ptrs( &nt->OptionalHeader.AddressOfEntryPoint, addr, 1 );

    nt->FileHeader.NumberOfSections                = nb_sections;
    nt->OptionalHeader.BaseOfCode                  = code_start;
#ifndef _WIN64
    nt->OptionalHeader.BaseOfData                  = data_start;
#endif
    nt->OptionalHeader.SizeOfCode                  = code_end - code_start;
    nt->OptionalHeader.SizeOfInitializedData       = data_end - data_start;
    nt->OptionalHeader.SizeOfUninitializedData     = 0;
    nt->OptionalHeader.SizeOfImage                 = data_end;
    nt->OptionalHeader.ImageBase                   = (ULONG_PTR)addr;

    /* build the code section */

    memcpy( sec->Name, ".text", sizeof(".text") );
    sec->SizeOfRawData = code_end - code_start;
    sec->Misc.VirtualSize = sec->SizeOfRawData;
    sec->VirtualAddress   = code_start;
    sec->PointerToRawData = code_start;
    sec->Characteristics  = (IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ);
    sec++;

    /* build the data section */

    memcpy( sec->Name, ".data", sizeof(".data") );
    sec->SizeOfRawData = data_end - data_start;
    sec->Misc.VirtualSize = sec->SizeOfRawData;
    sec->VirtualAddress   = data_start;
    sec->PointerToRawData = data_start;
    sec->Characteristics  = (IMAGE_SCN_CNT_INITIALIZED_DATA |
                             IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_READ);
    sec++;

    for (i = 0; i < nt->OptionalHeader.NumberOfRvaAndSizes; i++)
        fixup_rva_dwords( &nt->OptionalHeader.DataDirectory[i].VirtualAddress, delta, 1 );

    /* build the import directory */

    dir = &nt->OptionalHeader.DataDirectory[IMAGE_FILE_IMPORT_DIRECTORY];
    if (dir->Size)
    {
        IMAGE_IMPORT_DESCRIPTOR *imports = (IMAGE_IMPORT_DESCRIPTOR *)(addr + dir->VirtualAddress);

        while (imports->Name)
        {
            fixup_rva_dwords( &imports->OriginalFirstThunk, delta, 1 );
            fixup_rva_dwords( &imports->Name, delta, 1 );
            fixup_rva_dwords( &imports->FirstThunk, delta, 1 );
            if (imports->OriginalFirstThunk)
                fixup_rva_names( (UINT_PTR *)(addr + imports->OriginalFirstThunk), delta );
            if (imports->FirstThunk)
                fixup_rva_names( (UINT_PTR *)(addr + imports->FirstThunk), delta );
            imports++;
        }
    }

    /* build the resource directory */

    dir = &nt->OptionalHeader.DataDirectory[IMAGE_FILE_RESOURCE_DIRECTORY];
    if (dir->Size)
    {
        void *ptr = addr + dir->VirtualAddress;
        fixup_so_resources( ptr, ptr, delta );
    }

    /* build the export directory */

    dir = &nt->OptionalHeader.DataDirectory[IMAGE_FILE_EXPORT_DIRECTORY];
    if (dir->Size)
    {
        IMAGE_EXPORT_DIRECTORY *exports = (IMAGE_EXPORT_DIRECTORY *)(addr + dir->VirtualAddress);

        fixup_rva_dwords( &exports->Name, delta, 1 );
        fixup_rva_dwords( &exports->AddressOfFunctions, delta, 1 );
        fixup_rva_dwords( &exports->AddressOfNames, delta, 1 );
        fixup_rva_dwords( &exports->AddressOfNameOrdinals, delta, 1 );
        fixup_rva_dwords( (DWORD *)(addr + exports->AddressOfNames), delta, exports->NumberOfNames );
        fixup_rva_ptrs( addr + exports->AddressOfFunctions, addr, exports->NumberOfFunctions );
    }

    /* build the delay import directory */

    dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (dir->Size)
    {
        IMAGE_DELAYLOAD_DESCRIPTOR *imports = (IMAGE_DELAYLOAD_DESCRIPTOR *)(addr + dir->VirtualAddress);

        while (imports->DllNameRVA)
        {
            fixup_rva_dwords( &imports->DllNameRVA, delta, 1 );
            fixup_rva_dwords( &imports->ModuleHandleRVA, delta, 1 );
            fixup_rva_dwords( &imports->ImportAddressTableRVA, delta, 1 );
            fixup_rva_dwords( &imports->ImportNameTableRVA, delta, 1 );
            fixup_rva_dwords( &imports->BoundImportAddressTableRVA, delta, 1 );
            fixup_rva_dwords( &imports->UnloadInformationTableRVA, delta, 1 );
            fixup_rva_names( (UINT_PTR *)(addr + imports->ImportNameTableRVA), delta );
            imports++;
        }
    }

    return STATUS_SUCCESS;
}

/***********************************************************************
 *           dlopen_dll
 */
static NTSTATUS dlopen_dll( const char *so_name, UNICODE_STRING *nt_name, void **ret_module,
                            struct pe_image_info *image_info, BOOL prefer_native )
{
    void *module, *handle;
    const IMAGE_NT_HEADERS *nt;

    handle = dlopen( so_name, RTLD_NOW );
    if (!handle)
    {
        WARN( "failed to load .so lib %s: %s\n", debugstr_a(so_name), dlerror() );
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (!(nt = dlsym( handle, "__wine_spec_nt_header" )))
    {
        ERR( "invalid .so library %s, too old?\n", debugstr_a(so_name));
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    module = (HMODULE)((nt->OptionalHeader.ImageBase + 0xffff) & ~0xffff);
    if (get_builtin_so_handle( module ))  /* already loaded */
    {
        fill_builtin_image_info( module, image_info );
        *ret_module = module;
        dlclose( handle );
        return STATUS_SUCCESS;
    }

    if (map_so_dll( nt, module ))
    {
        dlclose( handle );
        return STATUS_NO_MEMORY;
    }

    fill_builtin_image_info( module, image_info );
    if (prefer_native && (image_info->dll_charact & IMAGE_DLLCHARACTERISTICS_PREFER_NATIVE))
    {
        TRACE( "%s has prefer-native flag, ignoring builtin\n", debugstr_a(so_name) );
        dlclose( handle );
        return STATUS_IMAGE_ALREADY_LOADED;
    }

    if (virtual_create_builtin_view( module, nt_name, image_info, handle ))
    {
        dlclose( handle );
        return STATUS_NO_MEMORY;
    }
#ifdef __x86_64__
    signal_disable_syscall_dispatch();
#endif
    *ret_module = module;
    return STATUS_SUCCESS;
}


/***********************************************************************
 *           load_so_dll
 */
static NTSTATUS load_so_dll( void *args )
{
    static const WCHAR soW[] = {'.','s','o',0};
    struct load_so_dll_params *params = args;
    UNICODE_STRING *nt_name = &params->nt_name;
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING true_nt_name;
    struct pe_image_info info;
    char *unix_name;
    NTSTATUS status;
    DWORD len;

    if (get_load_order( nt_name, FALSE, NULL ) == LO_DISABLED) return STATUS_DLL_NOT_FOUND;
    InitializeObjectAttributes( &attr, nt_name, OBJ_CASE_INSENSITIVE, 0, 0 );
    if (!get_nt_and_unix_names( &attr, &true_nt_name, &unix_name, FILE_OPEN, FALSE ))
    {
        /* remove .so extension from Windows name */
        len = nt_name->Length / sizeof(WCHAR);
        if (len > 3 && !wcsicmp( nt_name->Buffer + len - 3, soW )) nt_name->Length -= 3 * sizeof(WCHAR);

        status = dlopen_dll( unix_name, nt_name, params->module, &info, FALSE );
    }
    else status = STATUS_DLL_NOT_FOUND;

    free( unix_name );
    free( true_nt_name.Buffer );
    return status;
}

/* check if the library is the correct architecture */
/* only returns false for a valid library of the wrong arch */
static int check_library_arch( int fd )
{
    struct  /* ELF header */
    {
        unsigned char magic[4];
        unsigned char class;
        unsigned char data;
        unsigned char version;
    } header;

    if (read( fd, &header, sizeof(header) ) != sizeof(header)) return 1;
    if (memcmp( header.magic, "\177ELF", 4 )) return 1;
    if (header.version != 1 /* EV_CURRENT */) return 1;
#ifdef WORDS_BIGENDIAN
    if (header.data != 2 /* ELFDATA2MSB */) return 1;
#else
    if (header.data != 1 /* ELFDATA2LSB */) return 1;
#endif
    if (sizeof(void *) == sizeof(int)) return header.class == 1; /* ELFCLASS32 */
    else return header.class == 2; /* ELFCLASS64 */
}

/***********************************************************************
 *           open_builtin_so_file
 */
static NTSTATUS open_builtin_so_file( char *name, OBJECT_ATTRIBUTES *attr, void **module,
                                      SECTION_IMAGE_INFORMATION *image_info, USHORT search_machine,
                                      USHORT load_machine, BOOL prefer_native )
{
    NTSTATUS status = STATUS_DLL_NOT_FOUND;
    int fd;
    char *end = name + strlen( name );

    if (search_machine != current_machine) return status;
    if (load_machine && load_machine != current_machine) return status;

    *module = NULL;
    strcpy( end, ".so" );
    if ((fd = open( name, O_RDONLY )) == -1) goto done;

    if (check_library_arch( fd ))
    {
        struct pe_image_info info;

        status = dlopen_dll( name, attr->ObjectName, module, &info, prefer_native );
        if (!status) virtual_fill_image_information( &info, image_info );
        else if (status != STATUS_IMAGE_ALREADY_LOADED)
        {
            ERR( "failed to load .so lib %s\n", debugstr_a(name) );
            status = STATUS_PROCEDURE_NOT_FOUND;
        }
    }
    else status = STATUS_NOT_SUPPORTED;

    close( fd );
 done:
    *end = 0;
    return status;
}

/***********************************************************************
 *           open_main_image_so_file
 */
static NTSTATUS open_main_image_so_file( const char *name, UNICODE_STRING *nt_name )
{
    struct pe_image_info pe_info;
    NTSTATUS status;

    /* remove .so extension from Windows name */
    if (nt_name->Length > 3 * sizeof(WCHAR))
    {
        static const WCHAR soW[] = {'.','s','o',0};
        WCHAR *p = nt_name->Buffer + nt_name->Length / sizeof(WCHAR);
        if (!wcsicmp( p - 3, soW ))
        {
            p[-3] = 0;
            nt_name->Length -= 3 * sizeof(WCHAR);
        }
    }
    status = dlopen_dll( name, nt_name, &main_module, &pe_info, FALSE );
    if (!status) virtual_fill_image_information( &pe_info, &main_image_info );
    return status;
}

extern NTSTATUS unwind_builtin_dll( void *args );

#else /* SO_DLLS_SUPPORTED */

static NTSTATUS open_builtin_so_file( char *name, OBJECT_ATTRIBUTES *attr, void **module,
                                      SECTION_IMAGE_INFORMATION *image_info, USHORT search_machine,
                                      USHORT load_machine, BOOL prefer_native )
{
    return STATUS_DLL_NOT_FOUND;
}

static NTSTATUS open_main_image_so_file( const char *name, UNICODE_STRING *nt_name )
{
    return STATUS_INVALID_IMAGE_FORMAT;
}

static NTSTATUS load_so_dll( void *args )
{
    return STATUS_INVALID_IMAGE_FORMAT;
}

static NTSTATUS unwind_builtin_dll( void *args )
{
    return STATUS_UNSUCCESSFUL;
}

#endif /* SO_DLLS_SUPPORTED */


/* Proton: __wine_set_unix_env, which EOS's Easy Anti-Cheat bootstrapper looks up */
static NTSTATUS wine_set_unix_env( void *args )
{
    struct wine_set_unix_env_params *params = args;

    if (!params->val) unsetenv( params->name );
    else setenv( params->name, params->val, 1 );
    return STATUS_SUCCESS;
}

static const unixlib_entry_t unix_call_funcs[] =
{
    load_so_dll,
    unwind_builtin_dll,
    unixcall_wine_dbg_write,
    unixcall_wine_server_call,
    unixcall_wine_server_fd_to_handle,
    unixcall_wine_server_handle_to_fd,
    unixcall_wine_spawnvp,
    system_time_precise,
    wine_set_unix_env,
    unixcall_compat_wine_nt_to_unix_file_name,
};


#ifdef _WIN64

static NTSTATUS wow64_load_so_dll( void *args ) { return STATUS_INVALID_IMAGE_FORMAT; }
static NTSTATUS wow64_unwind_builtin_dll( void *args ) { return STATUS_UNSUCCESSFUL; }

static NTSTATUS wow64_wine_set_unix_env( void *args )
{
    const struct { ULONG name; ULONG val; } *params32 = args;
    struct wine_set_unix_env_params params = { ULongToPtr( params32->name ), ULongToPtr( params32->val ) };

    return wine_set_unix_env( &params );
}

static NTSTATUS wow64_compat_wine_nt_to_unix_file_name( void *args ) { return STATUS_NOT_SUPPORTED; }

const unixlib_entry_t unix_call_wow64_funcs[] =
{
    wow64_load_so_dll,
    wow64_unwind_builtin_dll,
    wow64_wine_dbg_write,
    wow64_wine_server_call,
    wow64_wine_server_fd_to_handle,
    wow64_wine_server_handle_to_fd,
    wow64_wine_spawnvp,
    system_time_precise,
    wow64_wine_set_unix_env,
    wow64_compat_wine_nt_to_unix_file_name,
};

#endif  /* _WIN64 */


static inline char *prepend( char *buffer, const char *str, size_t len )
{
    return memcpy( buffer - len, str, len );
}

static inline char *prepend_build_dir_path( char *ptr, const char *ext, const char *arch_dir,
                                            const char *top_dir, const char *build_dir )
{
    char *name = ptr;
    unsigned int namelen = strlen(name), extlen = strlen(ext);

    if (namelen > extlen && !strcmp( name + namelen - extlen, ext )) namelen -= extlen;
    ptr = prepend( ptr, arch_dir, strlen(arch_dir) );
    ptr = prepend( ptr, name, namelen );
    ptr = prepend( ptr, top_dir, strlen(top_dir) );
    ptr = prepend( ptr, build_dir, strlen(build_dir) );
    return ptr;
}


/***********************************************************************
 *	open_dll_file
 *
 * Open a file for a new dll. Helper for open_builtin_pe_file.
 */
static NTSTATUS open_dll_file( const char *name, OBJECT_ATTRIBUTES *attr, HANDLE *mapping )
{
    LARGE_INTEGER size;
    NTSTATUS status;
    HANDLE handle;

    if ((status = open_unix_file( &handle, name, GENERIC_READ | SYNCHRONIZE, attr, 0,
                                  FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_OPEN,
                                  FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 )))
    {
        if (status != STATUS_OBJECT_PATH_NOT_FOUND && status != STATUS_OBJECT_NAME_NOT_FOUND)
        {
            /* if the file exists but failed to open, report the error */
            struct stat st;
            if (!stat( name, &st )) return status;
        }
        /* otherwise continue searching */
        return STATUS_DLL_NOT_FOUND;
    }

    size.QuadPart = 0;
    status = NtCreateSection( mapping, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY |
                              SECTION_MAP_READ | SECTION_MAP_EXECUTE,
                              NULL, &size, PAGE_EXECUTE_READ, SEC_IMAGE, handle );
    NtClose( handle );
    return status;
}


/***********************************************************************
 *           open_builtin_pe_file
 */
static NTSTATUS open_builtin_pe_file( const char *name, OBJECT_ATTRIBUTES *attr, void **module,
                                      SIZE_T *size, SECTION_IMAGE_INFORMATION *image_info,
                                      ULONG_PTR limit_low, ULONG_PTR limit_high,
                                      WORD machine, BOOL prefer_native, off_t offset )
{
    NTSTATUS status;
    HANDLE mapping;

    *module = NULL;
    status = open_dll_file( name, attr, &mapping );
    if (!status)
    {
        status = virtual_map_builtin_module( mapping, module, size, image_info,
                                             limit_low, limit_high, machine, prefer_native, offset );
        NtClose( mapping );
    }
    return status;
}


/***********************************************************************
 *           find_builtin_dll
 */
#ifdef __APPLE__
/***********************************************************************
 *           opengl32_override_path
 *
 * WineMetalGL (OpenGL 4.6 on Metal) is the default OpenGL when it is bundled. Its opengl32.dll, a
 * forwarder that sends every export to the builtin winemetalgl.dll, is installed as the builtin
 * opengl32 in lib/wine, so it is also the prefix's System32 copy, and Wine's own opengl32 is kept
 * in lib/wine-opengl. OPENGL_BACKEND=wine or WINEMETALGL=0 selects Wine's: *wine_opengl is then
 * set, as its unix side, opengl32.so, stays in lib/wine. Older bundles kept the forwarder in
 * lib/winemetalgl and Wine's opengl32 in lib/wine; that layout still works.
 */
static char *opengl32_override_path( USHORT machine, BOOL *wine_opengl )
{
    const char *backend = getenv( "OPENGL_BACKEND" ), *enabled = getenv( "WINEMETALGL" ), *pe_dir;
    BOOL use_wine = (backend && !strcmp( backend, "wine" )) || (enabled && !strcmp( enabled, "0" ));
    char *path;

    *wine_opengl = FALSE;
    if (machine == IMAGE_FILE_MACHINE_I386) pe_dir = "i386-windows";
    else if (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64)
        pe_dir = "aarch64-windows";  /* ARM64X */
    else return NULL;
    if (asprintf( &path, "%s/../%s/%s/opengl32.dll", dll_dir, use_wine ? "wine-opengl" : "winemetalgl",
                  pe_dir ) == -1) return NULL;
    if (!access( path, R_OK ))
    {
        *wine_opengl = use_wine;
        return path;
    }
    free( path );
    return NULL;
}

/* MetalSharp: macOS's major version (15, 26, ...), 0 if it cannot be read */
static int macos_major_version(void)
{
    static int major = -1;

    if (major < 0)
    {
        char version[32] = "";
        size_t size = sizeof(version) - 1;

        major = sysctlbyname( "kern.osproductversion", version, &size, NULL, 0 ) ? 0 : atoi( version );
    }
    return major;
}

/***********************************************************************
 *           wine_opencl_path
 *
 * MetalCL (OpenCL 3.1 on Metal) is the default OpenCL when it is bundled, the way WineMetalGL is the
 * default OpenGL: its opencl.dll, a forwarder to the builtin metalcl.dll, is installed as the
 * builtin opencl.dll in lib/wine, and Wine's own is kept in lib/wine-opencl.
 * OPENCL_BACKEND=wine selects Wine's, which passes macOS's OpenCL 1.2 through, and OPENCL_BACKEND=metalcl
 * MetalCL where it is not the default.
 */
static char *wine_opencl_path( USHORT machine )
{
    const char *backend = getenv( "OPENCL_BACKEND" ), *pe_dir;
    char *path;

    /* MetalCL has not been run on macOS 15: there, 64-bit programs keep Wine's own, which they had before, unless
     * OPENCL_BACKEND=metalcl asks for MetalCL. 32-bit programs never had a working one, so they get MetalCL. */
    if (backend ? strcmp( backend, "wine" ) : (machine == IMAGE_FILE_MACHINE_I386 || macos_major_version() >= 26))
        return NULL;
    if (machine == IMAGE_FILE_MACHINE_I386) pe_dir = "i386-windows";
    else if (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64)
        pe_dir = "aarch64-windows";  /* ARM64X */
    else return NULL;
    if (asprintf( &path, "%s/../wine-opencl/%s/opencl.dll", dll_dir, pe_dir ) == -1) return NULL;
    if (!access( path, R_OK )) return path;
    free( path );
    return NULL;
}

/***********************************************************************
 *           zink_pe_path
 *
 * SharpGL_Switch=1: Mesa's Zink (OpenGL on Vulkan, so on MoltenVK, or on KosmicKrisp with
 * SharpVK_Switch=1) in WineMetalGL's place: its opengl32.dll and the libgallium_wgl.dll that
 * opengl32.dll loads, from lib/zink. PE only, as Windows' Mesa builds are.
 */
static char *zink_pe_path( const char *name, USHORT machine )
{
    const char *enabled = getenv( "SharpGL_Switch" ), *pe_dir;
    char *path;

    if (!enabled || strcmp( enabled, "1" )) return NULL;
    if (strcmp( name, "opengl32.dll" ) && strcmp( name, "libgallium_wgl.dll" )) return NULL;
    if (machine == IMAGE_FILE_MACHINE_I386) pe_dir = "i386-windows";
    else if (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64)
        pe_dir = "aarch64-windows";  /* ARM64EC, for FEX's x86_64 programs */
    else return NULL;
    if (asprintf( &path, "%s/../zink/%s/%s", dll_dir, pe_dir, name ) == -1) return NULL;
    if (!access( path, R_OK )) return path;
    free( path );
    return NULL;
}

/* DXVK-MacOS, for GRAPHICS_BACKEND=dxvk: <dll_dir>/../dxvk/x86_64-windows holds its ARM64X build (ARM64EC, for
 * FEX's x86_64 programs), <dll_dir>/../dxvk/i386-windows its i386 build (32-bit programs, which FEX runs too) */
static char *dxvk_pe_path( const char *name, USHORT machine )
{
    const char *pe_dir;
    char *path;

    if (machine == IMAGE_FILE_MACHINE_I386) pe_dir = "i386-windows";
    else if (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64) pe_dir = "x86_64-windows";
    else return NULL;
    if (!dll_dir || asprintf( &path, "%s/../dxvk/%s/%s", dll_dir, pe_dir, name ) == -1) return NULL;
    if (!access( path, R_OK )) return path;
    free( path );
    return NULL;
}

/* The lane for programs of this machine: D3D11 marks the x86_64 one, D3D9 the i386 one (32-bit games are D3D9 at
 * most, and ddraw.dll, D3D7 to 3, builds on it) */
BOOL dxvk_runtime_available( USHORT machine )
{
    char *path = dxvk_pe_path( machine == IMAGE_FILE_MACHINE_I386 ? "d3d9.dll" : "d3d11.dll", machine );

    free( path );
    return path != NULL;
}

/* VKD3D-Proton (x86_64): <dll_dir>/../vkd3d-proton/x86_64-windows, for GRAPHICS_BACKEND=vkd3d */
static char *vkd3d_pe_path( const char *name )
{
    char *path;

    if (!dll_dir || asprintf( &path, "%s/../vkd3d-proton/x86_64-windows/%s", dll_dir, name ) == -1) return NULL;
    if (!access( path, R_OK )) return path;
    free( path );
    return NULL;
}

BOOL vkd3d_runtime_available(void)
{
    char *path = vkd3d_pe_path( "d3d12.dll" );

    free( path );
    return path != NULL;
}

/* D3D12 and DXGI from VKD3D-Proton, and D3D10/11 when it has them (the DXVK that its DXGI belongs to, which also
 * makes D3D11 devices on D3D12 ones: D3D11On12CreateDevice); otherwise DXVK's, from resolve_dxvk_pe_path(). The lane's
 * own NGX core and NVAPI too, where it has them (DLSS on MetalFX), in place of Mullion's builtins of those names.
 * With METALSHARP_VULKAN_DLSS=1 Vulkan programs use the NGX core as well, native arm64 ones included (RTX Remix's
 * renderer), whatever their D3D backend is: the file is ARM64X, so it suits them all. */
static char *resolve_vkd3d_pe_path( const char *module, USHORT machine )
{
    static const char *const names[] = { "d3d12.dll", "d3d12core.dll", "dxgi.dll", "d3d11.dll", "d3d10core.dll",
                                         "nvngx.dll", "nvapi64.dll" };
    const char *name = strrchr( module, '/' ), *vulkan_dlss = getenv( "METALSHARP_VULKAN_DLSS" );
    unsigned int i;

    name = name ? name + 1 : module;
    if (vulkan_dlss && !strcmp( vulkan_dlss, "1" ) && !strcasecmp( name, "nvngx.dll" ) &&
        (machine == IMAGE_FILE_MACHINE_AMD64 || machine == IMAGE_FILE_MACHINE_ARM64))
        return vkd3d_pe_path( "nvngx.dll" );
    if (!vkd3d_graphics_backend_enabled()) return NULL;
    for (i = 0; i < ARRAY_SIZE(names); i++)
        if (!strcasecmp( name, names[i] )) return vkd3d_pe_path( names[i] );
    return NULL;
}

static char *resolve_dxvk_pe_path( const char *module, USHORT machine )
{
    /* ddraw.dll is d7vk's (D3D7, 6, 5 and 3 on DXVK's D3D9); and the lane's own NGX core and NVAPI, where it
     * has them (DLSS on MetalFX) */
    static const char *const names[] = { "ddraw.dll", "d3d8.dll", "d3d9.dll", "d3d10core.dll", "d3d11.dll",
                                         "dxgi.dll", "nvngx.dll", "nvapi64.dll" };
    const char *name = strrchr( module, '/' );
    unsigned int i;

    if (!dxvk_graphics_backend_enabled()) return NULL;
    name = name ? name + 1 : module;
    for (i = 0; i < ARRAY_SIZE(names); i++)
        if (!strcasecmp( name, names[i] )) return dxvk_pe_path( names[i], machine );
    return NULL;
}

/* d7vk's ddraw.dll passes DirectDraw itself on to a real ddraw, which it loads as ddraw_.dll: Wine's own, installed
 * in the prefix under that name (lib/wine/<arch>/ddraw_.dll). Its export name is ddraw.dll, so it must not be
 * given the lane's ddraw.dll, which is d7vk again. */
static BOOL is_d7vk_proxy_file( const UNICODE_STRING *nt_name )
{
    static const WCHAR proxy[] = {'d','d','r','a','w','_','.','d','l','l'};
    unsigned int i, len = nt_name->Length / sizeof(WCHAR), start = 0;

    for (i = 0; i < len; i++)
        if (nt_name->Buffer[i] == '/' || nt_name->Buffer[i] == '\\') start = i + 1;
    if (len - start != ARRAY_SIZE(proxy)) return FALSE;
    for (i = 0; i < ARRAY_SIZE(proxy); i++)
        if (ntdll_towlower( nt_name->Buffer[start + i] ) != proxy[i]) return FALSE;
    return TRUE;
}
#endif

static NTSTATUS find_builtin_dll( UNICODE_STRING *nt_name, ANSI_STRING *exp_name, void **module,
                                  SIZE_T *size_ptr, SECTION_IMAGE_INFORMATION *image_info,
                                  ULONG_PTR limit_low, ULONG_PTR limit_high, USHORT search_machine,
                                  USHORT load_machine, BOOL prefer_native, off_t offset )
{
    unsigned int i, pos, len, namepos = 0, maxlen = 0;
    char *ptr = NULL, *file, *ext = NULL;
    const char *pe_dir = get_pe_dir( search_machine );
    const char *so_dir = get_so_dir( current_machine );
    const char *pe_build_dir = build_dir;
    OBJECT_ATTRIBUTES attr;
    NTSTATUS status = STATUS_DLL_NOT_FOUND;
    BOOL found_image = FALSE;
#ifdef __APPLE__
    BOOL dxmt_runtime_pe = FALSE, d3dmetal_runtime_pe = FALSE, winemetalgl_pe = FALSE;
    char *wine_so = NULL;
#endif

    InitializeObjectAttributes( &attr, nt_name, 0, 0, NULL );

    if (!exp_name || !exp_name->Length)
    {
        len = nt_name->Length / sizeof(WCHAR);
        for (i = 0; i < len; i++)
            if (nt_name->Buffer[i] == '/' || nt_name->Buffer[i] == '\\') namepos = i + 1;
        len -= namepos;
        if (!len) return STATUS_DLL_NOT_FOUND;
    }
    else len = exp_name->Length;

    if (build_dir)
    {
        if (alt_build_dir && search_machine == get_alt_machine( current_machine ))
            pe_build_dir = alt_build_dir;
        maxlen = max( strlen(build_dir), strlen(pe_build_dir) ) + sizeof("/programs/") + len;
    }
    maxlen = max( maxlen, dll_path_maxlen + 1 ) + len + sizeof("/aarch64-windows") + sizeof(".so");

    if (!(file = malloc( maxlen ))) return STATUS_NO_MEMORY;

    pos = maxlen - len - sizeof(".so");
    if (!exp_name || !exp_name->Length)
    {
        /* we don't want to depend on the current codepage here */
        for (i = 0; i < len; i++)
        {
            if (nt_name->Buffer[namepos + i] > 127) goto done;
            file[pos + i] = (char)nt_name->Buffer[namepos + i];
        }
    }
    else memcpy( file + pos, exp_name->Buffer, len );

    for (i = 0; i < len; i++)
    {
        if (file[pos + i] >= 'A' && file[pos + i] <= 'Z') file[pos + i] += 'a' - 'A';
        else if (file[pos + i] == '.') ext = file + pos + i;
    }
    file[pos + len] = 0;
    file[--pos] = '/';

    TRACE( "looking for %s for file %s\n", debugstr_a(file + pos + 1), debugstr_us(nt_name) );

#ifdef __APPLE__
    {
        char *zink = zink_pe_path( file + pos + 1, search_machine );

        if (zink)
        {
            status = open_builtin_pe_file( zink, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "Zink %s for %s -> %#lx\n", debugstr_a(zink), debugstr_us(nt_name), (long)status );
            free( zink );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                winemetalgl_pe = TRUE;  /* no unix side */
                goto done;
            }
        }
    }

    if (!strcmp( file + pos + 1, "opengl32.dll" ))
    {
        BOOL wine_opengl;
        char *override = opengl32_override_path( search_machine, &wine_opengl );

        if (override)
        {
            status = open_builtin_pe_file( override, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "%s opengl32 %s for %s -> %#lx\n", wine_opengl ? "Wine" : "WineMetalGL",
                   debugstr_a(override), debugstr_us(nt_name), (long)status );
            free( override );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                if (!wine_opengl) winemetalgl_pe = TRUE;  /* a forwarder: no unix side */
                else if (NT_SUCCESS(status) &&  /* Wine's opengl32.so, from lib/wine */
                         asprintf( &wine_so, "%s%s/opengl32.so", dll_dir, so_dir ) == -1)
                    wine_so = NULL;
                goto done;
            }
        }
    }

    if (!strcmp( file + pos + 1, "opencl.dll" ))
    {
        char *wine_opencl = wine_opencl_path( search_machine );

        if (wine_opencl)
        {
            status = open_builtin_pe_file( wine_opencl, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "Wine opencl %s for %s -> %#lx\n",
                   debugstr_a(wine_opencl), debugstr_us(nt_name), (long)status );
            free( wine_opencl );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                /* Wine's opencl.so, from lib/wine */
                if (!NT_SUCCESS(status) || asprintf( &wine_so, "%s%s/opencl.so", dll_dir, so_dir ) == -1)
                    wine_so = NULL;
                goto done;
            }
        }
    }

    /* VKD3D-Proton and DXVK (GRAPHICS_BACKEND=vkd3d or dxvk; VKD3D-Proton for x86_64 programs, DXVK for x86_64
     * and 32-bit ones): PE only, no unix side */
    {
        char *dxvk_pe = resolve_vkd3d_pe_path( file + pos + 1, search_machine );

        if (!dxvk_pe && !is_d7vk_proxy_file( nt_name ))
            dxvk_pe = resolve_dxvk_pe_path( file + pos + 1, search_machine );

        if (dxvk_pe)
        {
            status = open_builtin_pe_file( dxvk_pe, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "DXVK %s for %s -> %#lx\n", debugstr_a(dxvk_pe), debugstr_us(nt_name), (long)status );
            free( dxvk_pe );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                winemetalgl_pe = TRUE;  /* no unix side either */
                goto done;
            }
        }
    }

    /* WineForge-Internal: wfdxcompat-runtime-loader-v1. The launcher companion, PE only. */
    if (is_wfdxcompat_launcher_module_name( file + pos + 1 ))
    {
        char *companion = resolve_wfdxcompat_launcher_pe_path( search_machine );

        if (companion)
        {
            status = open_builtin_pe_file( companion, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "WFDXCompat launcher companion %s for %s -> %#lx\n",
                   debugstr_a(companion), debugstr_us(nt_name), (long)status );
            free( companion );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                winemetalgl_pe = TRUE;  /* no unix side */
                goto done;
            }
        }
    }

    /* WFDXCompat's D3D11 frontend for D3DMetal, PE only */
    {
        char *frontend = resolve_wfdxcompat_frontend_pe_path( file + pos + 1 );

        if (frontend)
        {
            status = open_builtin_pe_file( frontend, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "WFDXCompat frontend %s for %s -> %#lx\n",
                   debugstr_a(frontend), debugstr_us(nt_name), (long)status );
            free( frontend );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                winemetalgl_pe = TRUE;  /* no unix side */
                goto done;
            }
        }
    }

    /* D3DMetal (GRAPHICS_BACKEND=d3dmetal), in 64-bit programs */
    if (d3dmetal_graphics_backend_enabled() && is_d3dmetal_module_name( d3dmetal_module_for( file + pos + 1 )))
    {
        char *d3dmetal_pe = resolve_d3dmetal_pe_path( d3dmetal_module_for( file + pos + 1 ), search_machine );

        if (d3dmetal_pe)
        {
            status = open_builtin_pe_file( d3dmetal_pe, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "D3DMetal runtime PE %s for %s -> %#lx\n",
                   debugstr_a(d3dmetal_pe), debugstr_us(nt_name), (long)status );
            free( d3dmetal_pe );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                ptr = file + pos;
                d3dmetal_runtime_pe = TRUE;
                goto done;
            }
        }
    }

    /* Apple's x86_64 emulator, which comes with D3DMetal (METALSHARP_CROSSARCHITECTURE=1) */
    {
        char *emulator_pe = resolve_crossarchitecture_pe_path( file + pos + 1 );

        if (emulator_pe)
        {
            status = open_builtin_pe_file( emulator_pe, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            TRACE( "CrossArchitecture %s for %s -> %#lx\n",
                   debugstr_a(emulator_pe), debugstr_us(nt_name), (long)status );
            free( emulator_pe );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                ptr = file + pos;
                d3dmetal_runtime_pe = TRUE;
                goto done;
            }
        }
    }

    /* WineForge-Internal: the selected DXMT runtime must win over Wine's own builtins. */
    if (dxmt_graphics_backend_enabled() && is_dxmt_module_name( file + pos + 1 ))
    {
        char *dxmt_pe = resolve_dxmt_pe_path( file + pos + 1, search_machine );

        if (dxmt_pe)
        {
            status = open_builtin_pe_file( dxmt_pe, &attr, module, size_ptr, image_info,
                                           limit_low, limit_high, load_machine, prefer_native, offset );
            if (status != STATUS_DLL_NOT_FOUND)
            {
                TRACE( "DXMT runtime PE %s for %s -> %#lx\n",
                       debugstr_a(dxmt_pe), debugstr_us(nt_name), (long)status );
                free( dxmt_pe );
                ptr = file + pos;
                dxmt_runtime_pe = TRUE;
                goto done;
            }
            free( dxmt_pe );
        }
    }
#endif

    if (build_dir)
    {
        /* try as a dll */
        ptr = prepend_build_dir_path( file + pos, ".dll", pe_dir, "/dlls", pe_build_dir );
        status = open_builtin_pe_file( ptr, &attr, module, size_ptr, image_info,
                                       limit_low, limit_high, load_machine, prefer_native, offset );
        ptr = prepend_build_dir_path( file + pos, ".dll", "", "/dlls", build_dir );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        status = open_builtin_so_file( ptr, &attr, module, image_info,
                                       search_machine, load_machine, prefer_native );
        if (status != STATUS_DLL_NOT_FOUND) goto done;

        /* now as a program */
        ptr = prepend_build_dir_path( file + pos, ".exe", pe_dir, "/programs", pe_build_dir );
        status = open_builtin_pe_file( ptr, &attr, module, size_ptr, image_info,
                                       limit_low, limit_high, load_machine, prefer_native, offset );
        ptr = prepend_build_dir_path( file + pos, ".exe", "", "/programs", build_dir );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        status = open_builtin_so_file( ptr, &attr, module, image_info,
                                       search_machine, load_machine, prefer_native );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
    }

    for (i = 0; dll_paths[i]; i++)
    {
        ptr = file + pos;
        ptr = prepend( ptr, pe_dir, strlen(pe_dir) );
        ptr = prepend( ptr, dll_paths[i], strlen(dll_paths[i]) );
        status = open_builtin_pe_file( ptr, &attr, module, size_ptr, image_info, limit_low, limit_high,
                                       load_machine, prefer_native, offset );
        /* use so dir for unix lib */
        ptr = file + pos;
        ptr = prepend( ptr, so_dir, strlen(so_dir) );
        ptr = prepend( ptr, dll_paths[i], strlen(dll_paths[i]) );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        status = open_builtin_so_file( ptr, &attr, module, image_info,
                                       search_machine, load_machine, prefer_native );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        ptr = prepend( file + pos, dll_paths[i], strlen(dll_paths[i]) );
        status = open_builtin_pe_file( ptr, &attr, module, size_ptr, image_info, limit_low, limit_high,
                                       load_machine, prefer_native, offset );
        if (status == STATUS_NOT_SUPPORTED)
        {
            found_image = TRUE;
            continue;
        }
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        status = open_builtin_so_file( ptr, &attr, module, image_info,
                                       search_machine, load_machine, prefer_native );
        if (status == STATUS_NOT_SUPPORTED) found_image = TRUE;
        else if (status != STATUS_DLL_NOT_FOUND) goto done;
    }

    if (found_image) status = STATUS_NOT_SUPPORTED;
    WARN( "cannot find builtin library for %s\n", debugstr_us(nt_name) );
done:
    if (NT_SUCCESS(status) && ext)
    {
        strcpy( ext, ".so" );
#ifdef __APPLE__
        if (winemetalgl_pe) ;
        else if (wine_so) set_builtin_unixlib_name( *module, wine_so );
        else if (d3dmetal_runtime_pe)
        {
            char *d3dmetal_unixlib = resolve_d3dmetal_unixlib_path( d3dmetal_module_for( ptr ));

            if (d3dmetal_unixlib)
            {
                NTSTATUS unix_status;

                set_builtin_unixlib_name( *module, d3dmetal_unixlib );
                if ((unix_status = load_builtin_unixlib_now( *module )))
                    ERR( "D3DMetal unixlib %s: %#lx\n", debugstr_a(d3dmetal_unixlib), (long)unix_status );
                free( d3dmetal_unixlib );
            }
        }
        else if (dxmt_runtime_pe)
        {
            /* DXMT modules use the runtime's winemetal.so; the others have no unix side */
            char *dxmt_unixlib = resolve_dxmt_unixlib_path( ptr );

            if (dxmt_unixlib)
            {
                set_builtin_unixlib_name( *module, dxmt_unixlib );
                TRACE( "DXMT unixlib %s -> %#lx\n", debugstr_a(dxmt_unixlib),
                       (long)load_builtin_unixlib_now( *module ));
                free( dxmt_unixlib );
            }
        }
        else
#endif
        set_builtin_unixlib_name( *module, ptr );
    }
#ifdef __APPLE__
    free( wine_so );
#endif
    free( file );
    return status;
}


/***********************************************************************
 *           load_builtin
 *
 * Load the builtin dll if specified by load order configuration.
 * Return STATUS_IMAGE_ALREADY_LOADED if we should keep the native one that we have found.
 */
NTSTATUS load_builtin( struct pe_mapping_info *pe_mapping, USHORT machine,
                       SECTION_IMAGE_INFORMATION *info, void **module, SIZE_T *size,
                       ULONG_PTR limit_low, ULONG_PTR limit_high, off_t offset )
{
    NTSTATUS status;
    USHORT sysdir_machine, search_machine = pe_mapping->image.machine;
    BOOL is_system_dir = is_system_dir_path( &pe_mapping->nt_name, &sysdir_machine );
    enum loadorder loadorder = get_load_order( &pe_mapping->nt_name, is_system_dir, pe_mapping );

    if (loadorder == LO_DISABLED) return STATUS_DLL_NOT_FOUND;

    if (pe_mapping->image.wine_builtin)
    {
        if (loadorder == LO_NATIVE) return STATUS_DLL_NOT_FOUND;
        loadorder = LO_BUILTIN_NATIVE;  /* load builtin, then fallback to the file we found */
    }
    else if (pe_mapping->image.wine_fakedll)
    {
        TRACE( "%s is a fake Wine dll\n", debugstr_us(&pe_mapping->nt_name) );
        if (loadorder == LO_NATIVE) return STATUS_DLL_NOT_FOUND;
        loadorder = LO_BUILTIN;  /* builtin with no fallback since mapping a fake dll is not useful */
    }

    if (current_machine == IMAGE_FILE_MACHINE_ARM64 && search_machine == IMAGE_FILE_MACHINE_AMD64)
    {
        /* force loading the x64 version of the builtin */
        if (!pe_mapping->image.is_hybrid && !machine) machine = IMAGE_FILE_MACHINE_AMD64;
        /* but make sure we load from the aarch64 builtin directory */
        search_machine = IMAGE_FILE_MACHINE_ARM64;
    }

    switch (loadorder)
    {
    case LO_NATIVE:
    case LO_NATIVE_BUILTIN:
        return STATUS_IMAGE_ALREADY_LOADED;
    case LO_BUILTIN:
        return find_builtin_dll( &pe_mapping->nt_name, &pe_mapping->exp_name, module, size, info,
                                 limit_low, limit_high, search_machine, machine, FALSE, offset );
    default:
        status = find_builtin_dll( &pe_mapping->nt_name, &pe_mapping->exp_name, module, size, info,
                                   limit_low, limit_high, search_machine, machine,
                                   (loadorder == LO_DEFAULT), offset );
        if (status == STATUS_DLL_NOT_FOUND || status == STATUS_NOT_SUPPORTED)
            return STATUS_IMAGE_ALREADY_LOADED;
        return status;
    }
}


/***********************************************************************
 *           load_unixlib_by_name
 */
NTSTATUS load_unixlib_by_name( const UNICODE_STRING *nt_name, void **handle_ret )
{
    unsigned int i, pos, maxlen = 0;
    unsigned int len = nt_name->Length / sizeof(WCHAR);
    const char *so_dir = get_so_dir( current_machine );
    char *ptr = NULL, *file, *ext = NULL;
    void *handle = NULL;

    if (!len) return STATUS_DLL_NOT_FOUND;

    for (i = 0; i < len; i++) if (nt_name->Buffer[i] == '/' || nt_name->Buffer[i] == '\\') break;

    if (i < len)  /* explicit path */
    {
        UNICODE_STRING true_nt_name;
        OBJECT_ATTRIBUTES attr;

        InitializeObjectAttributes( &attr, (UNICODE_STRING *)nt_name, 0, 0, NULL );
        if (!get_nt_and_unix_names( &attr, &true_nt_name, &file, FILE_OPEN, FALSE ))
            handle = dlopen( file, RTLD_NOW );
        free( true_nt_name.Buffer );
        goto done;
    }

    if (build_dir) maxlen = strlen(build_dir) + sizeof("/dlls/") + len;
    maxlen = max( maxlen, dll_path_maxlen + 1 ) + len + sizeof("/aarch64-unix") + sizeof(".so");

    if (!(file = malloc( maxlen ))) return STATUS_NO_MEMORY;

    pos = maxlen - len - 4;
    ext = file + pos + len;
    /* we don't want to depend on the current codepage here */
    for (i = 0; i < len; i++)
    {
        if (nt_name->Buffer[i] > 127) goto done;
        file[pos + i] = (char)nt_name->Buffer[i];
        if (file[pos + i] >= 'A' && file[pos + i] <= 'Z') file[pos + i] += 'a' - 'A';
        else if (file[pos + i] == '.') ext = file + pos + i;
    }
    file[pos + len] = 0;
    file[--pos] = '/';

    if (build_dir)
    {
        ptr = prepend_build_dir_path( file + pos, ".so", "", "/dlls", build_dir );
        strcpy( ext, ".so" );
        if ((handle = dlopen( ptr, RTLD_NOW ))) goto done;
    }

    strcpy( ext, ".so" );
    for (i = 0; dll_paths[i]; i++)
    {
        ptr = prepend( file + pos, so_dir, strlen(so_dir) );
        ptr = prepend( ptr, dll_paths[i], strlen(dll_paths[i]) );
        if ((handle = dlopen( ptr, RTLD_NOW ))) goto done;

        ptr = prepend( file + pos, dll_paths[i], strlen(dll_paths[i]) );
        if ((handle = dlopen( ptr, RTLD_NOW ))) goto done;
    }

 done:
    free( file );
    if (!handle) return STATUS_DLL_NOT_FOUND;
    *handle_ret = handle;
    return STATUS_SUCCESS;
}


/***************************************************************************
 *	get_machine_wow64_dir
 *
 * cf. GetSystemWow64Directory2.
 */
static const WCHAR *get_machine_wow64_dir( WORD machine )
{
    static const WCHAR system32[] = {'\\','?','?','\\','C',':','\\','w','i','n','d','o','w','s','\\','s','y','s','t','e','m','3','2','\\',0};
    static const WCHAR syswow64[] = {'\\','?','?','\\','C',':','\\','w','i','n','d','o','w','s','\\','s','y','s','w','o','w','6','4','\\',0};
    static const WCHAR sysarm32[] = {'\\','?','?','\\','C',':','\\','w','i','n','d','o','w','s','\\','s','y','s','a','r','m','3','2','\\',0};

    if (machine == native_machine) machine = IMAGE_FILE_MACHINE_TARGET_HOST;

    switch (machine)
    {
    case IMAGE_FILE_MACHINE_TARGET_HOST: return system32;
    case IMAGE_FILE_MACHINE_I386:        return syswow64;
    case IMAGE_FILE_MACHINE_ARMNT:       return sysarm32;
    default: return NULL;
    }
}


/***************************************************************************
 *	is_system_dir_path
 *
 * Check if path is inside a system directory, to support loading builtins
 * when the corresponding file doesn't exist yet.
 */
BOOL is_system_dir_path( const UNICODE_STRING *path, WORD *machine )
{
    unsigned int i, len = path->Length / sizeof(WCHAR), dirlen;
    const WCHAR *sysdir, *p = path->Buffer;

    for (i = 0; i < supported_machines_count; i++)
    {
        sysdir = get_machine_wow64_dir( supported_machines[i] );
        if (!sysdir) continue;
        dirlen = wcslen( sysdir );
        if (len <= dirlen) continue;
        if (wcsnicmp( p, sysdir, dirlen )) continue;
        /* check for remaining path components */
        for (p += dirlen, len -= dirlen; len; p++, len--) if (*p == '\\') return FALSE;
        *machine = supported_machines[i];
        return TRUE;
    }
    return FALSE;
}


/***********************************************************************
 *           load_main_exe
 */
NTSTATUS load_main_exe( UNICODE_STRING *nt_name, USHORT load_machine )
{
    NTSTATUS status = STATUS_DLL_NOT_FOUND;
    OBJECT_ATTRIBUTES attr;
    char *unix_name;
    HANDLE mapping;
    UNICODE_STRING true_nt_name;
    SIZE_T size = 0;
    USHORT search_machine;
    BOOL is_system_dir = is_system_dir_path( nt_name, &search_machine );
    enum loadorder loadorder = get_load_order( nt_name, is_system_dir, NULL );

    if (loadorder == LO_DISABLED) NtTerminateProcess( GetCurrentProcess(), status );

    InitializeObjectAttributes( &attr, nt_name, OBJ_CASE_INSENSITIVE, 0, NULL );
    if (!get_nt_and_unix_names( &attr, &true_nt_name, &unix_name, FILE_OPEN, FALSE ))
        status = open_dll_file( unix_name, &attr, &mapping );

    if (!status)
    {
        status = virtual_map_main_module( mapping, load_machine );
        if (status == STATUS_IMAGE_MACHINE_TYPE_MISMATCH && main_image_info.ComPlusNativeReady)
        {
            main_image_info.Machine = is_machine_64bit( native_machine ) ? IMAGE_FILE_MACHINE_AMD64 : native_machine;
            status = STATUS_SUCCESS;
        }
        NtClose( mapping );
    }
    else if (status == STATUS_INVALID_IMAGE_NOT_MZ && loadorder != LO_NATIVE)
    {
        status = open_main_image_so_file( unix_name, attr.ObjectName );
    }
    free( unix_name );
    free( true_nt_name.Buffer );

    switch (status)
    {
    case STATUS_DLL_NOT_FOUND:
    case STATUS_INVALID_IMAGE_FORMAT:
    case STATUS_NOT_SUPPORTED:
        /* if path is in system dir, we can load the builtin even if the file itself doesn't exist */
        if (loadorder != LO_NATIVE && is_prefix_bootstrap && is_system_dir)
            status = find_builtin_dll( nt_name, NULL, &main_module, &size, &main_image_info, 0, 0,
                                       search_machine, load_machine, FALSE, 0 );
        break;
    }
    return status;
}


/***********************************************************************
 *           load_start_exe
 *
 * Load start.exe as main image.
 */
NTSTATUS load_start_exe( UNICODE_STRING *nt_name )
{
    static const WCHAR startW[] = {'s','t','a','r','t','.','e','x','e',0};
    unsigned int status;
    SIZE_T size;
    WCHAR *image = malloc( sizeof("\\??\\C:\\windows\\system32\\start.exe") * sizeof(WCHAR) );

    wcscpy( image, get_machine_wow64_dir( current_machine ));
    wcscat( image, startW );
    init_unicode_string( nt_name, image );
    status = find_builtin_dll( nt_name, NULL, &main_module, &size,
                               &main_image_info, 0, 0, current_machine, 0, FALSE, 0 );
    if (!NT_SUCCESS(status))
    {
        MESSAGE( "wine: failed to load start.exe: %x\n", status );
        NtTerminateProcess( GetCurrentProcess(), status );
    }
    return status;
}

static ULONG_PTR find_ordinal_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports, DWORD ordinal )
{
    const DWORD *functions = (const DWORD *)((BYTE *)module + exports->AddressOfFunctions);

    if (ordinal >= exports->NumberOfFunctions) return 0;
    if (!functions[ordinal]) return 0;
    return (ULONG_PTR)module + functions[ordinal];
}

static ULONG_PTR find_named_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports,
                                    const char *name )
{
    const WORD *ordinals = (const WORD *)((BYTE *)module + exports->AddressOfNameOrdinals);
    const DWORD *names = (const DWORD *)((BYTE *)module + exports->AddressOfNames);
    int min = 0, max = exports->NumberOfNames - 1;

    while (min <= max)
    {
        int res, pos = (min + max) / 2;
        char *ename = (char *)module + names[pos];
        if (!(res = strcmp( ename, name ))) return find_ordinal_export( module, exports, ordinals[pos] );
        if (res > 0) max = pos - 1;
        else min = pos + 1;
    }
    return 0;
}

static inline void *get_rva( void *module, ULONG addr )
{
    return (BYTE *)module + addr;
}

static const void *get_module_data_dir( HMODULE module, ULONG dir, ULONG *size )
{
    const IMAGE_NT_HEADERS *nt = get_rva( module, ((IMAGE_DOS_HEADER *)module)->e_lfanew );
    const IMAGE_DATA_DIRECTORY *data;

    if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        data = &((const IMAGE_NT_HEADERS64 *)nt)->OptionalHeader.DataDirectory[dir];
    else if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        data = &((const IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.DataDirectory[dir];
    else
        return NULL;
    if (!data->VirtualAddress || !data->Size) return NULL;
    if (size) *size = data->Size;
    return get_rva( module, data->VirtualAddress );
}

/***********************************************************************
 *           load_ntdll_functions
 */
static void load_ntdll_functions( HMODULE module )
{
    void **p__wine_syscall_dispatcher;
    void **p__wine_unix_call_dispatcher;
    void **p__wine_unix_call_dispatcher_arm64ec = NULL;
    struct qpc_arm64_info *p__wine_qpc_arm64_info = NULL;
    unixlib_handle_t *p__wine_unixlib_handle;
    struct _KUSER_SHARED_DATA **p__wine_user_shared_data;
    const IMAGE_EXPORT_DIRECTORY *exports;

    exports = get_module_data_dir( module, IMAGE_DIRECTORY_ENTRY_EXPORT, NULL );
    assert( exports );

#define GET_FUNC(name) \
    if (!(p##name = (void *)find_named_export( module, exports, #name ))) \
        ERR( "%s not found\n", #name )

    GET_FUNC( DbgUiRemoteBreakin );
    GET_FUNC( KiRaiseUserExceptionDispatcher );
    GET_FUNC( KiUserExceptionDispatcher );
    GET_FUNC( KiUserApcDispatcher );
    GET_FUNC( KiUserCallbackDispatcher );
    GET_FUNC( LdrInitializeThunk );
    GET_FUNC( LdrSystemDllInitBlock );
    GET_FUNC( RtlUserThreadStart );
    GET_FUNC( __wine_ctrl_routine );
    GET_FUNC( __wine_syscall_dispatcher );
    GET_FUNC( __wine_unix_call_dispatcher );
    GET_FUNC( __wine_unixlib_handle );
    GET_FUNC( __wine_user_shared_data );
    if (is_arm64ec())
    {
        GET_FUNC( __wine_unix_call_dispatcher_arm64ec );
        GET_FUNC( KiUserEmulationDispatcher );
        GET_FUNC( __wine_qpc_arm64_info );
    }
    *p__wine_syscall_dispatcher = __wine_syscall_dispatcher;
    *p__wine_unixlib_handle = (UINT_PTR)unix_call_funcs;
    *p__wine_user_shared_data = user_shared_data;
    if (p__wine_unix_call_dispatcher_arm64ec)
    {
        /* redirect __wine_unix_call_dispatcher to __wine_unix_call_dispatcher_arm64ec */
        *p__wine_unix_call_dispatcher = *p__wine_unix_call_dispatcher_arm64ec;
        *p__wine_unix_call_dispatcher_arm64ec = __wine_unix_call_dispatcher;
    }
    else *p__wine_unix_call_dispatcher = __wine_unix_call_dispatcher;
    if (p__wine_qpc_arm64_info) init_qpc_arm64_info( p__wine_qpc_arm64_info );
#undef GET_FUNC
}


/***********************************************************************
 *           load_ntdll_wow64_functions
 */
static void load_ntdll_wow64_functions( HMODULE module )
{
    const IMAGE_EXPORT_DIRECTORY *exports;

    exports = get_module_data_dir( module, IMAGE_FILE_EXPORT_DIRECTORY, NULL );
    assert( exports );

    pLdrSystemDllInitBlock->ntdll_handle = (ULONG_PTR)module;

#define GET_FUNC(name) pLdrSystemDllInitBlock->p##name = find_named_export( module, exports, #name )
    GET_FUNC( KiUserApcDispatcher );
    GET_FUNC( KiUserCallbackDispatcher );
    GET_FUNC( KiUserExceptionDispatcher );
    GET_FUNC( LdrInitializeThunk );
    GET_FUNC( LdrSystemDllInitBlock );
    GET_FUNC( RtlUserThreadStart );
    GET_FUNC( RtlpFreezeTimeBias );
    GET_FUNC( RtlpQueryProcessDebugInformationRemote );
#undef GET_FUNC

    p__wine_ctrl_routine = (void *)find_named_export( module, exports, "__wine_ctrl_routine" );

#ifdef _WIN64
    {
        unixlib_handle_t *p__wine_unixlib_handle = (void *)find_named_export( module, exports,
                                                                              "__wine_unixlib_handle" );
        *p__wine_unixlib_handle = (UINT_PTR)unix_call_wow64_funcs;
    }
#endif

    /* also set the 32-bit LdrSystemDllInitBlock */
    memcpy( (void *)(ULONG_PTR)pLdrSystemDllInitBlock->pLdrSystemDllInitBlock,
            pLdrSystemDllInitBlock, sizeof(*pLdrSystemDllInitBlock) );
}


/***********************************************************************
 *           redirect_arm64ec_rva
 *
 * Redirect an address through the arm64ec redirection table.
 */
ULONG_PTR redirect_arm64ec_rva( void *base, ULONG_PTR rva, const IMAGE_ARM64EC_METADATA *metadata )
{
    const IMAGE_ARM64EC_REDIRECTION_ENTRY *map = get_rva( base, metadata->RedirectionMetadata );
    int min = 0, max = metadata->RedirectionMetadataCount - 1;

    while (min <= max)
    {
        int pos = (min + max) / 2;
        if (map[pos].Source == rva) return map[pos].Destination;
        if (map[pos].Source < rva) min = pos + 1;
        else max = pos - 1;
    }
    return rva;
}


/***********************************************************************
 *           redirect_ntdll_functions
 *
 * Redirect ntdll functions on arm64ec.
 */
static void redirect_ntdll_functions( HMODULE module )
{
    const IMAGE_LOAD_CONFIG_DIRECTORY *loadcfg;
    const IMAGE_ARM64EC_METADATA *metadata;

    if (!(loadcfg = get_module_data_dir( module, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, NULL ))) return;
    if (!(metadata = (void *)loadcfg->CHPEMetadataPointer)) return;
#define REDIRECT(name) \
    p##name = get_rva( module, redirect_arm64ec_rva( module, (char *)p##name - (char *)module, metadata ))
    REDIRECT( DbgUiRemoteBreakin );
    REDIRECT( KiRaiseUserExceptionDispatcher );
    REDIRECT( KiUserExceptionDispatcher );
    REDIRECT( KiUserApcDispatcher );
    REDIRECT( KiUserCallbackDispatcher );
    REDIRECT( KiUserEmulationDispatcher );
    REDIRECT( LdrInitializeThunk );
    REDIRECT( RtlUserThreadStart );
#undef REDIRECT
}


/***********************************************************************
 *           load_ntdll
 */
static void load_ntdll(void)
{
    static WCHAR path[] = {'\\','?','?','\\','C',':','\\','w','i','n','d','o','w','s','\\',
                           's','y','s','t','e','m','3','2','\\','n','t','d','l','l','.','d','l','l',0};
    const char *pe_dir = get_pe_dir( current_machine );
    USHORT machine = current_machine;
    unsigned int status;
    SECTION_IMAGE_INFORMATION info;
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING str;
    void *module;
    SIZE_T size = 0;
    char *name = NULL;

    init_unicode_string( &str, path );
    InitializeObjectAttributes( &attr, &str, 0, 0, NULL );

    if (build_dir) asprintf( &name, "%s%s/ntdll.dll", ntdll_dir, pe_dir );
    else asprintf( &name, "%s%s/ntdll.dll", dll_dir, pe_dir );

    if (is_arm64ec()) machine = main_image_info.Machine;
    status = open_builtin_pe_file( name, &attr, &module, &size, &info, 0, 0, machine, FALSE, 0 );
    if (status == STATUS_DLL_NOT_FOUND)
    {
        free( name );
        asprintf( &name, "%s/ntdll.dll%c.so", ntdll_dir, 0 );
        status = open_builtin_so_file( name, &attr, &module, &info, machine, 0, FALSE );
    }
    if (status == STATUS_IMAGE_NOT_AT_BASE) status = virtual_relocate_module( module );
    if (status) fatal_error( "failed to load %s error %x\n", name, status );
    free( name );
    load_ntdll_functions( module );
    if (is_arm64ec()) redirect_ntdll_functions( module );
}


/***********************************************************************
 *           load_apiset_dll
 */
static void load_apiset_dll(void)
{
    static WCHAR path[] = {'\\','?','?','\\','C',':','\\','w','i','n','d','o','w','s','\\',
                           's','y','s','t','e','m','3','2','\\',
                           'a','p','i','s','e','t','s','c','h','e','m','a','.','d','l','l',0};
    const char *pe_dir = get_pe_dir( current_machine );
    const IMAGE_NT_HEADERS *nt;
    const IMAGE_SECTION_HEADER *sec;
    API_SET_NAMESPACE *map;
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING str;
    unsigned int status;
    HANDLE handle, mapping;
    SIZE_T size;
    char *name = NULL;
    void *ptr;
    UINT i;

    init_unicode_string( &str, path );
    InitializeObjectAttributes( &attr, &str, 0, 0, NULL );

    if (build_dir) asprintf( &name, "%s/dlls/apisetschema%s/apisetschema.dll", build_dir, pe_dir );
    else asprintf( &name, "%s%s/apisetschema.dll", dll_dir, pe_dir );
    status = open_unix_file( &handle, name, GENERIC_READ | SYNCHRONIZE, &attr, 0,
                             FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_OPEN,
                             FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 );
    free( name );

    if (!status)
    {
        status = NtCreateSection( &mapping, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY | SECTION_MAP_READ,
                                  NULL, NULL, PAGE_READONLY, SEC_COMMIT, handle );
        NtClose( handle );
    }
    if (!status)
    {
        status = map_section( mapping, &ptr, &size, PAGE_READONLY );
        NtClose( mapping );
    }
    if (!status)
    {
        nt = get_rva( ptr, ((IMAGE_DOS_HEADER *)ptr)->e_lfanew );
        sec = IMAGE_FIRST_SECTION( nt );

        for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        {
            if (memcmp( (char *)sec->Name, ".apiset", 8 )) continue;
            map = (API_SET_NAMESPACE *)((char *)ptr + sec->PointerToRawData);
            if (sec->PointerToRawData < size &&
                size - sec->PointerToRawData >= sec->Misc.VirtualSize &&
                map->Version == 6 &&
                map->Size <= sec->Misc.VirtualSize)
            {
                peb->ApiSetMap = map;
                if (wow_peb) wow_peb->ApiSetMap = PtrToUlong(map);
                TRACE( "loaded %s apiset at %p\n", debugstr_w(path), map );
                return;
            }
            break;
        }
        NtUnmapViewOfSection( NtCurrentProcess(), ptr );
        status = STATUS_APISET_NOT_PRESENT;
    }
    ERR( "failed to load apiset: %x\n", status );
}


/***********************************************************************
 *           load_wow64_ntdll
 */
static void load_wow64_ntdll( USHORT machine )
{
    static const WCHAR ntdllW[] = {'n','t','d','l','l','.','d','l','l',0};
    SECTION_IMAGE_INFORMATION info;
    UNICODE_STRING nt_name;
    void *module;
    unsigned int status;
    SIZE_T size;
    const WCHAR *wow64_dir;
    WCHAR *path;

    if (machine == current_machine) return;
    if (!(wow64_dir = get_machine_wow64_dir( machine ))) return;

    path = malloc( sizeof("\\??\\C:\\windows\\system32\\ntdll.dll") * sizeof(WCHAR) );
    wcscpy( path, wow64_dir );
    wcscat( path, ntdllW );
    init_unicode_string( &nt_name, path );
    status = find_builtin_dll( &nt_name, NULL, &module, &size, &info, 0, 0, machine, 0, FALSE, 0 );
    if (status == STATUS_IMAGE_NOT_AT_BASE) status = virtual_relocate_module( module );
    if (status) fatal_error( "failed to load %s error %x\n", debugstr_w(path), status );
    load_ntdll_wow64_functions( module );
    TRACE("loaded %s at %p\n", debugstr_w(path), module );
    free( path );
}


/***********************************************************************
 *           get_image_address
 */
static ULONG_PTR get_image_address(void)
{
#ifdef HAVE_GETAUXVAL
    ULONG_PTR size, num, phdr_addr = getauxval( AT_PHDR );
    ElfW(Phdr) *phdr;

    if (!phdr_addr) return 0;
    phdr = (ElfW(Phdr) *)phdr_addr;
    size = getauxval( AT_PHENT );
    num = getauxval( AT_PHNUM );
    while (num--)
    {
        if (phdr->p_type == PT_PHDR) return phdr_addr - phdr->p_offset;
        phdr = (ElfW(Phdr) *)((char *)phdr + size);
    }
#elif defined(__APPLE__) && defined(TASK_DYLD_INFO)
    struct task_dyld_info dyld_info;
    mach_msg_type_number_t size = TASK_DYLD_INFO_COUNT;

    if (task_info(mach_task_self(), TASK_DYLD_INFO, (task_info_t)&dyld_info, &size) == KERN_SUCCESS)
        return dyld_info.all_image_info_addr;
#endif
    return 0;
}

#ifdef __APPLE__
/* MetalSharp: a game whose Easy Anti-Cheat switch is on runs on the Linux engine (wine -linuxhost), which EAC supports,
 * while the launcher that starts it stays on this Wine, where it is signed in. MetalSharp's launch.env beside the game
 * says so (METALSHARP_LINUXHOST_HANDOFF=1, with the engine's settings: LINUXHOST_EAC, LINUXHOST_TWIN_PREFIX,
 * METALSHARP_INSTALL_DIR). Once its parent's CreateProcess has succeeded, the process hands the program, its
 * arguments (the launcher's sign-in among them) and its folder to bin/wine-linuxhost and stays as a stand-in
 * until the engine's session ends, so the launcher sees the game running, and ends with its status; the session
 * ends when the stand-in does (LINUXHOST_STANDIN_PID). Nothing of the
 * game runs here. Only the program whose folder's launch.env asks is handed over: the request is not passed on. */
BOOL metalsharp_linuxhost_handoff = FALSE;

/* the Unix path of a DOS path (resolved), malloc'd, or NULL */
static char *handoff_unix_path( const WCHAR *dos, USHORT length )
{
    WCHAR *copy = malloc( length + sizeof(WCHAR) );
    char *unix_name = NULL, *resolved = NULL;

    if (!copy) return NULL;
    memcpy( copy, dos, length );
    copy[length / sizeof(WCHAR)] = 0;
    if (!ntdll_get_unix_file_name( copy, &unix_name, FILE_OPEN ))
    {
        resolved = realpath( unix_name, NULL );
        if (!resolved) resolved = unix_name, unix_name = NULL;
    }
    free( unix_name );
    free( copy );
    return resolved;
}

/* one argument of a Windows command line (CommandLineToArgvW's rules after the program's name) as UTF-8, malloc'd;
 * *pos moves past it */
static char *handoff_next_argument( const WCHAR *cmd, size_t len, size_t *pos )
{
    WCHAR *arg = malloc( (len + 1) * sizeof(WCHAR) );
    size_t i = *pos, n = 0, slashes;
    BOOL quoted = FALSE;
    char *utf8;
    int size;

    if (!arg) return NULL;
    while (i < len && (cmd[i] == ' ' || cmd[i] == '\t')) i++;
    if (i >= len) { free( arg ); *pos = len; return NULL; }
    while (i < len && (quoted || (cmd[i] != ' ' && cmd[i] != '\t')))
    {
        for (slashes = 0; i < len && cmd[i] == '\\'; i++) slashes++;
        if (i < len && cmd[i] == '"')
        {
            while (slashes >= 2) { arg[n++] = '\\'; slashes -= 2; }
            if (slashes) arg[n++] = '"';
            else if (quoted && i + 1 < len && cmd[i + 1] == '"') { arg[n++] = '"'; i++; }
            else quoted = !quoted;
            i++;
        }
        else
        {
            while (slashes--) arg[n++] = '\\';
            if (i < len && (quoted || (cmd[i] != ' ' && cmd[i] != '\t'))) arg[n++] = cmd[i++];
        }
    }
    *pos = i;
    size = n * 3 + 1;
    if ((utf8 = malloc( size )))
    {
        int out = ntdll_wcstoumbs( arg, n, utf8, size - 1, FALSE );
        utf8[out < 0 ? 0 : out] = 0;
    }
    free( arg );
    return utf8;
}

void metalsharp_handoff_to_linuxhost(void)
{
    RTL_USER_PROCESS_PARAMETERS *params = peb->ProcessParameters;
    const WCHAR *cmd = params->CommandLine.Buffer;
    size_t len = params->CommandLine.Length / sizeof(WCHAR), pos = 0, count = 0;
    char *front = bin_dir ? build_path( bin_dir, "wine-linuxhost" ) : NULL;
    char *program = handoff_unix_path( params->ImagePathName.Buffer, params->ImagePathName.Length );
    char *folder = handoff_unix_path( params->CurrentDirectory.DosPath.Buffer,
                                      params->CurrentDirectory.DosPath.Length );
    const char *name = program ? strrchr( program, '/' ) : NULL;
    char **argv = calloc( len / 2 + 4, sizeof(*argv) ), *arg, standin[16];
    int status = 1, wstatus;
    pid_t pid;

    if (!front || access( front, X_OK ) || !program || !argv)
    {
        MESSAGE( "MetalSharp: this program was to run on the Linux engine, which this Wine does not have\n" );
        NtTerminateProcess( GetCurrentProcess(), 1 );
        exit( 1 );
    }
    argv[count++] = front;
    argv[count++] = program;
    /* the program's own name first, as CommandLineToArgvW reads it: up to the closing quote, or the first blank */
    if (len && cmd[0] == '"')
    {
        for (pos = 1; pos < len && cmd[pos] != '"'; pos++) ;
        if (pos < len) pos++;
    }
    else while (pos < len && cmd[pos] != ' ' && cmd[pos] != '\t') pos++;
    while ((arg = handoff_next_argument( cmd, len, &pos ))) argv[count++] = arg;
    argv[count] = NULL;

    /* the arguments carry the launcher's sign-in: only the program's name is written */
    MESSAGE( "MetalSharp: %s goes to the Linux engine (Easy Anti-Cheat); this process stands for it\n",
             name ? name + 1 : program );
    /* the engine's session ends when this stand-in does (its launcher, or MetalSharp, stopped the game) */
    snprintf( standin, sizeof(standin), "%d", (int)getpid() );
    setenv( "LINUXHOST_STANDIN_PID", standin, 1 );
    if (!(pid = fork()))
    {
        if (folder) chdir( folder );
        execv( front, argv );
        _exit( 127 );
    }
    if (pid > 0)
    {
        while (waitpid( pid, &wstatus, 0 ) == -1 && errno == EINTR) ;
        status = WIFEXITED( wstatus ) ? WEXITSTATUS( wstatus ) : 1;
    }
    NtTerminateProcess( GetCurrentProcess(), status );
    exit( status );
}
#endif

/***********************************************************************
 *           start_main_thread
 */
static void start_main_thread(void)
{
    struct thread_data *data = virtual_alloc_first_thread_data();

    server_init_process( data );
    virtual_map_user_shared_data();
    init_cpu_info();
    init_files();
#if defined(__linux__) && defined(__x86_64__)
    set_thread_teb( data->teb );
#endif
    init_startup_info();
    dbg_init();
    *(ULONG_PTR *)&peb->CloudFileFlags = get_image_address();
    set_load_order_app_name( main_wargv[0] );
#ifdef __APPLE__
    init_process_graphics_backend( main_wargv[0] );
#endif
    init_thread_stack( data->teb, 0, 0, 0 );
    NtCreateKeyedEvent( &keyed_event, GENERIC_READ | GENERIC_WRITE, NULL, 0 );
    load_ntdll();
    load_wow64_ntdll( main_image_info.Machine );
    load_apiset_dll();
    server_init_process_done();
}


#ifdef __APPLE__
static void *apple_wine_thread( void *arg )
{
    start_main_thread();
    return NULL;
}

/***********************************************************************
 *           apple_create_wine_thread
 *
 * Spin off a secondary thread to complete Wine initialization, leaving
 * the original thread for the Mac frameworks.
 *
 * Invoked as a CFRunLoopSource perform callback.
 */
static void apple_create_wine_thread( void *arg )
{
    pthread_t thread;
    pthread_attr_t attr;

    pthread_attr_init( &attr );
    pthread_attr_setdetachstate( &attr, PTHREAD_CREATE_JOINABLE );
    set_thread_qos_attr( &attr );
    if (pthread_create( &thread, &attr, apple_wine_thread, NULL )) exit(1);
    pthread_attr_destroy( &attr );
}


/***********************************************************************
 *           apple_main_thread
 *
 * Park the process's original thread in a Core Foundation run loop for
 * use by the Mac frameworks, especially receiving and handling
 * distributed notifications.  Spin off a new thread for the rest of the
 * Wine initialization.
 */
static void apple_main_thread(void)
{
    CFRunLoopSourceContext source_context = { 0 };
    CFRunLoopSourceRef source;

    if (!pthread_main_np()) return;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    /* Multi-processing Services can get confused about the main thread if the
     * first time it's used is on a secondary thread.  Use it here to make sure
     * that doesn't happen. */
    MPTaskIsPreemptive(MPCurrentTaskID());
#pragma clang diagnostic pop

    /* Give ourselves the best chance of having the distributed notification
     * center scheduled on this thread's run loop.  In theory, it's scheduled
     * in the first thread to ask for it. */
    CFNotificationCenterGetDistributedCenter();

    /* We use this run loop source for two purposes.  First, a run loop exits
     * if it has no more sources scheduled.  So, we need at least one source
     * to keep the run loop running.  Second, although it's not critical, it's
     * preferable for the Wine initialization to not proceed until we know
     * the run loop is running.  So, we signal our source immediately after
     * adding it and have its callback spin off the Wine thread. */
    source_context.perform = apple_create_wine_thread;
    source = CFRunLoopSourceCreate( NULL, 0, &source_context );
    CFRunLoopAddSource( CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes );
    CFRunLoopSourceSignal( source );
    CFRelease( source );
    CFRunLoopRun(); /* Should never return, except on error. */
}
#endif  /* __APPLE__ */


#if defined(__linux__) && !defined(__ANDROID__) && (defined(__i386__) || defined(__arm__))

static void check_vmsplit( void *stack )
{
    if (stack < (void *)0x80000000)
    {
        /* if the stack is below 0x80000000, assume we can safely try a munmap there */
        if (munmap( (void *)0x80000000, 1 ) == -1 && errno == EINVAL)
            ERR( "Warning: memory above 0x80000000 doesn't seem to be accessible.\n"
                 "Wine requires a 3G/1G user/kernel memory split to work properly.\n" );
    }
}

static int pre_exec(void)
{
    int temp;

    check_vmsplit( &temp );
    return 1;  /* we have a preloader on x86/arm */
}

#elif (defined(__FreeBSD__) || defined (__FreeBSD_kernel__) || defined(__DragonFly__))

static int pre_exec(void)
{
    struct rlimit rl;

    rl.rlim_cur = 0x02000000;
    rl.rlim_max = 0x02000000;
    setrlimit( RLIMIT_DATA, &rl );
    return 1;
}

#elif defined(__APPLE__)

static int pre_exec(void)
{
    if (build_dir)
    {
        char *path = getenv( "DYLD_LIBRARY_PATH" );
        if (path) asprintf( &path, "%s/dlls/ntdll:%s/dlls/win32u:%s", build_dir, build_dir, path );
        else asprintf( &path, "%s/dlls/ntdll:%s/dlls/win32u", build_dir, build_dir );
        setenv( "DYLD_LIBRARY_PATH", path, 1 );
        return 1;
    }
#ifdef HAVE_WINE_PRELOADER
    return 1;
#else
    return 0;
#endif
}

#else

static int pre_exec(void)
{
#ifdef HAVE_WINE_PRELOADER
    return 1;  /* we have a preloader */
#else
    return 0;  /* no exec needed */
#endif
}

#endif


static void reexec_loader( int argc, char *argv[], char *extra_arg )
{
    WORD machine = current_machine;
    char **new_argv;

    /* have to exec if we have a preloader, or an argument, or if we are the initial wrapper */
    if (!pre_exec() && !extra_arg && dlsym( RTLD_DEFAULT, "wine_main_preload_info" )) return;

    if (extra_arg)
    {
        new_argv = malloc( (argc + 3) * sizeof(*argv) );
        memcpy( new_argv + 3, argv + 1, argc * sizeof(*argv) );
        new_argv[2] = extra_arg;
    }
    else
    {
        new_argv = malloc( (argc + 2) * sizeof(*argv) );
        memcpy( new_argv + 2, argv + 1, argc * sizeof(*argv) );
    }

    /* default to 32-bit loader to support 32-bit prefixes */
    if (machine == IMAGE_FILE_MACHINE_AMD64) machine = IMAGE_FILE_MACHINE_I386;

    loader_exec( new_argv, machine );
    fatal_error( "could not exec the wine loader\n" );
}

/***********************************************************************
 *           check_command_line
 *
 * Check if command line is one that needs to be handled specially.
 */
static void check_command_line( int argc, char *argv[] )
{
    char *basename;
    static const char usage[] =
        "Usage: wine PROGRAM [ARGUMENTS...]   Run the specified program\n"
        "       wine --help                   Display this help and exit\n"
        "       wine --version                Output version information and exit";

    if ((basename = strrchr( argv[0], '/' ))) basename++;
    else basename = argv[0];

    if (strcmp( basename, "wine" )) /* check if there's a builtin exe corresponding to the base name */
    {
        const char *pe_dir = get_pe_dir( current_machine );
        char *exe;

        if (build_dir)
        {
            asprintf( &exe, "%s/programs/%s%s/%s.exe", build_dir, basename, pe_dir, basename );
            if (!access( exe, R_OK )) reexec_loader( argc, argv, basename );
            free( exe );
        }
        else
        {
            for (int i = 0; dll_paths[i]; i++)
            {
                asprintf( &exe, "%s%s/%s.exe", dll_paths[i], pe_dir, basename );
                if (!access( exe, R_OK )) reexec_loader( argc, argv, basename );
                free( exe );
            }
        }
    }

    if (argc <= 1)
    {
        fprintf( stderr, "%s\n", usage );
        exit(1);
    }
    if (!strcmp( argv[1], "--help" ))
    {
        printf( "%s\n", usage );
        exit(0);
    }
    if (!strcmp( argv[1], "--version" ))
    {
        printf( "%s\n", wine_build );
        exit(0);
    }

    reexec_loader( argc, argv, NULL );
}


/***********************************************************************
 *           __wine_main
 *
 * Main entry point called by the wine loader.
 */
DECLSPEC_EXPORT void __wine_main( int argc, char *argv[] )
{
    main_argc = argc;
    main_argv = argv;

#ifdef __aarch64__
    /* MetalSharp Wine runs x86 code through FEX with its TSO emulation (ordered loads and stores, not
     * the hardware TSO macOS keeps to Rosetta): programs whose threads hand data over with plain
     * stores lose it without x86's ordering (Red Dead Redemption 2's job queues dropped work and the
     * game hung). FEX reads its configuration from the process environment; an explicit
     * FEX_TSOENABLED=0 still turns it off. */
    setenv( "FEX_TSOENABLED", "1", 0 );
    /* Keep FEX's second-level block lookup cache: games with large code footprints (Unity,
     * Mono) otherwise take the slow lookup path on every L1 miss of an indirect branch. */
    setenv( "FEX_DISABLEL2CACHE", "0", 0 );
    /* Keep FEX's per-thread L1 block lookup cache at its full size. The dynamic sizing only counts
     * lookups that reach C++, which the dispatcher's inline L2 refill hides, so it stays at its minimum
     * and indirect calls across a large code footprint keep missing it (fexprobe bigfoot -13%). Its
     * pages are only touched in proportion to the guest code a thread runs. */
    setenv( "FEX_DYNAMICL1CACHE", "0", 0 );
#endif

    init_paths();
    if (!getenv( "WINELOADERNOEXEC" ) || argc <= 1) check_command_line( argc, argv );
    unsetenv( "WINELOADERNOEXEC" );

#ifdef RLIMIT_NOFILE
    set_max_limit( RLIMIT_NOFILE );
#endif
#ifdef RLIMIT_AS
    set_max_limit( RLIMIT_AS );
#endif
#ifdef RLIMIT_NICE
    set_max_limit( RLIMIT_NICE );
#endif

    virtual_init();
    init_environment();

#ifdef __APPLE__
    apple_main_thread();
#endif
    start_main_thread();
}
