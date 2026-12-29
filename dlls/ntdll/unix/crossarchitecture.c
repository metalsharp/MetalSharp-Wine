/*
 * Memory leak fix for Apple's CrossArchitecture x86_64 emulator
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

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdint.h>
#include <string.h>

#include "windef.h"
#include "unix_private.h"
#include "wine/debug.h"

#if defined(__APPLE__) && defined(__aarch64__)

#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/loader.h>

WINE_DEFAULT_DEBUG_CHANNEL(module);

/* CrossArchitecture translates an instruction that doesn't exist in x86_64 to a fragment that covers no x86 bytes.
 * A direct jump or call to it looks for a fragment that contains the address, which one of size zero never does, so
 * the instruction is translated again each time. Adding the result to the address map finds the first translation
 * there; that one runs, and the new one, still marked valid, is never freed. A program that runs such instructions
 * on purpose, thousands of times a second (Minecraft Dungeons II), loses about 250 MB a minute.
 *
 * Translated code calls the translator through a table. Its entries for direct jumps and calls are replaced by ones
 * that look in the address map first, as the emulator does for indirect jumps, and return a fragment of size zero
 * that is already there: the one the emulator would have run. Everything else goes to the emulator's own functions.
 *
 * The offsets are those of one build of the framework, checked by its UUID. Any other build is left alone. */

/* Game Porting Toolkit 4.0 beta 4 */
static const unsigned char framework_uuid[16] =
    { 0x2e, 0x4d, 0x6c, 0x89, 0xa3, 0xea, 0x32, 0xf1, 0x8b, 0xbc, 0x08, 0xfa, 0x9a, 0x60, 0x75, 0xc7 };

#define TRANSLATE_JUMP      0x09518
#define TRANSLATE_CALL      0x095b0
#define MAP_LOOKUP          0x14c2c
#define LOCK_ACQUIRE        0x5c590
#define LOCK_RELEASE        0x5c658
#define JUMP_ENTRY          0x78890  /* pointer to TRANSLATE_JUMP in the runtime's function table */
#define CALL_ENTRY          0x78898  /* pointer to TRANSLATE_CALL */
#define ADDRESS_MAP_1       0x7cde0  /* lock at 0, current table at 0x10; by code segment mode */
#define ADDRESS_MAP_0       0x7d000
#define FRAGMENT_TREE       0x7d268  /* fragments by host address */
#define FRAGMENT_TREE_LOCK  0x7d270

#define FRAGMENT_VALID      3

struct fragment
{
    char             unknown1[0x30];
    struct fragment *left;           /* 0x30 */
    struct fragment *right;          /* 0x38 */
    unsigned char    state;          /* 0x40 */
    char             unknown2[7];
    uint64_t         guest_addr;     /* 0x48 */
    char             unknown3[8];
    uint64_t         host_addr;      /* 0x58 */
    char             unknown4[0x38];
    uint32_t         guest_size;     /* 0x98 */
};

C_ASSERT( offsetof( struct fragment, left ) == 0x30 );
C_ASSERT( offsetof( struct fragment, state ) == 0x40 );
C_ASSERT( offsetof( struct fragment, guest_addr ) == 0x48 );
C_ASSERT( offsetof( struct fragment, host_addr ) == 0x58 );
C_ASSERT( offsetof( struct fragment, guest_size ) == 0x98 );

struct result
{
    uint64_t value;
    uint64_t found;
};

typedef struct result (*translate_func)( char *context, uint64_t addr, uint64_t slot, uint64_t arg );
typedef struct result (*lookup_func)( void *table, uint64_t addr );
typedef void (*lock_func)( void *lock, uint32_t thread );

static char *framework;

/* the translation of an instruction that doesn't exist, when there is one already */
static uint64_t find_empty_fragment( char *context, uint64_t addr )
{
    uint32_t thread = *(uint32_t *)(context + 0x120);
    char *map = framework + (context[0x15c] ? ADDRESS_MAP_1 : ADDRESS_MAP_0);
    lock_func acquire = (lock_func)(framework + LOCK_ACQUIRE);
    lock_func release = (lock_func)(framework + LOCK_RELEASE);
    struct fragment *fragment;
    struct result ret;
    void *table;
    BOOL empty;

    if (!addr) return 0;

    acquire( map, thread );
    table = *(void **)(map + 0x10);
    release( map, thread );
    ret = ((lookup_func)(framework + MAP_LOOKUP))( table, addr );
    if (!(ret.found & 1) || !ret.value) return 0;

    acquire( framework + FRAGMENT_TREE_LOCK, thread );
    fragment = *(struct fragment **)(framework + FRAGMENT_TREE);
    while (fragment && fragment->host_addr != ret.value)
        fragment = ret.value < fragment->host_addr ? fragment->left : fragment->right;
    empty = fragment && fragment->state == FRAGMENT_VALID && !fragment->guest_size && fragment->guest_addr == addr;
    release( framework + FRAGMENT_TREE_LOCK, thread );
    return empty ? ret.value : 0;
}

static struct result translate_jump( char *context, uint64_t addr, uint64_t slot, uint64_t arg )
{
    struct result ret = { find_empty_fragment( context, addr ), 0 };

    if (ret.value) return ret;
    return ((translate_func)(framework + TRANSLATE_JUMP))( context, addr, slot, arg );
}

static struct result translate_call( char *context, uint64_t addr, uint64_t slot, uint64_t arg )
{
    struct result ret = { find_empty_fragment( context, addr ), 0 };

    if (ret.value) return ret;
    return ((translate_func)(framework + TRANSLATE_CALL))( context, addr, slot, arg );
}

static BOOL is_known_framework( const struct mach_header_64 *header )
{
    const struct load_command *cmd = (const struct load_command *)(header + 1);
    uint32_t i;

    if (header->magic != MH_MAGIC_64) return FALSE;
    for (i = 0; i < header->ncmds; i++)
    {
        if (cmd->cmd == LC_UUID)
            return !memcmp( ((const struct uuid_command *)cmd)->uuid, framework_uuid, sizeof(framework_uuid) );
        cmd = (const struct load_command *)((const char *)cmd + cmd->cmdsize);
    }
    return FALSE;
}

/* Called once, before the emulator runs any code. */
BOOL fix_crossarchitecture_leak( const void *header )
{
    char *base = (char *)header;
    uint64_t *jump = (uint64_t *)(base + JUMP_ENTRY), *call = (uint64_t *)(base + CALL_ENTRY);
    mach_vm_address_t page = (mach_vm_address_t)jump & ~(mach_vm_address_t)0x3fff;
    kern_return_t kr;

    if (!is_known_framework( header ))
    {
        TRACE( "unknown CrossArchitecture build, not changed\n" );
        return FALSE;
    }
    if (*jump != (uint64_t)(base + TRANSLATE_JUMP) || *call != (uint64_t)(base + TRANSLATE_CALL))
    {
        ERR( "unexpected CrossArchitecture function table, not changed\n" );
        return FALSE;
    }
    /* a private copy of the page in this process: the file is not changed */
    if ((kr = mach_vm_protect( mach_task_self(), page, 0x4000, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY )))
    {
        ERR( "could not change CrossArchitecture's function table, error %#x\n", kr );
        return FALSE;
    }
    framework = base;
    __atomic_store_n( jump, (uint64_t)translate_jump, __ATOMIC_RELEASE );
    __atomic_store_n( call, (uint64_t)translate_call, __ATOMIC_RELEASE );
    mach_vm_protect( mach_task_self(), page, 0x4000, FALSE, VM_PROT_READ );
    return TRUE;
}

#endif
