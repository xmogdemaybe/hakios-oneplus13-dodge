/*
 * Stand-ins for Apple's closed kernel extensions: just enough of each for the stock Darwin
 * user space to work on a machine without Apple hardware. The platform expert
 * (GenericARMPE) starts them once the registry is up.
 *
 *   MiniIOSurface.cpp              IOSurface: pixel buffers shared between processes
 *   MiniIOMobileFramebuffer.cpp    IOMobileFramebuffer: the display (the boot framebuffer)
 *   MiniAppleARMBacklight.cpp      AppleARMBacklight: the display's brightness, as CoreBrightness sets it
 *   MiniAppleKeyStore.cpp          AppleKeyStore: the keybag of a device without a passcode
 *   MiniIONetworkStack.cpp         IONetworkStack: what configd's interface namer waits for
 *   MiniIOReport.cpp               IOReportHub: what libIOReport reads the drivers' reports through
 */
#ifndef _IOKIT_MINIDRIVERS_H
#define _IOKIT_MINIDRIVERS_H

#include <IOKit/IOService.h>

void MiniIOSurfaceStart(IOService * provider);
void MiniIOMobileFramebufferStart(IOService * provider);
void MiniAppleARMBacklightStart(IOService * provider);
IOReturn MiniAppleARMBacklightFramebufferProperties(OSObject * properties);
void MiniAppleKeyStoreStart(void);
void MiniIONetworkStackStart(void);
void MiniFairPlayStart(void);
void MiniIOHIDResourceStart(void);
void MiniIOReportStart(void);

#endif /* _IOKIT_MINIDRIVERS_H */
