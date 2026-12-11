#include "macwifi.h"

#import <CoreWLAN/CoreWLAN.h>

int macWifiTransmitRateMbps()
{
    @autoreleasepool {
        CWInterface* iface = [[CWWiFiClient sharedWiFiClient] interface];
        if (iface == nil || !iface.powerOn) {
            return 0;
        }
        return (int)iface.transmitRate;
    }
}
