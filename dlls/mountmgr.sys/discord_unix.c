/*
 * Discord Rich Presence: the Unix socket of the host's Discord
 *
 * Copyright 2026 MetalSharp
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

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "mountmgr.h"
#include "unixlib.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mountmgr);

struct discord_conn
{
    int  fd;
    int  mark;          /* locked while the game shows an activity, -1 without one */
    char mark_path[PATH_MAX];
};

/* the user's own temporary folder, whatever TMPDIR says */
static BOOL get_user_temp_dir( char *dir, size_t size )
{
#ifdef _CS_DARWIN_USER_TEMP_DIR
    size_t len = confstr( _CS_DARWIN_USER_TEMP_DIR, dir, size );
    return len > 1 && len <= size;
#else
    return FALSE;
#endif
}

static int connect_in_dir( const char *dir )
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct timeval timeout = { .tv_sec = 5 };
    int i, fd, one = 1;

    for (i = 0; i < 10; i++)
    {
        if (snprintf( addr.sun_path, sizeof(addr.sun_path), "%s/discord-ipc-%d", dir, i ) >= sizeof(addr.sun_path))
            return -1;
        if ((fd = socket( AF_UNIX, SOCK_STREAM, 0 )) == -1) return -1;
        fcntl( fd, F_SETFD, FD_CLOEXEC );
        if (!connect( fd, (struct sockaddr *)&addr, sizeof(addr) ))
        {
#ifdef SO_NOSIGPIPE
            setsockopt( fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one) );
#endif
            setsockopt( fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout) );
            TRACE( "connected to %s\n", debugstr_a(addr.sun_path) );
            return fd;
        }
        close( fd );
    }
    return -1;
}

NTSTATUS discord_connect( void *args )
{
    const struct discord_connect_params *params = args;
    static const char * const vars[] = { "XDG_RUNTIME_DIR", "TMPDIR" };
    struct discord_conn *conn;
    char dir[PATH_MAX];
    const char *env;
    int i, fd = -1;

    for (i = 0; i < ARRAYSIZE(vars) && fd == -1; i++)
        if ((env = getenv( vars[i] )) && env[0]) fd = connect_in_dir( env );
    if (fd == -1 && get_user_temp_dir( dir, sizeof(dir) )) fd = connect_in_dir( dir );
    if (fd == -1) return STATUS_OBJECT_NAME_NOT_FOUND;

    if (!(conn = calloc( 1, sizeof(*conn) )))
    {
        close( fd );
        return STATUS_NO_MEMORY;
    }
    conn->fd = fd;
    conn->mark = -1;
    *params->conn = conn;
    return STATUS_SUCCESS;
}

NTSTATUS discord_send( void *args )
{
    const struct discord_data_params *params = args;
    const char *data = params->data;
    size_t size = params->size;

    while (size)
    {
        ssize_t ret = send( params->conn->fd, data, size, 0 );

        if (ret == -1 && errno == EINTR) continue;
        if (ret <= 0) return STATUS_PIPE_BROKEN;
        data += ret;
        size -= ret;
    }
    return STATUS_SUCCESS;
}

/* waits for data; none at the end of the connection */
NTSTATUS discord_recv( void *args )
{
    const struct discord_data_params *params = args;
    ssize_t ret;

    do ret = recv( params->conn->fd, params->data, params->size, 0 );
    while (ret == -1 && errno == EINTR);
    if (ret == -1) return STATUS_PIPE_BROKEN;
    *params->ret_size = ret;
    return STATUS_SUCCESS;
}

static void remove_mark( struct discord_conn *conn )
{
    if (conn->mark == -1) return;
    unlink( conn->mark_path );
    close( conn->mark );
    conn->mark = -1;
}

/* MetalSharp shows the game being played itself, unless the game does: it looks for a locked file in
 * metalsharp-discord in the user's temporary folder. The lock ends with this process, however it ends. */
NTSTATUS discord_show( void *args )
{
    const struct discord_show_params *params = args;
    struct discord_conn *conn = params->conn;
    char dir[PATH_MAX];
    size_t len;

    if (!params->shown)
    {
        remove_mark( conn );
        return STATUS_SUCCESS;
    }
    if (conn->mark != -1) return STATUS_SUCCESS;
    if (!get_user_temp_dir( dir, sizeof(dir) )) return STATUS_NOT_SUPPORTED;

    len = strlen( dir );
    if (snprintf( dir + len, sizeof(dir) - len, "/metalsharp-discord" ) >= sizeof(dir) - len)
        return STATUS_NAME_TOO_LONG;
    mkdir( dir, 0700 );
    if (snprintf( conn->mark_path, sizeof(conn->mark_path), "%s/%d-%d", dir, getpid(), conn->fd ) >=
        sizeof(conn->mark_path)) return STATUS_NAME_TOO_LONG;
    if ((conn->mark = open( conn->mark_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600 )) == -1)
        return errno_to_status( errno );
    flock( conn->mark, LOCK_EX | LOCK_NB );
    return STATUS_SUCCESS;
}

/* ends a discord_recv in another thread */
NTSTATUS discord_shutdown( void *args )
{
    struct discord_conn *conn = args;

    shutdown( conn->fd, SHUT_RDWR );
    return STATUS_SUCCESS;
}

NTSTATUS discord_close( void *args )
{
    struct discord_conn *conn = args;

    remove_mark( conn );
    close( conn->fd );
    free( conn );
    return STATUS_SUCCESS;
}
