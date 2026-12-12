/*
 * Discord Rich Presence: the pipe games look for Discord on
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

/* A Windows game with Discord support connects to \\.\pipe\discord-ipc-0, which Discord for Windows makes. Here the
 * pipe is made for the Discord app of the host, whose Unix socket speaks the same protocol: what comes in on one goes
 * out on the other. Each message is an opcode, a length (32 bits each, little endian) and that many bytes of JSON. */

#include <stdarg.h>

#include "mountmgr.h"
#include "unixlib.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mountmgr);

#define HEADER_SIZE 8
#define MAX_MESSAGE 0x100000
#define CHUNK_SIZE  0x4000

struct discord_client
{
    HANDLE               pipe;
    struct discord_conn *conn;
};

static const char *find_text( const char *str, const char *end, const char *text )
{
    SIZE_T len = strlen( text );

    for (; str + len <= end; str++) if (!memcmp( str, text, len )) return str;
    return NULL;
}

/* whether a message sets the activity; *shown is whether there is one then */
static BOOL sets_activity( const char *str, SIZE_T len, BOOL *shown )
{
    const char *end = str + len, *activity;

    if (!find_text( str, end, "\"SET_ACTIVITY\"" )) return FALSE;
    *shown = FALSE;
    if ((activity = find_text( str, end, "\"activity\"" )))
    {
        activity += strlen( "\"activity\"" );
        while (activity < end && (*activity == ' ' || *activity == ':')) activity++;
        *shown = activity < end && *activity == '{';
    }
    return TRUE;
}

/* ReadFile or WriteFile of a pipe opened for overlapped I/O, to its end */
static BOOL pipe_io( HANDLE pipe, HANDLE event, BOOL write, void *data, DWORD size, DWORD *done )
{
    OVERLAPPED ov = { .hEvent = event };
    BOOL ret = write ? WriteFile( pipe, data, size, NULL, &ov ) : ReadFile( pipe, data, size, NULL, &ov );

    if (!ret && GetLastError() != ERROR_IO_PENDING) return FALSE;
    return GetOverlappedResult( pipe, &ov, done, TRUE );
}

/* from Discord to the game, until either is gone */
static DWORD WINAPI discord_to_game_thread( void *arg )
{
    struct discord_client *client = arg;
    HANDLE event = CreateEventW( NULL, TRUE, FALSE, NULL );
    char *buffer = malloc( CHUNK_SIZE );
    ULONG size, pos;
    DWORD done;

    if (buffer && event)
    {
        struct discord_data_params params = { client->conn, buffer, CHUNK_SIZE, &size };

        while (!MOUNTMGR_CALL( discord_recv, &params ) && size)
        {
            for (pos = 0; pos < size; pos += done)
                if (!pipe_io( client->pipe, event, TRUE, buffer + pos, size - pos, &done )) goto done;
        }
    }
done:
    /* the game finds its end of the pipe closed, as when Discord quits; what it has not read yet goes first */
    if (event) CloseHandle( event );
    free( buffer );
    FlushFileBuffers( client->pipe );
    DisconnectNamedPipe( client->pipe );
    return 0;
}

/* from the game to Discord, a whole message at a time */
static void game_to_discord( struct discord_client *client )
{
    HANDLE event = CreateEventW( NULL, TRUE, FALSE, NULL );
    SIZE_T size = 0, capacity = CHUNK_SIZE;
    char *buffer = malloc( capacity );
    DWORD done;

    while (buffer && event)
    {
        ULONG length;
        BOOL shown;

        while (size >= HEADER_SIZE)
        {
            struct discord_data_params params = { client->conn, buffer };

            memcpy( &length, buffer + 4, sizeof(length) );
            if (length > MAX_MESSAGE)
            {
                WARN( "message of %lu bytes\n", length );
                goto done;
            }
            if (size < HEADER_SIZE + length) break;
            params.size = HEADER_SIZE + length;
            if (MOUNTMGR_CALL( discord_send, &params )) goto done;
            if (sets_activity( buffer + HEADER_SIZE, length, &shown ))
            {
                struct discord_show_params show = { client->conn, shown };
                MOUNTMGR_CALL( discord_show, &show );
            }
            size -= params.size;
            memmove( buffer, buffer + params.size, size );
        }
        if (size == capacity)
        {
            char *new_buffer = realloc( buffer, capacity * 2 );
            if (!new_buffer) break;
            buffer = new_buffer;
            capacity *= 2;
        }
        if (!pipe_io( client->pipe, event, FALSE, buffer + size, capacity - size, &done )) break;
        size += done;
    }
done:
    if (event) CloseHandle( event );
    free( buffer );
}

static DWORD WINAPI discord_client_thread( void *arg )
{
    struct discord_client *client = arg;
    struct discord_connect_params params = { &client->conn };
    HANDLE thread;

    if (!MOUNTMGR_CALL( discord_connect, &params ))
    {
        TRACE( "game connected to Discord\n" );
        if ((thread = CreateThread( NULL, 0, discord_to_game_thread, client, 0, NULL )))
        {
            game_to_discord( client );
            MOUNTMGR_CALL( discord_shutdown, client->conn );
            /* a write the game will not read */
            DisconnectNamedPipe( client->pipe );
            WaitForSingleObject( thread, INFINITE );
            CloseHandle( thread );
        }
        MOUNTMGR_CALL( discord_close, client->conn );
        TRACE( "game disconnected from Discord\n" );
    }
    else TRACE( "no Discord running\n" );

    CloseHandle( client->pipe );
    free( client );
    return 0;
}

DWORD WINAPI discord_pipe_thread( void *arg )
{
    HANDLE pipe, thread, event = CreateEventW( NULL, TRUE, FALSE, NULL );
    DWORD flags = FILE_FLAG_FIRST_PIPE_INSTANCE;

    while (event)
    {
        OVERLAPPED ov = { .hEvent = event };
        struct discord_client *client;
        DWORD done;

        pipe = CreateNamedPipeW( L"\\\\.\\pipe\\discord-ipc-0", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | flags,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
                                 CHUNK_SIZE, CHUNK_SIZE, 0, NULL );
        if (pipe == INVALID_HANDLE_VALUE)
        {
            /* another bridge, or Discord for Windows */
            WARN( "could not create the Discord pipe, error %lu\n", GetLastError() );
            break;
        }
        flags = 0;

        if (!ConnectNamedPipe( pipe, &ov ) && GetLastError() != ERROR_PIPE_CONNECTED &&
            (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult( pipe, &ov, &done, TRUE )))
        {
            CloseHandle( pipe );
            continue;
        }
        if (!(client = calloc( 1, sizeof(*client) )))
        {
            CloseHandle( pipe );
            continue;
        }
        client->pipe = pipe;
        if ((thread = CreateThread( NULL, 0, discord_client_thread, client, 0, NULL ))) CloseHandle( thread );
        else
        {
            CloseHandle( pipe );
            free( client );
        }
    }
    if (event) CloseHandle( event );
    return 0;
}
