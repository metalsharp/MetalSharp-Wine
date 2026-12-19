/*
 * Mac tablet driver
 *
 * Copyright 2003 CodeWeavers (Aric Stewart)
 * Copyright 2026 MetalSharp
 *
 * The tablet's description and the answers to WTInfo are those of the X11
 * driver (winex11.drv/wintab.c); the events come from Cocoa.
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

#include <stdlib.h>
#include <stdarg.h>
#include <math.h>

#include "macdrv.h"
#include "wine/debug.h"
#include "wintab.h"

WINE_DEFAULT_DEBUG_CHANNEL(wintab32);

#define WT_MAX_NAME_LEN 256

typedef struct tagWTI_CURSORS_INFO
{
    WCHAR   NAME[WT_MAX_NAME_LEN];
        /* a displayable zero-terminated string containing the name of the
         * cursor.
         */
    BOOL    ACTIVE;
        /* whether the cursor is currently connected. */
    WTPKT   PKTDATA;
        /* a bit mask indicating the packet data items supported when this
         * cursor is connected.
         */
    BYTE    BUTTONS;
        /* the number of buttons on this cursor. */
    BYTE    BUTTONBITS;
        /* the number of bits of raw button data returned by the hardware.*/
    DWORD   cchBTNNAMES;
    WCHAR   *BTNNAMES;
        /* a list of zero-terminated strings containing the names of the
         * cursor's buttons. The number of names in the list is the same as the
         * number of buttons on the cursor. The names are separated by a single
         * zero character; the list is terminated by two zero characters.
         */
    BYTE    BUTTONMAP[32];
        /* a 32 byte array of logical button numbers, one for each physical
         * button.
         */
    BYTE    SYSBTNMAP[32];
        /* a 32 byte array of button action codes, one for each logical
         * button.
         */
    BYTE    NPBUTTON;
        /* the physical button number of the button that is controlled by normal
         * pressure.
         */
    UINT    NPBTNMARKS[2];
        /* an array of two UINTs, specifying the button marks for the normal
         * pressure button. The first UINT contains the release mark; the second
         * contains the press mark.
         */
    UINT    *NPRESPONSE;
        /* an array of UINTs describing the pressure response curve for normal
         * pressure.
         */
    BYTE    TPBUTTON;
        /* the physical button number of the button that is controlled by
         * tangential pressure.
         */
    UINT    TPBTNMARKS[2];
        /* an array of two UINTs, specifying the button marks for the tangential
         * pressure button. The first UINT contains the release mark; the second
         * contains the press mark.
         */
    UINT    *TPRESPONSE;
        /* an array of UINTs describing the pressure response curve for
         * tangential pressure.
         */
    DWORD   PHYSID;
         /* a manufacturer-specific physical identifier for the cursor. This
          * value will distinguish the physical cursor from others on the same
          * device. This physical identifier allows applications to bind
          * functions to specific physical cursors, even if category numbers
          * change and multiple, otherwise identical, physical cursors are
          * present.
          */
    UINT    MODE;
        /* the cursor mode number of this cursor type, if this cursor type has
         * the CRC_MULTIMODE capability.
         */
    UINT    MINPKTDATA;
        /* the minimum set of data available from a physical cursor in this
         * cursor type, if this cursor type has the CRC_AGGREGATE capability.
         */
    UINT    MINBUTTONS;
        /* the minimum number of buttons of physical cursors in the cursor type,
         * if this cursor type has the CRC_AGGREGATE capability.
         */
    UINT    CAPABILITIES;
        /* flags indicating cursor capabilities, as defined below:
            CRC_MULTIMODE
                Indicates this cursor type describes one of several modes of a
                single physical cursor. Consecutive cursor type categories
                describe the modes; the CSR_MODE data item gives the mode number
                of each cursor type.
            CRC_AGGREGATE
                Indicates this cursor type describes several physical cursors
                that cannot be distinguished by software.
            CRC_INVERT
                Indicates this cursor type describes the physical cursor in its
                inverted orientation; the previous consecutive cursor type
                category describes the normal orientation.
         */
    UINT    TYPE;
        /* Manufacturer Unique id for the item type */
} WTI_CURSORS_INFO, *LPWTI_CURSORS_INFO;


typedef struct tagWTI_DEVICES_INFO
{
    WCHAR   NAME[WT_MAX_NAME_LEN];
        /* a displayable null- terminated string describing the device,
         * manufacturer, and revision level.
         */
    UINT    HARDWARE;
        /* flags indicating hardware and driver capabilities, as defined
         * below:
            HWC_INTEGRATED:
                Indicates that the display and digitizer share the same surface.
            HWC_TOUCH
                Indicates that the cursor must be in physical contact with the
                device to report position.
            HWC_HARDPROX
                Indicates that device can generate events when the cursor is
                entering and leaving the physical detection range.
            HWC_PHYSID_CURSORS
                Indicates that device can uniquely identify the active cursor in
                hardware.
         */
    UINT    NCSRTYPES;
        /* the number of supported cursor types.*/
    UINT    FIRSTCSR;
        /* the first cursor type number for the device. */
    UINT    PKTRATE;
        /* the maximum packet report rate in Hertz. */
    WTPKT   PKTDATA;
        /* a bit mask indicating which packet data items are always available.*/
    WTPKT   PKTMODE;
        /* a bit mask indicating which packet data items are physically
         * relative, i.e., items for which the hardware can only report change,
         * not absolute measurement.
         */
    WTPKT   CSRDATA;
        /* a bit mask indicating which packet data items are only available when
         * certain cursors are connected. The individual cursor descriptions
         * must be consulted to determine which cursors return which data.
         */
    INT     XMARGIN;
    INT     YMARGIN;
    INT     ZMARGIN;
        /* the size of tablet context margins in tablet native coordinates, in
         * the x, y, and z directions, respectively.
         */
    AXIS    X;
    AXIS    Y;
    AXIS    Z;
        /* the tablet's range and resolution capabilities, in the x, y, and z
         * axes, respectively.
         */
    AXIS    NPRESSURE;
    AXIS    TPRESSURE;
        /* the tablet's range and resolution capabilities, for the normal and
         * tangential pressure inputs, respectively.
         */
    AXIS    ORIENTATION[3];
        /* a 3-element array describing the tablet's orientation range and
         * resolution capabilities.
         */
    AXIS    ROTATION[3];
        /* a 3-element array describing the tablet's rotation range and
         * resolution capabilities.
         */
    WCHAR   PNPID[WT_MAX_NAME_LEN];
        /* a null-terminated string containing the devices Plug and Play ID.*/
}   WTI_DEVICES_INFO, *LPWTI_DEVICES_INFO;


/***********************************************************************
 * WACOM WINTAB EXTENSIONS TO SUPPORT CSR_TYPE
 *   In Wintab 1.2, a CSR_TYPE feature was added.  This adds the
 *   ability to return a type of cursor on a tablet.
 *   Unfortunately, we cannot get the cursor type directly from X,
 *   and it is not specified directly anywhere.  So we virtualize
 *   the type here.  (This is unfortunate, the kernel module has
 *   the exact type, but we have no way of getting that module to
 *   pass us that type).
 *
 *   Reference linuxwacom driver project wcmCommon.c function
 *   idtotype for a much larger list of CSR_TYPE.
 *
 *   http://linuxwacom.cvs.sourceforge.net/linuxwacom/linuxwacom-prod/src/xdrv/wcmCommon.c?view=markup
 *
 *   The WTI_CURSORS_INFO.TYPE data is supposed to be used like this:
 *   (cursor.TYPE & 0x0F06) == target_cursor_type
 *   Reference: Section Unique ID
 *   http://www.wacomeng.com/devsupport/ibmpc/gddevpc.html
 */
#define CSR_TYPE_PEN        0x822
#define CSR_TYPE_ERASER     0x82a
#define CSR_TYPE_MOUSE_2D   0x007
#define CSR_TYPE_MOUSE_4D   0x094
/* CSR_TYPE_OTHER is a special value! assumed no real world significance
 * if a stylus type or eraser type eventually have this value
 * it'll be a bug.  As of 2008 05 21 we can be sure because
 * linux wacom lists all the known values and this isn't one of them */
#define CSR_TYPE_OTHER      0x000

typedef struct tagWTPACKET {
        UINT pkContext;
        UINT pkStatus;
        LONG pkTime;
        WTPKT pkChanged;
        UINT pkSerialNumber;
        UINT pkCursor;
        DWORD pkButtons;
        DWORD pkX;
        DWORD pkY;
        DWORD pkZ;
        UINT pkNormalPressure;
        UINT pkTangentPressure;
        ORIENTATION pkOrientation;
        ROTATION pkRotation; /* 1.1 */
} WTPACKET, *LPWTPACKET;

static HWND          hwndTabletDefault;
static WTPACKET      gMsgPacket;
static DWORD         gSerial;
static WTPACKET      last_packet;

/* Reference: http://www.wacomeng.com/devsupport/ibmpc/gddevpc.html
 *
 * Cursors come in sets of 3 normally
 * Cursor #0 = puck   device 1
 * Cursor #1 = stylus device 1
 * Cursor #2 = eraser device 1
 * Cursor #3 = puck   device 2
 * Cursor #4 = stylus device 2
 * Cursor #5 = eraser device 2
 * etc....
 *
 * A dual tracking/multimode tablet is one
 * that supports 2 independent cursors of the same or
 * different types simultaneously on a single tablet.
 * This makes our cursor layout potentially like this
 * Cursor #0 = puck   1 device 1
 * Cursor #1 = stylus 1 device 1
 * Cursor #2 = eraser 1 device 1
 * Cursor #3 = puck   2 device 1
 * Cursor #4 = stylus 2 device 1
 * Cursor #5 = eraser 2 device 1
 * Cursor #6 = puck   1 device 2
 * etc.....
 *
 * So with multimode tablets we could potentially need
 * 2 slots of the same type per tablet i.e.
 * you are using 2 styluses at once so they would
 * get placed in Cursors #1 and Cursor #4
 *
 * Now say someone has 2 multimode tablets with 2 erasers each
 * now we would need Cursor #2, #5, #8, #11
 * So to support that we need CURSORMAX of 12 (0 to 11)
 * FIXME: we don't support more than 4 regular tablets or 2 multimode tablets */
#define             CURSORMAX 12

static LOGCONTEXTW      gSysContext;
static WTI_DEVICES_INFO gSysDevice;
static WTI_CURSORS_INFO gSysCursor[CURSORMAX];
static INT              gNumCursors; /* do NOT use this to iterate through gSysCursor slots */

static BOOL tablet_loaded;

/* the windows contexts were opened for: a pen's events come for the top-level window, and the context
 * of a window inside it is to get them */
static HWND attached_windows[32];
static UINT attached_next;

/* Cocoa gives a pen's place on the screen, not on the tablet: the tablet this driver describes is the
 * virtual screen, in units of 1 / TABLET_UNITS of a pixel. */
#define TABLET_UNITS        8
#define TABLET_PRESSURE_MAX 8191

/* the cursor slots of the one tablet (see the layout above) */
#define CURSOR_PUCK   0
#define CURSOR_PEN    1
#define CURSOR_ERASER 2

static int figure_deg(int x, int y)
{
    float angle;

    angle = atan2((float)y, (float)x);
    angle += M_PI_2;
    if (angle <= 0)
	angle += 2 * M_PI;

    return (0.5 + (angle * 1800.0 / M_PI));
}

static DWORD get_changed_state( WTPACKET *pkt)
{
    DWORD change = 0;

    if (pkt->pkX != last_packet.pkX)
        change |= PK_X;
    if (pkt->pkY != last_packet.pkY)
        change |= PK_Y;
    if (pkt->pkZ != last_packet.pkZ)
        change |= PK_Z;
    if (pkt->pkSerialNumber != last_packet.pkSerialNumber)
        change |= PK_SERIAL_NUMBER;
    if (pkt->pkTime != last_packet.pkTime)
        change |= PK_TIME;
    if (pkt->pkNormalPressure != last_packet.pkNormalPressure)
        change |= PK_NORMAL_PRESSURE;
    if (pkt->pkTangentPressure != last_packet.pkTangentPressure)
        change |= PK_TANGENT_PRESSURE;
    if (pkt->pkCursor != last_packet.pkCursor)
        change |= PK_CURSOR;
    if (pkt->pkButtons != last_packet.pkButtons)
        change |= PK_BUTTONS;
    if (pkt->pkOrientation.orAzimuth   != last_packet.pkOrientation.orAzimuth  ||
         pkt->pkOrientation.orAltitude != last_packet.pkOrientation.orAltitude ||
         pkt->pkOrientation.orTwist    != last_packet.pkOrientation.orTwist)
        change |= PK_ORIENTATION;
    if (pkt->pkRotation.roPitch != last_packet.pkRotation.roPitch ||
         pkt->pkRotation.roRoll != last_packet.pkRotation.roRoll  ||
         pkt->pkRotation.roYaw  != last_packet.pkRotation.roYaw)
        change |= PK_ROTATION;

    return change;
}

static void init_cursor( int slot, const char *name, UINT type )
{
    WTI_CURSORS_INFO *cursor = &gSysCursor[slot];
    WCHAR *names;
    int i, len = strlen( name ), pos = 0;

    memset( cursor, 0, sizeof(*cursor) );
    for (i = 0; i <= len; i++) cursor->NAME[i] = name[i];
    cursor->ACTIVE = 1;
    cursor->PKTDATA = PK_TIME | PK_CURSOR | PK_BUTTONS | PK_X | PK_Y |
                      PK_NORMAL_PRESSURE | PK_TANGENT_PRESSURE | PK_ORIENTATION;
    /* the tip and the two side buttons, as NSEvent's buttonMask numbers them */
    cursor->BUTTONS = 3;
    cursor->BUTTONBITS = 3;
    for (i = 0; i < cursor->BUTTONS; i++)
    {
        cursor->BUTTONMAP[i] = i + 1;
        cursor->SYSBTNMAP[i] = 1 << i;
    }
    if ((names = malloc( sizeof(WCHAR) * (cursor->BUTTONS * (len + 1) + 1) )))
    {
        for (i = 0; i < cursor->BUTTONS; i++)
        {
            memcpy( names + pos, cursor->NAME, (len + 1) * sizeof(WCHAR) );
            pos += len + 1;
        }
        names[pos++] = 0;
        cursor->BTNNAMES = names;
        cursor->cchBTNNAMES = pos;
    }
    cursor->NPBUTTON = 1;
    cursor->NPBTNMARKS[0] = 0;
    cursor->NPBTNMARKS[1] = 1;
    cursor->CAPABILITIES = CRC_MULTIMODE;
    cursor->TYPE = type;
    cursor->PHYSID = slot + 1;
    gNumCursors++;
}

/***********************************************************************
 *           load_tablet_info
 *
 * macOS has no list of tablets to read: a pen is known by the events it sends. One tablet is described
 * always, the size of the virtual screen, with a puck, a pen and an eraser; a Mac without a tablet
 * never sends it a packet.
 */
static BOOL load_tablet_info( HWND hwnd )
{
    static const WCHAR SZ_CONTEXT_NAME[] = {'W','i','n','e',' ','T','a','b','l','e','t',' ','C','o','n','t','e','x','t',0};
    static const WCHAR SZ_DEVICE_NAME[] = {'W','i','n','e',' ','T','a','b','l','e','t',' ','D','e','v','i','c','e',0};
    static const WCHAR SZ_NON_PLUG_N_PLAY[] = {'n','o','n','-','p','l','u','g','-','n','-','p','l','a','y',0};
    int width = NtUserGetSystemMetrics( SM_CXVIRTUALSCREEN ), height = NtUserGetSystemMetrics( SM_CYVIRTUALSCREEN );
    int i;

    hwndTabletDefault = hwnd;

    memset( &gSysContext, 0, sizeof(gSysContext) );
    memset( &gSysDevice, 0, sizeof(gSysDevice) );
    wcscpy( gSysContext.lcName, SZ_CONTEXT_NAME );
    wcscpy( gSysDevice.NAME, SZ_DEVICE_NAME );

    gSysContext.lcOptions = CXO_SYSTEM;
    gSysContext.lcLocks = CXL_INSIZE | CXL_INASPECT | CXL_MARGIN |
                          CXL_SENSITIVITY | CXL_SYSOUT;
    gSysContext.lcMsgBase = WT_DEFBASE;
    gSysContext.lcDevice = 0;
    gSysContext.lcPktData =
        PK_CONTEXT | PK_STATUS | PK_SERIAL_NUMBER | PK_TIME | PK_CURSOR |
        PK_BUTTONS | PK_X | PK_Y | PK_NORMAL_PRESSURE | PK_ORIENTATION;
    gSysContext.lcMoveMask =
        PK_BUTTONS | PK_X | PK_Y | PK_NORMAL_PRESSURE | PK_ORIENTATION;
    gSysContext.lcStatus = CXS_ONTOP;
    gSysContext.lcPktRate = 100;
    gSysContext.lcBtnDnMask = 0xffffffff;
    gSysContext.lcBtnUpMask = 0xffffffff;
    gSysContext.lcSensX = 65536;
    gSysContext.lcSensY = 65536;
    gSysContext.lcSensZ = 65536;
    gSysContext.lcSysSensX = 65536;
    gSysContext.lcSysSensY = 65536;
    gSysContext.lcSysExtX = width;
    gSysContext.lcSysExtY = height;

    gSysDevice.HARDWARE = HWC_HARDPROX | HWC_PHYSID_CURSORS;
    gSysDevice.FIRSTCSR = 0;
    gSysDevice.PKTRATE = 100;
    gSysDevice.PKTDATA =
        PK_CONTEXT | PK_STATUS | PK_SERIAL_NUMBER | PK_TIME | PK_CURSOR |
        PK_BUTTONS | PK_X | PK_Y | PK_NORMAL_PRESSURE | PK_ORIENTATION;
    wcscpy( gSysDevice.PNPID, SZ_NON_PLUG_N_PLAY );

    gSysDevice.X.axMin = 0;
    gSysDevice.X.axMax = width * TABLET_UNITS - 1;
    gSysDevice.X.axUnits = TU_INCHES;
    gSysDevice.X.axResolution = 96 * TABLET_UNITS;
    gSysContext.lcInOrgX = 0;
    gSysContext.lcOutOrgX = 0;
    gSysContext.lcInExtX = width * TABLET_UNITS;
    gSysContext.lcOutExtX = width * TABLET_UNITS;

    gSysDevice.Y.axMin = 0;
    gSysDevice.Y.axMax = height * TABLET_UNITS - 1;
    gSysDevice.Y.axUnits = TU_INCHES;
    gSysDevice.Y.axResolution = 96 * TABLET_UNITS;
    gSysContext.lcInOrgY = 0;
    gSysContext.lcOutOrgY = 0;
    gSysContext.lcInExtY = height * TABLET_UNITS;
    gSysContext.lcOutExtY = height * TABLET_UNITS;

    gSysDevice.NPRESSURE.axMin = 0;
    gSysDevice.NPRESSURE.axMax = TABLET_PRESSURE_MAX;
    gSysDevice.NPRESSURE.axUnits = TU_NONE;
    gSysDevice.NPRESSURE.axResolution = 0;

    gSysDevice.ORIENTATION[0].axMin = 0;
    gSysDevice.ORIENTATION[0].axMax = 3600;
    gSysDevice.ORIENTATION[0].axUnits = TU_CIRCLE;
    gSysDevice.ORIENTATION[0].axResolution = CASTFIX32(3600);
    gSysDevice.ORIENTATION[1].axMin = -1000;
    gSysDevice.ORIENTATION[1].axMax = 1000;
    gSysDevice.ORIENTATION[1].axUnits = TU_CIRCLE;
    gSysDevice.ORIENTATION[1].axResolution = CASTFIX32(3600);
    gSysDevice.ORIENTATION[2].axMin = 0;
    gSysDevice.ORIENTATION[2].axMax = 3600;
    gSysDevice.ORIENTATION[2].axUnits = TU_CIRCLE;
    gSysDevice.ORIENTATION[2].axResolution = CASTFIX32(3600);

    for (i = 0; i < CURSORMAX; i++)
    {
        free( gSysCursor[i].BTNNAMES );
        memset( &gSysCursor[i], 0, sizeof(gSysCursor[i]) );
    }
    gNumCursors = 0;
    init_cursor( CURSOR_PUCK, "Puck", CSR_TYPE_MOUSE_2D );
    init_cursor( CURSOR_PEN, "Pen", CSR_TYPE_PEN );
    init_cursor( CURSOR_ERASER, "Eraser", CSR_TYPE_ERASER );
    gSysDevice.NCSRTYPES = gNumCursors;

    tablet_loaded = TRUE;
    return TRUE;
}


static int cursor_from_pointer( int pointer )
{
    switch (pointer)
    {
    case MACDRV_TABLET_ERASER: return CURSOR_ERASER;
    case MACDRV_TABLET_PUCK:   return CURSOR_PUCK;
    default:                   return CURSOR_PEN;
    }
}

static void fill_packet( const macdrv_event *event )
{
    int curnum = cursor_from_pointer( event->tablet.pointer );
    /* Cocoa's tilt is -1 to 1 on each axis, y up; the X11 driver's is in degrees, y down */
    int tilt_x = event->tablet.tilt_x * 64 / 1000, tilt_y = -event->tablet.tilt_y * 64 / 1000;
    int x = event->tablet.x - NtUserGetSystemMetrics( SM_XVIRTUALSCREEN ) * TABLET_UNITS;
    int y = event->tablet.y - NtUserGetSystemMetrics( SM_YVIRTUALSCREEN ) * TABLET_UNITS;

    memset( &gMsgPacket, 0, sizeof(WTPACKET) );
    /* Set cursor to inverted if cursor is the eraser */
    gMsgPacket.pkStatus = curnum == CURSOR_ERASER ? TPS_INVERT : 0;
    gMsgPacket.pkTime = event->tablet.time_ms;
    gMsgPacket.pkSerialNumber = gSerial++;
    gMsgPacket.pkCursor = curnum;
    gMsgPacket.pkX = max( 0, min( x, gSysDevice.X.axMax ));
    gMsgPacket.pkY = max( 0, min( y, gSysDevice.Y.axMax ));
    gMsgPacket.pkOrientation.orAzimuth = figure_deg( tilt_x, tilt_y );
    gMsgPacket.pkOrientation.orAltitude = (1000 - 15 * max( abs( tilt_x ), abs( tilt_y ) ))
                                          * (gMsgPacket.pkStatus & TPS_INVERT ? -1 : 1);
    gMsgPacket.pkOrientation.orTwist = event->tablet.rotation;
    gMsgPacket.pkNormalPressure = event->tablet.pressure * TABLET_PRESSURE_MAX / 65535;
    gMsgPacket.pkTangentPressure = event->tablet.tangential;
    gMsgPacket.pkButtons = event->tablet.buttons;
}

/* send the packet for each window with a context that is the event's window or inside it */
static void send_to_contexts( HWND hwnd, UINT msg, LPARAM proximity_info )
{
    BOOL sent = FALSE;
    UINT i;

    for (i = 0; i < ARRAY_SIZE(attached_windows); i++)
    {
        HWND owner = attached_windows[i];

        if (!owner || (owner != hwnd && !NtUserIsChild( hwnd, owner ))) continue;
        if (msg == WT_PACKET) send_message( hwndTabletDefault, WT_PACKET, gMsgPacket.pkSerialNumber, (LPARAM)owner );
        else send_message( hwndTabletDefault, WT_PROXIMITY, (WPARAM)owner, proximity_info );
        sent = TRUE;
    }
    if (sent) return;
    if (msg == WT_PACKET) send_message( hwndTabletDefault, WT_PACKET, gMsgPacket.pkSerialNumber, (LPARAM)hwnd );
    else send_message( hwndTabletDefault, WT_PROXIMITY, (WPARAM)hwnd, proximity_info );
}

static BOOL tablet_attach_queue( HWND owner )
{
    UINT i;

    for (i = 0; i < ARRAY_SIZE(attached_windows); i++)
        if (attached_windows[i] == owner) return TRUE;
    attached_windows[attached_next++ % ARRAY_SIZE(attached_windows)] = owner;
    return TRUE;
}

/***********************************************************************
 *           macdrv_tablet_point
 *
 * Handler for TABLET_POINT events.
 */
void macdrv_tablet_point( HWND hwnd, const macdrv_event *event )
{
    if (!tablet_loaded || !hwndTabletDefault) return;

    TRACE( "hwnd %p pos %d,%d pressure %d tilt %d,%d buttons %#x pointer %d\n", hwnd, event->tablet.x, event->tablet.y,
           event->tablet.pressure, event->tablet.tilt_x, event->tablet.tilt_y, event->tablet.buttons, event->tablet.pointer );

    fill_packet( event );
    gMsgPacket.pkChanged = get_changed_state( &gMsgPacket );
    send_to_contexts( hwnd, WT_PACKET, 0 );
    last_packet = gMsgPacket;
}

/***********************************************************************
 *           macdrv_tablet_proximity
 *
 * Handler for TABLET_PROXIMITY events.
 */
void macdrv_tablet_proximity( HWND hwnd, const macdrv_event *event )
{
    LPARAM proximity_info;

    if (!tablet_loaded || !hwndTabletDefault) return;

    TRACE( "hwnd %p pointer %d entering %d\n", hwnd, event->tablet.pointer, event->tablet.entering );

    fill_packet( event );
    if (!event->tablet.entering) gMsgPacket.pkStatus |= TPS_PROXIMITY;

    /* the low word says the cursor enters the context, the high word that it enters or leaves the
     * tablet's reach; as in the X11 driver, both follow the tablet's reach */
    proximity_info = MAKELPARAM( event->tablet.entering, 1 );
    send_to_contexts( hwnd, WT_PROXIMITY, proximity_info );
}

static inline int CopyTabletData(LPVOID target, LPCVOID src, INT size)
{
    /*
     * It is valid to call CopyTabletData with NULL.
     * This handles the WTInfo() case where lpOutput is null.
     */
    if(target != NULL)
        memcpy(target,src,size);
    return(size);
}

/***********************************************************************
 *           get_tablet_info
 */
static UINT get_tablet_info( UINT wCategory, UINT nIndex, void *lpOutput )
{
    /*
     * It is valid to call WTInfoA with lpOutput == NULL, as per standard.
     * lpOutput == NULL signifies the user only wishes
     * to find the size of the data.
     * NOTE:
     * From now on use CopyTabletData to fill lpOutput. memcpy will break
     * the code.
     */
    int rc = 0;
    LPWTI_CURSORS_INFO  tgtcursor;
    TRACE("(%u, %u, %p)\n", wCategory, nIndex, lpOutput);

    if (!tablet_loaded) return 0;

    switch(wCategory)
    {
        case 0:
            /* return largest necessary buffer */
            TRACE("%i cursors\n",gNumCursors);
            if (gNumCursors>0)
            {
                FIXME("Return proper size\n");
                rc = 200;
            }
            break;
        case WTI_INTERFACE:
            switch (nIndex)
            {
                WORD version;
                UINT num;
                case IFC_WINTABID:
                {
                    static const WCHAR driver[] = {'W','i','n','e',' ','W','i','n','t','a','b',' ','1','.','1',0};
                    rc = CopyTabletData(lpOutput, driver, (wcslen(driver) + 1) * sizeof(WCHAR));
                    break;
                }
                case IFC_SPECVERSION:
                    version = (0x01) | (0x01 << 8);
                    rc = CopyTabletData(lpOutput, &version,sizeof(WORD));
                    break;
                case IFC_IMPLVERSION:
                    version = (0x00) | (0x01 << 8);
                    rc = CopyTabletData(lpOutput, &version,sizeof(WORD));
                    break;
                case IFC_NDEVICES:
                    num = 1;
                    rc = CopyTabletData(lpOutput, &num,sizeof(num));
                    break;
                case IFC_NCURSORS:
                    num = gNumCursors;
                    rc = CopyTabletData(lpOutput, &num,sizeof(num));
                    break;
                default:
                    FIXME("WTI_INTERFACE unhandled index %i\n",nIndex);
                    rc = 0;
            }
            break;
        case WTI_DEFSYSCTX:
        case WTI_DDCTXS:
        case WTI_DEFCONTEXT:
            switch (nIndex)
            {
                case 0:
                    /* report 0 if wintab is disabled */
                    if (0 == gNumCursors)
                        rc = 0;
                    else
                        rc = CopyTabletData(lpOutput, &gSysContext,
                                sizeof(LOGCONTEXTW));
                    break;
                case CTX_NAME:
                    rc = CopyTabletData(lpOutput, gSysContext.lcName,
                         (wcslen(gSysContext.lcName)+1) * sizeof(WCHAR));
                    break;
                case CTX_OPTIONS:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcOptions,
                                        sizeof(UINT));
                    break;
                case CTX_STATUS:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcStatus,
                                        sizeof(UINT));
                    break;
                case CTX_LOCKS:
                    rc= CopyTabletData (lpOutput, &gSysContext.lcLocks,
                                        sizeof(UINT));
                    break;
                case CTX_MSGBASE:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcMsgBase,
                                        sizeof(UINT));
                    break;
                case CTX_DEVICE:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcDevice,
                                        sizeof(UINT));
                    break;
                case CTX_PKTRATE:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcPktRate,
                                        sizeof(UINT));
                    break;
                case CTX_PKTDATA:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcPktData,
                                        sizeof(WTPKT));
                    break;
                case CTX_PKTMODE:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcPktMode,
                                        sizeof(WTPKT));
                    break;
                case CTX_MOVEMASK:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcMoveMask,
                                        sizeof(WTPKT));
                    break;
                case CTX_BTNDNMASK:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcBtnDnMask,
                                        sizeof(DWORD));
                    break;
                case CTX_BTNUPMASK:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcBtnUpMask,
                                        sizeof(DWORD));
                    break;
                case CTX_INORGX:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcInOrgX,
                                        sizeof(LONG));
                    break;
                case CTX_INORGY:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcInOrgY,
                                        sizeof(LONG));
                    break;
                case CTX_INORGZ:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcInOrgZ,
                                        sizeof(LONG));
                    break;
                case CTX_INEXTX:
                    rc = CopyTabletData(lpOutput, &gSysContext.lcInExtX,
                                        sizeof(LONG));
                    break;
                case CTX_INEXTY:
                     rc = CopyTabletData(lpOutput, &gSysContext.lcInExtY,
                                        sizeof(LONG));
                    break;
                case CTX_INEXTZ:
                     rc = CopyTabletData(lpOutput, &gSysContext.lcInExtZ,
                                        sizeof(LONG));
                    break;
                case CTX_OUTORGX:
                     rc = CopyTabletData(lpOutput, &gSysContext.lcOutOrgX,
                                        sizeof(LONG));
                    break;
                case CTX_OUTORGY:
                      rc = CopyTabletData(lpOutput, &gSysContext.lcOutOrgY,
                                        sizeof(LONG));
                    break;
                case CTX_OUTORGZ:
                       rc = CopyTabletData(lpOutput, &gSysContext.lcOutOrgZ,
                                        sizeof(LONG));
                    break;
               case CTX_OUTEXTX:
                      rc = CopyTabletData(lpOutput, &gSysContext.lcOutExtX,
                                        sizeof(LONG));
                    break;
                case CTX_OUTEXTY:
                       rc = CopyTabletData(lpOutput, &gSysContext.lcOutExtY,
                                        sizeof(LONG));
                    break;
                case CTX_OUTEXTZ:
                       rc = CopyTabletData(lpOutput, &gSysContext.lcOutExtZ,
                                        sizeof(LONG));
                    break;
                case CTX_SENSX:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSensX,
                                        sizeof(LONG));
                    break;
                case CTX_SENSY:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSensY,
                                        sizeof(LONG));
                    break;
                case CTX_SENSZ:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSensZ,
                                        sizeof(LONG));
                    break;
                case CTX_SYSMODE:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysMode,
                                        sizeof(LONG));
                    break;
                case CTX_SYSORGX:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysOrgX,
                                        sizeof(LONG));
                    break;
                case CTX_SYSORGY:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysOrgY,
                                        sizeof(LONG));
                    break;
                case CTX_SYSEXTX:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysExtX,
                                        sizeof(LONG));
                    break;
                case CTX_SYSEXTY:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysExtY,
                                        sizeof(LONG));
                    break;
                case CTX_SYSSENSX:
                        rc = CopyTabletData(lpOutput, &gSysContext.lcSysSensX,
                                        sizeof(LONG));
                    break;
                case CTX_SYSSENSY:
                       rc = CopyTabletData(lpOutput, &gSysContext.lcSysSensY,
                                        sizeof(LONG));
                    break;
                default:
                    FIXME("WTI_DEFSYSCTX unhandled index %i\n",nIndex);
                    rc = 0;
            }
            break;
        case WTI_CURSORS:
        case WTI_CURSORS+1:
        case WTI_CURSORS+2:
        case WTI_CURSORS+3:
        case WTI_CURSORS+4:
        case WTI_CURSORS+5:
        case WTI_CURSORS+6:
        case WTI_CURSORS+7:
        case WTI_CURSORS+8:
        case WTI_CURSORS+9:
        case WTI_CURSORS+10:
        case WTI_CURSORS+11:
        /* CURSORMAX == 12 */
        /* FIXME: dynamic cursor support */
            /* Apps will poll different slots to detect what cursors are available
             * if there isn't a cursor for this slot return 0 */
            if (!gSysCursor[wCategory - WTI_CURSORS].ACTIVE)
                rc = 0;
            else
            {
                tgtcursor = &gSysCursor[wCategory - WTI_CURSORS];
                switch (nIndex)
                {
                    case CSR_NAME:
                        rc = CopyTabletData(lpOutput, tgtcursor->NAME,
                                            (wcslen(tgtcursor->NAME)+1) * sizeof(WCHAR));
                        break;
                    case CSR_ACTIVE:
                        rc = CopyTabletData(lpOutput,&tgtcursor->ACTIVE,
                                            sizeof(BOOL));
                        break;
                    case CSR_PKTDATA:
                        rc = CopyTabletData(lpOutput,&tgtcursor->PKTDATA,
                                            sizeof(WTPKT));
                        break;
                    case CSR_BUTTONS:
                        rc = CopyTabletData(lpOutput,&tgtcursor->BUTTONS,
                                            sizeof(BYTE));
                        break;
                    case CSR_BUTTONBITS:
                        rc = CopyTabletData(lpOutput,&tgtcursor->BUTTONBITS,
                                            sizeof(BYTE));
                        break;
                    case CSR_BTNNAMES:
                        rc = CopyTabletData(lpOutput,tgtcursor->BTNNAMES,
                                            tgtcursor->cchBTNNAMES*sizeof(WCHAR));
                        break;
                    case CSR_BUTTONMAP:
                        rc = CopyTabletData(lpOutput,tgtcursor->BUTTONMAP,
                                            sizeof(BYTE)*32);
                        break;
                    case CSR_SYSBTNMAP:
                        rc = CopyTabletData(lpOutput,tgtcursor->SYSBTNMAP,
                                            sizeof(BYTE)*32);
                        break;
                    case CSR_NPBTNMARKS:
                        rc = CopyTabletData(lpOutput,tgtcursor->NPBTNMARKS,
                                            sizeof(UINT)*2);
                        break;
                    case CSR_NPBUTTON:
                        rc = CopyTabletData(lpOutput,&tgtcursor->NPBUTTON,
                                            sizeof(BYTE));
                        break;
                    case CSR_NPRESPONSE:
                        FIXME("Not returning CSR_NPRESPONSE correctly\n");
                        rc = 0;
                        break;
                    case CSR_TPBUTTON:
                        rc = CopyTabletData(lpOutput,&tgtcursor->TPBUTTON,
                                            sizeof(BYTE));
                        break;
                    case CSR_TPBTNMARKS:
                        rc = CopyTabletData(lpOutput,tgtcursor->TPBTNMARKS,
                                            sizeof(UINT)*2);
                        break;
                    case CSR_TPRESPONSE:
                        FIXME("Not returning CSR_TPRESPONSE correctly\n");
                        rc = 0;
                        break;
                    case CSR_PHYSID:
                    {
                        DWORD id;
                        id = tgtcursor->PHYSID;
                        rc = CopyTabletData(lpOutput,&id,sizeof(DWORD));
                    }
                        break;
                    case CSR_MODE:
                        rc = CopyTabletData(lpOutput,&tgtcursor->MODE,sizeof(UINT));
                        break;
                    case CSR_MINPKTDATA:
                        rc = CopyTabletData(lpOutput,&tgtcursor->MINPKTDATA,
                            sizeof(UINT));
                        break;
                    case CSR_MINBUTTONS:
                        rc = CopyTabletData(lpOutput,&tgtcursor->MINBUTTONS,
                            sizeof(UINT));
                        break;
                    case CSR_CAPABILITIES:
                        rc = CopyTabletData(lpOutput,&tgtcursor->CAPABILITIES,
                            sizeof(UINT));
                        break;
                    case CSR_TYPE:
                        rc = CopyTabletData(lpOutput,&tgtcursor->TYPE,
                            sizeof(UINT));
                        break;
                    default:
                        FIXME("WTI_CURSORS unhandled index %i\n",nIndex);
                        rc = 0;
                }
            }
            break;
        case WTI_DEVICES:
            switch (nIndex)
            {
                case DVC_NAME:
                    rc = CopyTabletData(lpOutput,gSysDevice.NAME,
                                        (wcslen(gSysDevice.NAME)+1) * sizeof(WCHAR));
                    break;
                case DVC_HARDWARE:
                    rc = CopyTabletData(lpOutput,&gSysDevice.HARDWARE,
                                        sizeof(UINT));
                    break;
                case DVC_NCSRTYPES:
                    rc = CopyTabletData(lpOutput,&gSysDevice.NCSRTYPES,
                                        sizeof(UINT));
                    break;
                case DVC_FIRSTCSR:
                    rc = CopyTabletData(lpOutput,&gSysDevice.FIRSTCSR,
                                        sizeof(UINT));
                    break;
                case DVC_PKTRATE:
                    rc = CopyTabletData(lpOutput,&gSysDevice.PKTRATE,
                                        sizeof(UINT));
                    break;
                case DVC_PKTDATA:
                    rc = CopyTabletData(lpOutput,&gSysDevice.PKTDATA,
                                        sizeof(WTPKT));
                    break;
                case DVC_PKTMODE:
                    rc = CopyTabletData(lpOutput,&gSysDevice.PKTMODE,
                                        sizeof(WTPKT));
                    break;
                case DVC_CSRDATA:
                    rc = CopyTabletData(lpOutput,&gSysDevice.CSRDATA,
                                        sizeof(WTPKT));
                    break;
                case DVC_XMARGIN:
                    rc = CopyTabletData(lpOutput,&gSysDevice.XMARGIN,
                                        sizeof(INT));
                    break;
                case DVC_YMARGIN:
                    rc = CopyTabletData(lpOutput,&gSysDevice.YMARGIN,
                                        sizeof(INT));
                    break;
                case DVC_ZMARGIN:
                    rc = 0; /* unsupported */
                    /*
                    rc = CopyTabletData(lpOutput,&gSysDevice.ZMARGIN,
                                        sizeof(INT));
                    */
                    break;
                case DVC_X:
                    rc = CopyTabletData(lpOutput,&gSysDevice.X,
                                        sizeof(AXIS));
                    break;
                case DVC_Y:
                    rc = CopyTabletData(lpOutput,&gSysDevice.Y,
                                        sizeof(AXIS));
                    break;
                case DVC_Z:
                    rc = 0; /* unsupported */
                    /*
                    rc = CopyTabletData(lpOutput,&gSysDevice.Z,
                                        sizeof(AXIS));
                    */
                    break;
                case DVC_NPRESSURE:
                    rc = CopyTabletData(lpOutput,&gSysDevice.NPRESSURE,
                                        sizeof(AXIS));
                    break;
                case DVC_TPRESSURE:
                    rc = 0; /* unsupported */
                    /*
                    rc = CopyTabletData(lpOutput,&gSysDevice.TPRESSURE,
                                        sizeof(AXIS));
                    */
                    break;
                case DVC_ORIENTATION:
                    rc = CopyTabletData(lpOutput,gSysDevice.ORIENTATION,
                                        sizeof(AXIS)*3);
                    break;
                case DVC_ROTATION:
                    rc = 0; /* unsupported */
                    /*
                    rc = CopyTabletData(lpOutput,&gSysDevice.ROTATION,
                                        sizeof(AXIS)*3);
                    */
                    break;
                case DVC_PNPID:
                    rc = CopyTabletData(lpOutput,gSysDevice.PNPID,
                                        (wcslen(gSysDevice.PNPID)+1)*sizeof(WCHAR));
                    break;
                default:
                    FIXME("WTI_DEVICES unhandled index %i\n",nIndex);
                    rc = 0;
            }
            break;
        default:
            FIXME("Unhandled Category %i\n",wCategory);
    }
    return rc;
}

/***********************************************************************
 *           WintabProc   (MACDRV.@)
 */
LRESULT macdrv_WintabProc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, void *buffer )
{
    switch (msg)
    {
    case NtUserWintabAttach:
        return tablet_attach_queue( hwnd );
    case NtUserWintabInfo:
        return get_tablet_info( wparam, lparam, buffer );
    case NtUserWintabInit:
        return load_tablet_info( hwnd );
    case NtUserWintabPacket:
        *(WTPACKET *)buffer = gMsgPacket;
        return 1;
    }
    return 0;
}
