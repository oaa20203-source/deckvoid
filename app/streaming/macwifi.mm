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

const char* macWifiLinkChange(bool force)
{
    static char line[200];
    static long lastChannel = -1, lastWidth = -1, lastPhy = -1, lastRssi = 0;
    static double lastRate = 0;
    @autoreleasepool {
        CWInterface* iface = [[CWWiFiClient sharedWiFiClient] interface];
        if (iface == nil || !iface.powerOn) {
            return "";
        }
        CWChannel* channel = iface.wlanChannel;
        const long number = channel ? (long)channel.channelNumber : 0;
        const long width = channel ? (long)channel.channelWidth : 0;
        const long phy = (long)iface.activePHYMode;
        const long rssi = (long)iface.rssiValue;
        const double rate = iface.transmitRate;
        const bool changed = number != lastChannel || width != lastWidth || phy != lastPhy ||
            labs(rssi - lastRssi) >= 6 || (lastRate > 0 && (rate < lastRate * 0.75 || rate > lastRate * 1.25));
        if (!force && !changed) {
            return "";
        }
        lastChannel = number; lastWidth = width; lastPhy = phy; lastRssi = rssi; lastRate = rate;
        static const char* widths[] = { "?", "20", "40", "80", "160" };
        static const char* phys[] = { "none", "a", "b", "g", "n", "ac", "ax", "be" };
        const long band = channel ? (long)channel.channelBand : 0;
        snprintf(line, sizeof(line), "%s GHz channel %ld, %s MHz, 802.11%s, signal %ld dBm, noise %ld dBm, rate %.0f Mbps",
                 band == 1 ? "2.4" : band == 2 ? "5" : band == 3 ? "6" : "?", number,
                 (width >= 0 && width <= 4) ? widths[width] : "?", (phy >= 0 && phy <= 7) ? phys[phy] : "?",
                 rssi, (long)iface.noiseMeasurement, rate);
        return line;
    }
}
