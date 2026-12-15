/*
 * sidbridge-unix-drv.c - The SID bridge's serial port (macOS, Linux, BSD).
 *
 * Written by
 *  Bernd Seidenspinner
 *
 * This file is part of VICE, the Versatile Commodore Emulator.
 * See README for copyright notice.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 *  02111-1307  USA.
 *
 */

#include "vice.h"

#ifdef HAVE_SIDBRIDGE

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#ifdef MACOS_COMPILE
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/serial/IOSerialKeys.h>
#else
#include <dirent.h>
#endif

#include "log.h"
#include "sidbridge.h"
#include "types.h"

/* The bridge's USB product name. Other ports are never opened: bytes sent
   to one could do anything to the device behind it. */
#define PRODUCT "SID bridge"

static int fd = -1;

#ifdef MACOS_COMPILE
static int find_port(char *path, size_t len)
{
    io_iterator_t ports;
    io_object_t port;
    int found = 0;

    /* 0: the default main port */
    if (IOServiceGetMatchingServices(0, IOServiceMatching(kIOSerialBSDServiceValue), &ports) != KERN_SUCCESS) {
        return 0;
    }
    while (!found && (port = IOIteratorNext(ports))) {
        CFTypeRef name = IORegistryEntrySearchCFProperty(port, kIOServicePlane,
            CFSTR("USB Product Name"), kCFAllocatorDefault,
            kIORegistryIterateRecursively | kIORegistryIterateParents);

        if (name) {
            if (CFGetTypeID(name) == CFStringGetTypeID()
                && CFStringCompare((CFStringRef)name, CFSTR(PRODUCT), 0) == kCFCompareEqualTo) {
                CFTypeRef dev = IORegistryEntryCreateCFProperty(port, CFSTR(kIOCalloutDeviceKey), kCFAllocatorDefault, 0);

                if (dev) {
                    found = CFGetTypeID(dev) == CFStringGetTypeID()
                        && CFStringGetCString((CFStringRef)dev, path, (CFIndex)len, kCFStringEncodingUTF8);
                    CFRelease(dev);
                }
            }
            CFRelease(name);
        }
        IOObjectRelease(port);
    }
    IOObjectRelease(ports);
    return found;
}
#else
/* udev's links have the product name in theirs, with _ for a space */
static int find_port(char *path, size_t len)
{
    static const char by_id[] = "/dev/serial/by-id";
    DIR *dir = opendir(by_id);
    struct dirent *e;
    int found = 0;

    if (!dir) {
        return 0;
    }
    while (!found && (e = readdir(dir))) {
        if (strstr(e->d_name, "SID_bridge")) {
            int n = snprintf(path, len, "%s/%s", by_id, e->d_name);

            found = n > 0 && (size_t)n < len;
        }
    }
    closedir(dir);
    return found;
}
#endif

int sidbridge_drv_open(const char *name)
{
    char path[1024];
    struct termios t;

    sidbridge_drv_close();
    if (!name || !*name) {
        if (!find_port(path, sizeof(path))) {
            return -1;
        }
        name = path;
    }
    fd = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }
    if (tcgetattr(fd, &t) < 0) {
        log_error(LOG_DEFAULT, "SIDBridge: %s is not a serial port.", name);
        sidbridge_drv_close();
        return -1;
    }
    ioctl(fd, TIOCEXCL);   /* nobody else opens it meanwhile */
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD | HUPCL;   /* HUPCL: DTR falls when we are gone, and the bridge is silent */
    cfsetspeed(&t, B115200);   /* USB ignores it */
    if (tcsetattr(fd, TCSANOW, &t) < 0) {
        sidbridge_drv_close();
        return -1;
    }
    tcflush(fd, TCIOFLUSH);
    log_message(LOG_DEFAULT, "SIDBridge: opened %s.", name);
    return 0;
}

void sidbridge_drv_close(void)
{
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

static int result(ssize_t n)
{
    if (n >= 0) {
        return (int)n;
    }
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
}

int sidbridge_drv_write(const uint8_t *buf, int len)
{
    return result(write(fd, buf, (size_t)len));
}

int sidbridge_drv_read(uint8_t *buf, int len)
{
    return result(read(fd, buf, (size_t)len));
}

#endif /* HAVE_SIDBRIDGE */
