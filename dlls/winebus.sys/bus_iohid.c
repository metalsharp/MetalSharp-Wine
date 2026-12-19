/*  Bus like function for mac HID devices
 *
 * Copyright 2016 CodeWeavers, Aric Stewart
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

#include <stdarg.h>
#include <sys/types.h>

#ifdef __APPLE__
#define DWORD UInt32
#define LPDWORD UInt32*
#define LONG SInt32
#define LPLONG SInt32*
#define E_PENDING __carbon_E_PENDING
#define ULONG __carbon_ULONG
#define E_INVALIDARG __carbon_E_INVALIDARG
#define E_OUTOFMEMORY __carbon_E_OUTOFMEMORY
#define E_HANDLE __carbon_E_HANDLE
#define E_ACCESSDENIED __carbon_E_ACCESSDENIED
#define E_UNEXPECTED __carbon_E_UNEXPECTED
#define E_FAIL __carbon_E_FAIL
#define E_ABORT __carbon_E_ABORT
#define E_POINTER __carbon_E_POINTER
#define E_NOINTERFACE __carbon_E_NOINTERFACE
#define E_NOTIMPL __carbon_E_NOTIMPL
#define S_FALSE __carbon_S_FALSE
#define S_OK __carbon_S_OK
#define HRESULT_FACILITY __carbon_HRESULT_FACILITY
#define IS_ERROR __carbon_IS_ERROR
#define FAILED __carbon_FAILED
#define SUCCEEDED __carbon_SUCCEEDED
#define MAKE_HRESULT __carbon_MAKE_HRESULT
#define HRESULT __carbon_HRESULT
#define STDMETHODCALLTYPE __carbon_STDMETHODCALLTYPE
#define PAGE_SHIFT __carbon_PAGE_SHIFT
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <IOKit/IOCFPlugIn.h>
#undef ULONG
#undef E_INVALIDARG
#undef E_OUTOFMEMORY
#undef E_HANDLE
#undef E_ACCESSDENIED
#undef E_UNEXPECTED
#undef E_FAIL
#undef E_ABORT
#undef E_POINTER
#undef E_NOINTERFACE
#undef E_NOTIMPL
#undef S_FALSE
#undef S_OK
#undef HRESULT_FACILITY
#undef IS_ERROR
#undef FAILED
#undef SUCCEEDED
#undef MAKE_HRESULT
#undef HRESULT
#undef STDMETHODCALLTYPE
#undef DWORD
#undef LPDWORD
#undef LONG
#undef LPLONG
#undef E_PENDING
#undef PAGE_SHIFT
#endif /* __APPLE__ */

#include <pthread.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "ddk/wdm.h"
#include "ddk/hidtypes.h"
#include "wine/debug.h"

#include "unix_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(hid);
#ifdef __APPLE__

const char *debugstr_cf(CFTypeRef t)
{
    CFStringRef s;
    const char* ret;

    if (!t) return "(null)";

    if (CFGetTypeID(t) == CFStringGetTypeID())
        s = CFStringCreateWithFormat(NULL, NULL, CFSTR("\"%@\""), t);
    else
        s = CFCopyDescription(t);
    ret = CFStringGetCStringPtr(s, kCFStringEncodingUTF8);
    if (ret) ret = __wine_dbg_strdup(ret);
    if (!ret)
    {
        char buf[300];
        CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
        ret = __wine_dbg_strdup(buf);
    }
    CFRelease(s);
    return ret;
}

/* protects device_list, between the IOHID callbacks, which run on the bus
 * thread, and iohid_device_stop(), called from other threads */
static pthread_mutex_t iohid_cs = PTHREAD_MUTEX_INITIALIZER;

static IOHIDManagerRef hid_manager;
static CFRunLoopRef run_loop;
static struct list event_queue = LIST_INIT(event_queue);
static struct list device_list = LIST_INIT(device_list);
static const struct bus_options *options;

struct iohid_device
{
    struct unix_device unix_device;
    IOHIDDeviceRef device;
    uint8_t *buffer;
};

static inline struct iohid_device *impl_from_unix_device(struct unix_device *iface)
{
    return CONTAINING_RECORD(iface, struct iohid_device, unix_device);
}

static struct iohid_device *find_device_from_iohid(IOHIDDeviceRef IOHIDDevice)
{
    struct iohid_device *impl;

    LIST_FOR_EACH_ENTRY(impl, &device_list, struct iohid_device, unix_device.entry)
        if (impl->device == IOHIDDevice) return impl;

    return NULL;
}

static void CFStringToWSTR(CFStringRef cstr, LPWSTR wstr, int length)
{
    int len = min(CFStringGetLength(cstr), length - 1);
    CFStringGetCharacters(cstr, CFRangeMake(0, len), (UniChar*)wstr);
    wstr[len] = 0;
}

static DWORD CFNumberToDWORD(CFNumberRef num)
{
    int dwNum = 0;
    if (num)
        CFNumberGetValue(num, kCFNumberIntType, &dwNum);
    return dwNum;
}

static void handle_IOHIDDeviceIOHIDReportCallback(void *context,
        IOReturn result, void *sender, IOHIDReportType type,
        uint32_t reportID, uint8_t *report, CFIndex report_length)
{
    struct unix_device *iface = (struct unix_device *)context;
    struct iohid_device *impl;

    /* the device may have been stopped, and released, by another thread */
    pthread_mutex_lock(&iohid_cs);
    LIST_FOR_EACH_ENTRY(impl, &device_list, struct iohid_device, unix_device.entry)
    {
        if (&impl->unix_device != iface) continue;
        bus_event_queue_input_report(&event_queue, iface, report, report_length);
        break;
    }
    pthread_mutex_unlock(&iohid_cs);
}

static void iohid_device_destroy(struct unix_device *iface)
{
}

static NTSTATUS iohid_device_start(struct unix_device *iface)
{
    DWORD length;
    struct iohid_device *impl = impl_from_unix_device(iface);
    CFNumberRef num;

    num = IOHIDDeviceGetProperty(impl->device, CFSTR(kIOHIDMaxInputReportSizeKey));
    length = CFNumberToDWORD(num);
    impl->buffer = malloc(length);

    IOHIDDeviceRegisterInputReportCallback(impl->device, impl->buffer, length, handle_IOHIDDeviceIOHIDReportCallback, iface);
    return STATUS_SUCCESS;
}

static void iohid_device_stop(struct unix_device *iface)
{
    struct iohid_device *impl = impl_from_unix_device(iface);

    IOHIDDeviceRegisterInputReportCallback(impl->device, NULL, 0, NULL, NULL);

    pthread_mutex_lock(&iohid_cs);
    list_remove(&impl->unix_device.entry);
    pthread_mutex_unlock(&iohid_cs);
}

static NTSTATUS iohid_device_get_report_descriptor(struct unix_device *iface, BYTE *buffer,
                                                   UINT length, UINT *out_length)
{
    struct iohid_device *impl = impl_from_unix_device(iface);
    CFDataRef data = IOHIDDeviceGetProperty(impl->device, CFSTR(kIOHIDReportDescriptorKey));
    int data_length = CFDataGetLength(data);
    const UInt8 *ptr;

    *out_length = data_length;
    if (length < data_length)
        return STATUS_BUFFER_TOO_SMALL;

    ptr = CFDataGetBytePtr(data);
    memcpy(buffer, ptr, data_length);
    return STATUS_SUCCESS;
}

static void iohid_device_set_output_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn result;
    struct iohid_device *impl = impl_from_unix_device(iface);
    result = IOHIDDeviceSetReport(impl->device, kIOHIDReportTypeOutput, packet->reportId,
                                  packet->reportBuffer, packet->reportBufferLen);
    if (result == kIOReturnSuccess)
    {
        io->Information = packet->reportBufferLen;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static void iohid_device_get_feature_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn ret;
    CFIndex report_length = packet->reportBufferLen;
    struct iohid_device *impl = impl_from_unix_device(iface);

    ret = IOHIDDeviceGetReport(impl->device, kIOHIDReportTypeFeature, packet->reportId,
                               packet->reportBuffer, &report_length);
    if (ret == kIOReturnSuccess)
    {
        io->Information = report_length;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static void iohid_device_set_feature_report(struct unix_device *iface, HID_XFER_PACKET *packet, IO_STATUS_BLOCK *io)
{
    IOReturn result;
    struct iohid_device *impl = impl_from_unix_device(iface);

    result = IOHIDDeviceSetReport(impl->device, kIOHIDReportTypeFeature, packet->reportId,
                                  packet->reportBuffer, packet->reportBufferLen);
    if (result == kIOReturnSuccess)
    {
        io->Information = packet->reportBufferLen;
        io->Status = STATUS_SUCCESS;
    }
    else
    {
        io->Information = 0;
        io->Status = STATUS_UNSUCCESSFUL;
    }
}

static const struct raw_device_vtbl iohid_device_vtbl =
{
    iohid_device_destroy,
    iohid_device_start,
    iohid_device_stop,
    iohid_device_get_report_descriptor,
    iohid_device_set_output_report,
    iohid_device_get_feature_report,
    iohid_device_set_feature_report,
};

static io_service_t get_parent_class_object(io_service_t dev, const io_name_t class_name)
{
    io_service_t tmp = dev, tmp2 = 0;

    while (!IORegistryEntryGetParentEntry(tmp, kIOServicePlane, &tmp2))
    {
        if (tmp != dev) IOObjectRelease(tmp);
        tmp = tmp2;
        if (IOObjectConformsTo(tmp, class_name)) return tmp;
    }
    if (tmp && tmp != dev) IOObjectRelease(tmp);
    return 0;
}

static BOOL get_ioregistry_number_value(io_service_t dev, CFStringRef property, UINT *val)
{
    CFDataRef data;
    BOOL ret;

    *val = 0;
    if (!(data = IORegistryEntryCreateCFProperty(dev, property, kCFAllocatorDefault, 0)))
    {
        WARN("Failed to get property %s.\n", debugstr_cf(property));
        return FALSE;
    }

    if ((ret = (CFGetTypeID(data) == CFNumberGetTypeID())))
        *val = CFNumberToDWORD((CFNumberRef)data);
    if (!ret) ERR("Got wrong data type %lu for property %s.\n", CFGetTypeID(data), debugstr_cf(property));
    CFRelease(data);
    return ret;
}

static UINT get_usb_device_number_of_interfaces(io_service_t usb_host_iface)
{
    io_service_t parent, child = 0;
    io_iterator_t iterator = 0;
    UINT iface_count = 0;

    if (IORegistryEntryGetParentEntry(usb_host_iface, kIOServicePlane, &parent))
    {
        ERR("Failed to get parent.\n");
        return -1;
    }

    if (IORegistryEntryGetChildIterator(parent, kIOServicePlane, &iterator))
    {
        ERR("Failed to get child iterator.\n");
        IOObjectRelease(parent);
        return -1;
    }

    while ((child = IOIteratorNext(iterator)))
    {
        if (IOObjectConformsTo(child, kIOUSBHostInterfaceClassName)
                || IOObjectConformsTo(child, kIOUSBInterfaceClassName))
            iface_count++;
        IOObjectRelease(child);
    }

    IOObjectRelease(parent);
    IOObjectRelease(iterator);
    return (iface_count != 0) ? iface_count : -1;
}

static void get_usb_device_info(io_service_t usb_hid_dev, struct device_desc *desc)
{
    UINT class = 0, subclass = 0, protocol = 0, num_ifaces = 0, iface_num = -1;
    io_service_t usb_host_iface = 0;
    BOOL ret = FALSE;

    if (!(usb_host_iface = get_parent_class_object(usb_hid_dev, kIOUSBHostInterfaceClassName))
            && !(usb_host_iface = get_parent_class_object(usb_hid_dev, kIOUSBInterfaceClassName)))
    {
        ERR("Failed to get IOUSBHostInterface class object.\n");
        goto exit;
    }

    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceClass), &class))) goto exit;
    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceSubClass), &subclass))) goto exit;
    if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceProtocol), &protocol))) goto exit;
    if ((num_ifaces = get_usb_device_number_of_interfaces(usb_host_iface)) == 1) iface_num = -1;
    else if (!(ret = get_ioregistry_number_value(usb_host_iface, CFSTR(kUSBHostMatchingPropertyInterfaceNumber), &iface_num))) goto exit;

    desc->bus_id = ((class & 0xff) << 16) | ((subclass & 0xff) << 8) | (protocol & 0xff);
    desc->interface = iface_num;
exit:
    if (usb_host_iface) IOObjectRelease(usb_host_iface);
    if (!ret) desc->bus_type = BUS_TYPE_UNKNOWN;
}

/* USB devices with a vendor-defined primary usage page: licence dongles
 * (Feitian ROCKEY, Sentinel HL and others), security keys and similar
 * devices that Windows programs open through HID.dll. Apple's own devices,
 * such as the Touch Bar, are left out, as are devices that also have a
 * keyboard or pointer collection, since opening those needs the input
 * monitoring permission. */
static BOOL is_vendor_usb_device(IOHIDDeviceRef device, const struct device_desc *desc,
                                 const USAGE_AND_PAGE *usages)
{
    if (desc->bus_type != BUS_TYPE_USB) return FALSE;
    if (usages->UsagePage < 0xff00) return FALSE;
    if (desc->vid == 0x05ac) return FALSE;
    if (IOHIDDeviceConformsTo(device, kHIDPage_GenericDesktop, kHIDUsage_GD_Keyboard) ||
        IOHIDDeviceConformsTo(device, kHIDPage_GenericDesktop, kHIDUsage_GD_Keypad) ||
        IOHIDDeviceConformsTo(device, kHIDPage_GenericDesktop, kHIDUsage_GD_Mouse) ||
        IOHIDDeviceConformsTo(device, kHIDPage_GenericDesktop, kHIDUsage_GD_Pointer))
        return FALSE;
    return TRUE;
}

static void handle_DeviceMatchingCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef IOHIDDevice)
{
    struct device_desc desc =
    {
        .interface = -1, .bus_id = -1, .is_hidraw = TRUE,
        .parent = { '/','b','u','s','/','i','o','h','i','d',0 },
    };
    struct iohid_device *impl;
    USAGE_AND_PAGE usages;
    CFStringRef str;
    IOReturn ret;

    usages.UsagePage = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDPrimaryUsagePageKey)));
    usages.Usage = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDPrimaryUsageKey)));

    desc.vid = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDVendorIDKey)));
    desc.pid = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDProductIDKey)));
    desc.version = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDVersionNumberKey)));
    desc.index = CFNumberToDWORD(IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDLocationIDKey)));

    if ((str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDTransportKey))))
    {
        if (!CFStringCompare(str, CFSTR(kIOHIDTransportBluetoothValue), 0) ||
                            !CFStringCompare(str, CFSTR(kIOHIDTransportBluetoothLowEnergyValue), 0))
            desc.bus_type = BUS_TYPE_BLUETOOTH;
        else if (!CFStringCompare(str, CFSTR(kIOHIDTransportUSBValue), 0))
            desc.bus_type = BUS_TYPE_USB;
    }

    if (is_vendor_usb_device(IOHIDDevice, &desc, &usages))
        TRACE("HID device %p (vid %04x, pid %04x): vendor-defined usage page %04x\n",
              IOHIDDevice, desc.vid, desc.pid, usages.UsagePage);
    else if (usages.UsagePage != HID_USAGE_PAGE_GENERIC ||
        !(usages.Usage == HID_USAGE_GENERIC_JOYSTICK || usages.Usage == HID_USAGE_GENERIC_GAMEPAD ||
          usages.Usage == HID_USAGE_GENERIC_MULTI_AXIS_CONTROLLER))
    {
        /* winebus isn't currently meant to handle anything but these (a multi-axis
         * controller is a 3D mouse, which CAD programs read as a HID device), and
         * opening keyboards, mice, or the Touch Bar on older MacBooks triggers
         * a permissions dialog for input monitoring.
         */
        WARN("Ignoring HID device %p (vid %04x, pid %04x): not a joystick, gamepad or 3D mouse\n", IOHIDDevice, desc.vid, desc.pid);
        return;
    }

    if (desc.bus_type == BUS_TYPE_USB) get_usb_device_info(IOHIDDeviceGetService(IOHIDDevice), &desc);

    if ((ret = IOHIDDeviceOpen(IOHIDDevice, 0)) != kIOReturnSuccess)
    {
        const char *reason = "";
        if (ret == kIOReturnExclusiveAccess) reason = ", another program has seized it";
        else if (ret == kIOReturnNotPermitted || ret == kIOReturnNotPrivileged)
            reason = ", it needs the Input Monitoring permission";
        ERR("Failed to open HID device %p (vid %04x, pid %04x), error %#x%s\n", IOHIDDevice,
            desc.vid, desc.pid, ret, reason);
        return;
    }
    IOHIDDeviceScheduleWithRunLoop(IOHIDDevice, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);

    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDManufacturerKey));
    if (str) CFStringToWSTR(str, desc.manufacturer, ARRAY_SIZE(desc.manufacturer));
    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDProductKey));
    if (str) CFStringToWSTR(str, desc.product, ARRAY_SIZE(desc.product));
    str = IOHIDDeviceGetProperty(IOHIDDevice, CFSTR(kIOHIDSerialNumberKey));
    if (str) CFStringToWSTR(str, desc.serialnumber, ARRAY_SIZE(desc.serialnumber));

    /* Leave desc.is_gamepad unset. winexinput.sys and xinput read an is_gamepad
     * device's own report descriptor as winebus's gamepad layout: sticks on X/Y
     * and Rx/Ry, triggers on Z and Rz, buttons 1-10 in Xbox order. The raw
     * descriptors IOHID gives us don't follow it: Xbox pads over Bluetooth put
     * the right stick on Z/Rz and the triggers on Simulation Brake/Accelerator,
     * with a different button order, and the 360Controller driver reports the
     * raw XUSB button bits. As plain HID joysticks they still work in DInput
     * and as WGI raw controllers; the SDL bus gives them an XInput mapping. */

    TRACE("dev %p, desc %s.\n", IOHIDDevice, debugstr_device_desc(&desc));

    if (!(impl = raw_device_create(&iohid_device_vtbl, sizeof(struct iohid_device)))) return;
    impl->device = IOHIDDevice;
    impl->buffer = NULL;

    pthread_mutex_lock(&iohid_cs);
    list_add_tail(&device_list, &impl->unix_device.entry);
    bus_event_queue_device_created(&event_queue, &impl->unix_device, &desc);
    pthread_mutex_unlock(&iohid_cs);
}

static void handle_RemovalCallback(void *context, IOReturn result, void *sender, IOHIDDeviceRef IOHIDDevice)
{
    struct iohid_device *impl;

    TRACE("OS/X IOHID Device Removed %p\n", IOHIDDevice);
    IOHIDDeviceRegisterInputReportCallback(IOHIDDevice, NULL, 0, NULL, NULL);
    /* Note: Yes, we leak the buffer. But according to research there is no
             safe way to deallocate that buffer. */
    IOHIDDeviceUnscheduleFromRunLoop(IOHIDDevice, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    IOHIDDeviceClose(IOHIDDevice, 0);

    pthread_mutex_lock(&iohid_cs);
    impl = find_device_from_iohid(IOHIDDevice);
    if (impl) bus_event_queue_device_removed(&event_queue, &impl->unix_device);
    else WARN("failed to find device for iohid device %p\n", IOHIDDevice);
    pthread_mutex_unlock(&iohid_cs);
}

/* Xbox 360 gamepads on USB, and the pads that speak their protocol (8BitDo in X-input mode,
 * Logitech F310/F710 in X mode, PowerA, Hori and other licensed pads).
 *
 * They are not HID devices: their interface is vendor-defined (class 0xff, subclass 0x5d,
 * protocol 1), macOS has no driver for it, and so neither IOHID above nor SDL sees them.
 * This reads the interface itself and gives winebus a gamepad of its own layout, the one
 * winexinput.sys and xinput read; rumble goes to the pad's two motors. The wireless receiver
 * (protocol 0x81) speaks another protocol and is left alone. */

struct xusb_device
{
    struct unix_device unix_device;
    IOUSBInterfaceInterface300 **intf;
    CFRunLoopSourceRef source;
    UInt8 in_pipe, out_pipe;
    UInt8 buffer[64];
    BOOL started;
    BOOL removed;
};

/* guarded by iohid_cs */
static struct list xusb_list = LIST_INIT(xusb_list);
static IONotificationPortRef xusb_port;
static io_iterator_t xusb_iterator;

static inline struct xusb_device *xusb_from_unix_device(struct unix_device *iface)
{
    return CONTAINING_RECORD(iface, struct xusb_device, unix_device);
}

/* iohid_cs must be held */
static BOOL xusb_is_listed(struct xusb_device *device)
{
    struct xusb_device *impl;

    LIST_FOR_EACH_ENTRY(impl, &xusb_list, struct xusb_device, unix_device.entry)
        if (impl == device) return TRUE;
    return FALSE;
}

/* The report of an Xbox 360 pad: 0x00, its length, two bytes of buttons, the triggers, then
 * the sticks as little-endian 16-bit numbers with up as positive, which is what winebus's
 * gamepad wants. Button numbers are the SDL bus's for a mapped controller. */
static void xusb_set_state(struct unix_device *iface, const UInt8 *data)
{
    static const struct { UInt8 byte, mask, button; } buttons[] =
    {
        {3, 0x10, 0}, {3, 0x20, 1}, {3, 0x40, 2}, {3, 0x80, 3},     /* A B X Y */
        {3, 0x01, 4}, {3, 0x02, 5}, {2, 0x20, 6}, {2, 0x10, 7},     /* LB RB back start */
        {2, 0x40, 8}, {2, 0x80, 9},                                 /* stick clicks */
        {2, 0x01, 10}, {2, 0x08, 11}, {2, 0x02, 12}, {2, 0x04, 13}, /* up right down left */
        {3, 0x04, 16},                                              /* guide */
    };
    BOOL up = !!(data[2] & 0x01), down = !!(data[2] & 0x02), left = !!(data[2] & 0x04), right = !!(data[2] & 0x08);
    unsigned int i;

    for (i = 0; i < 4; i++)
        hid_device_set_abs_axis(iface, i, (SInt16)(data[6 + 2 * i] | (data[7 + 2 * i] << 8)));
    hid_device_set_abs_axis(iface, 4, data[4] * 32767 / 255);
    hid_device_set_abs_axis(iface, 5, data[5] * 32767 / 255);
    hid_device_set_hatswitch_x(iface, 0, right - left);
    hid_device_set_hatswitch_y(iface, 0, down - up);
    for (i = 0; i < ARRAY_SIZE(buttons); i++)
        hid_device_set_button(iface, buttons[i].button, !!(data[buttons[i].byte] & buttons[i].mask));
}

static void xusb_read_callback(void *refcon, IOReturn result, void *arg0);

/* iohid_cs must be held */
static void xusb_read(struct xusb_device *impl)
{
    IOReturn ret = (*impl->intf)->ReadPipeAsync(impl->intf, impl->in_pipe, impl->buffer, sizeof(impl->buffer),
                                                xusb_read_callback, impl);
    if (ret == kIOReturnSuccess || impl->removed) return;
    WARN("could not read from gamepad %p: %#x\n", impl, (int)ret);
    impl->removed = TRUE;
    bus_event_queue_device_removed(&event_queue, &impl->unix_device);
}

static void xusb_read_callback(void *refcon, IOReturn result, void *arg0)
{
    struct xusb_device *impl = refcon;
    UInt32 length = (UInt32)(uintptr_t)arg0;

    /* the device may have been stopped, and released, by another thread */
    pthread_mutex_lock(&iohid_cs);
    if (xusb_is_listed(impl) && !impl->removed)
    {
        if (result == kIOReturnSuccess || result == kIOReturnOverrun)
        {
            if (result == kIOReturnSuccess && length >= 14 && impl->buffer[0] == 0x00)
            {
                struct hid_device_state *state = &impl->unix_device.hid_device_state;
                /* a pad not yet started keeps its state for its first report */
                xusb_set_state(&impl->unix_device, impl->buffer);
                if (impl->started)
                    bus_event_queue_input_report(&event_queue, &impl->unix_device, state->report_buf, state->report_len);
            }
            xusb_read(impl);
        }
        else
        {
            /* unplugged, or the interface was closed */
            TRACE("gamepad %p is gone: %#x\n", impl, (int)result);
            impl->removed = TRUE;
            bus_event_queue_device_removed(&event_queue, &impl->unix_device);
        }
    }
    pthread_mutex_unlock(&iohid_cs);
}

static void xusb_device_destroy(struct unix_device *iface)
{
}

static NTSTATUS xusb_device_start(struct unix_device *iface)
{
    struct xusb_device *impl = xusb_from_unix_device(iface);

    pthread_mutex_lock(&iohid_cs);
    impl->started = TRUE;
    pthread_mutex_unlock(&iohid_cs);
    return STATUS_SUCCESS;
}

static void xusb_device_stop(struct unix_device *iface)
{
    struct xusb_device *impl = xusb_from_unix_device(iface);
    IOUSBInterfaceInterface300 **intf;
    CFRunLoopSourceRef source;

    pthread_mutex_lock(&iohid_cs);
    impl->started = FALSE;
    if (xusb_is_listed(impl)) list_remove(&impl->unix_device.entry);
    intf = impl->intf;
    source = impl->source;
    impl->intf = NULL;
    impl->source = NULL;
    pthread_mutex_unlock(&iohid_cs);

    /* the pending read ends as aborted; its callback no longer finds the device */
    if (source)
    {
        if (run_loop) CFRunLoopRemoveSource(run_loop, source, kCFRunLoopDefaultMode);
        CFRelease(source);
    }
    if (intf)
    {
        (*intf)->USBInterfaceClose(intf);
        (*intf)->Release(intf);
    }
}

static NTSTATUS xusb_device_haptics_start(struct unix_device *iface, UINT duration_ms,
                                          USHORT rumble_intensity, USHORT buzz_intensity,
                                          USHORT left_intensity, USHORT right_intensity)
{
    struct xusb_device *impl = xusb_from_unix_device(iface);
    /* the large motor on the left, the small one on the right */
    UInt8 packet[8] = {0x00, 0x08, 0x00, rumble_intensity >> 8, buzz_intensity >> 8, 0x00, 0x00, 0x00};
    IOUSBInterfaceInterface300 **intf;
    IOReturn ret;
    UInt8 pipe;

    TRACE("iface %p, duration_ms %u, rumble_intensity %u, buzz_intensity %u.\n",
          iface, duration_ms, rumble_intensity, buzz_intensity);

    pthread_mutex_lock(&iohid_cs);
    if ((intf = impl->intf)) (*intf)->AddRef(intf);
    pipe = impl->out_pipe;
    pthread_mutex_unlock(&iohid_cs);

    if (!intf) return STATUS_DEVICE_NOT_CONNECTED;
    if (!pipe)
    {
        (*intf)->Release(intf);
        return STATUS_NOT_SUPPORTED;
    }
    ret = (*intf)->WritePipe(intf, pipe, packet, sizeof(packet));
    (*intf)->Release(intf);
    return ret == kIOReturnSuccess ? STATUS_SUCCESS : STATUS_DEVICE_NOT_CONNECTED;
}

static NTSTATUS xusb_device_haptics_stop(struct unix_device *iface)
{
    return xusb_device_haptics_start(iface, 0, 0, 0, 0, 0);
}

static NTSTATUS xusb_device_physical_device_control(struct unix_device *iface, USAGE control)
{
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xusb_device_physical_device_set_gain(struct unix_device *iface, BYTE percent)
{
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xusb_device_physical_effect_control(struct unix_device *iface, BYTE index,
                                                    USAGE control, BYTE iterations)
{
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS xusb_device_physical_effect_update(struct unix_device *iface, BYTE index,
                                                   struct effect_params *params)
{
    return STATUS_NOT_SUPPORTED;
}

static const struct hid_device_vtbl xusb_device_vtbl =
{
    xusb_device_destroy,
    xusb_device_start,
    xusb_device_stop,
    xusb_device_haptics_start,
    xusb_device_haptics_stop,
    xusb_device_physical_device_control,
    xusb_device_physical_device_set_gain,
    xusb_device_physical_effect_control,
    xusb_device_physical_effect_update,
};

static DWORD xusb_number(io_service_t service, CFStringRef key)
{
    CFTypeRef value = IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                                      kIORegistryIterateRecursively | kIORegistryIterateParents);
    DWORD number = 0;

    if (!value) return 0;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) number = CFNumberToDWORD(value);
    CFRelease(value);
    return number;
}

static void xusb_string(io_service_t service, CFStringRef key, WCHAR *buffer, int length)
{
    CFTypeRef value = IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                                      kIORegistryIterateRecursively | kIORegistryIterateParents);

    if (!value) return;
    if (CFGetTypeID(value) == CFStringGetTypeID()) CFStringToWSTR(value, buffer, length);
    CFRelease(value);
}

static void xusb_add_device(io_service_t service)
{
    static const USAGE_AND_PAGE device_usage = {.UsagePage = HID_USAGE_PAGE_GENERIC, .Usage = HID_USAGE_GENERIC_GAMEPAD};
    static const UInt8 led_player_1[3] = {0x01, 0x03, 0x06};
    struct device_desc desc =
    {
        .interface = -1, .bus_id = -1, .bus_type = BUS_TYPE_USB, .is_gamepad = TRUE,
        .parent = {'/','b','u','s','/','x','u','s','b',0},
    };
    IOUSBInterfaceInterface300 **intf = NULL;
    IOCFPlugInInterface **plugin = NULL;
    CFRunLoopSourceRef source = NULL;
    UInt8 in_pipe = 0, out_pipe = 0, count = 0, i;
    struct xusb_device *impl;
    uint64_t entry_id = 0;
    SInt32 score;
    IOReturn ret;

    desc.vid = xusb_number(service, CFSTR("idVendor"));
    desc.pid = xusb_number(service, CFSTR("idProduct"));
    desc.version = xusb_number(service, CFSTR("bcdDevice"));
    xusb_string(service, CFSTR("USB Vendor Name"), desc.manufacturer, ARRAY_SIZE(desc.manufacturer));
    xusb_string(service, CFSTR("USB Product Name"), desc.product, ARRAY_SIZE(desc.product));
    xusb_string(service, CFSTR("USB Serial Number"), desc.serialnumber, ARRAY_SIZE(desc.serialnumber));
    if (!desc.product[0]) memcpy(desc.product, L"Controller (XBOX 360 For Windows)", sizeof(L"Controller (XBOX 360 For Windows)"));
    IORegistryEntryGetRegistryEntryID(service, &entry_id);
    desc.index = (UINT)entry_id;

    ret = IOCreatePlugInInterfaceForService(service, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID,
                                            &plugin, &score);
    if (ret != kIOReturnSuccess || !plugin)
    {
        WARN("no access to the interface of %04x:%04x: %#x\n", desc.vid, desc.pid, (int)ret);
        return;
    }
    (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID300), (void *)&intf);
    IODestroyPlugInInterface(plugin);
    if (!intf) return;

    /* another program (a driver for these pads, or another Wine) has it */
    if ((ret = (*intf)->USBInterfaceOpen(intf)) != kIOReturnSuccess)
    {
        WARN("could not open the interface of %04x:%04x: %#x\n", desc.vid, desc.pid, (int)ret);
        (*intf)->Release(intf);
        return;
    }

    (*intf)->GetNumEndpoints(intf, &count);
    for (i = 1; i <= count; i++)
    {
        UInt8 direction, number, type, interval;
        UInt16 packet_size;

        if ((*intf)->GetPipeProperties(intf, i, &direction, &number, &type, &packet_size, &interval) != kIOReturnSuccess)
            continue;
        if (type != kUSBInterrupt) continue;
        if (direction == kUSBIn && !in_pipe) in_pipe = i;
        if (direction == kUSBOut && !out_pipe) out_pipe = i;
    }
    if (!in_pipe || (*intf)->CreateInterfaceAsyncEventSource(intf, &source) != kIOReturnSuccess || !source)
    {
        WARN("%04x:%04x has no input to read\n", desc.vid, desc.pid);
        goto failed;
    }

    if (!(impl = hid_device_create(&xusb_device_vtbl, sizeof(struct xusb_device)))) goto failed;
    if (!hid_device_begin_report_descriptor(&impl->unix_device, &device_usage) ||
        !hid_device_add_gamepad(&impl->unix_device) ||
        (out_pipe && !hid_device_add_haptics(&impl->unix_device)) ||
        !hid_device_end_report_descriptor(&impl->unix_device))
    {
        free(impl);
        goto failed;
    }
    impl->intf = intf;
    impl->source = source;
    impl->in_pipe = in_pipe;
    impl->out_pipe = out_pipe;

    TRACE("gamepad %p, desc %s.\n", impl, debugstr_device_desc(&desc));

    CFRunLoopAddSource(run_loop, source, kCFRunLoopDefaultMode);
    /* the ring of light stops blinking and shows the first player */
    if (out_pipe) (*intf)->WritePipe(intf, out_pipe, (void *)led_player_1, sizeof(led_player_1));

    pthread_mutex_lock(&iohid_cs);
    list_add_tail(&xusb_list, &impl->unix_device.entry);
    bus_event_queue_device_created(&event_queue, &impl->unix_device, &desc);
    xusb_read(impl);
    pthread_mutex_unlock(&iohid_cs);
    return;

failed:
    if (source) CFRelease(source);
    (*intf)->USBInterfaceClose(intf);
    (*intf)->Release(intf);
}

static void xusb_matched(void *refcon, io_iterator_t iterator)
{
    io_service_t service;

    while ((service = IOIteratorNext(iterator)))
    {
        xusb_add_device(service);
        IOObjectRelease(service);
    }
}

/* Called on the bus thread, once run_loop is set. */
static void xusb_bus_init(void)
{
    CFMutableDictionaryRef matching;
    int values[3] = {0xff, 0x5d, 0x01}, i;
    CFStringRef keys[3] = {CFSTR("bInterfaceClass"), CFSTR("bInterfaceSubClass"), CFSTR("bInterfaceProtocol")};

    if (!(matching = IOServiceMatching("IOUSBHostInterface"))) return;
    for (i = 0; i < 3; i++)
    {
        CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &values[i]);
        CFDictionarySetValue(matching, keys[i], number);
        CFRelease(number);
    }
    if (!(xusb_port = IONotificationPortCreate(kIOMainPortDefault)))
    {
        CFRelease(matching);
        return;
    }
    CFRunLoopAddSource(run_loop, IONotificationPortGetRunLoopSource(xusb_port), kCFRunLoopDefaultMode);
    /* takes the dictionary */
    if (IOServiceAddMatchingNotification(xusb_port, kIOFirstMatchNotification, matching, xusb_matched, NULL,
                                         &xusb_iterator) != kIOReturnSuccess)
    {
        WARN("no notifications for Xbox 360 gamepads\n");
        return;
    }
    /* the pads that are plugged in already; this also arms the notification */
    xusb_matched(NULL, xusb_iterator);
}

static void xusb_bus_stop(void)
{
    if (xusb_iterator) IOObjectRelease(xusb_iterator);
    xusb_iterator = 0;
    if (xusb_port) IONotificationPortDestroy(xusb_port);
    xusb_port = NULL;
}

NTSTATUS iohid_bus_init(void *args)
{
    TRACE("args %p\n", args);

    options = args;

    if (!(hid_manager = IOHIDManagerCreate(kCFAllocatorDefault, 0L)))
    {
        ERR("IOHID manager creation failed\n");
        return STATUS_UNSUCCESSFUL;
    }

    run_loop = CFRunLoopGetCurrent();

    IOHIDManagerSetDeviceMatching(hid_manager, NULL);
    IOHIDManagerRegisterDeviceMatchingCallback(hid_manager, handle_DeviceMatchingCallback, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(hid_manager, handle_RemovalCallback, NULL);
    IOHIDManagerScheduleWithRunLoop(hid_manager, run_loop, kCFRunLoopDefaultMode);
    xusb_bus_init();
    return STATUS_SUCCESS;
}

NTSTATUS iohid_bus_wait(void *args)
{
    struct bus_event *result = args;
    CFRunLoopRunResult ret;

    /* cleanup previously returned event */
    bus_event_cleanup(result);

    do
    {
        if (bus_event_queue_pop(&event_queue, result)) return STATUS_PENDING;
        /* don't hold iohid_cs here: iohid_device_stop() would wait for the
         * next HID event, or for the 10 s timeout */
        ret = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 10, TRUE);
    } while (ret != kCFRunLoopRunStopped);

    TRACE("IOHID main loop exiting\n");
    xusb_bus_stop();
    bus_event_queue_destroy(&event_queue);
    IOHIDManagerRegisterDeviceMatchingCallback(hid_manager, NULL, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(hid_manager, NULL, NULL);
    CFRelease(hid_manager);
    return STATUS_SUCCESS;
}

NTSTATUS iohid_bus_stop(void *args)
{
    if (!run_loop) return STATUS_SUCCESS;

    IOHIDManagerUnscheduleFromRunLoop(hid_manager, run_loop, kCFRunLoopDefaultMode);
    CFRunLoopStop(run_loop);
    return STATUS_SUCCESS;
}

#else

NTSTATUS iohid_bus_init(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS iohid_bus_wait(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS iohid_bus_stop(void *args)
{
    WARN("IOHID support not compiled in!\n");
    return STATUS_NOT_IMPLEMENTED;
}

#endif /* __APPLE__ */
