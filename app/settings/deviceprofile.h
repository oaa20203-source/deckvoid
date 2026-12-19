#pragma once

#include <QtGlobal>
#include <QFile>
#include <QByteArray>
#include <algorithm>

// Per-device stream defaults (host recommendations CR 7, CR 13, 2026-11-04).
// They apply only to settings the user has never saved; a saved setting wins.
//
// - Steam Deck: 1280x800 at 90 fps (the OLED panel), HEVC, ceiling 30 Mbps,
//   start 20 Mbps, never below 20 Mbps. 1280x800 is 0.17 of the Mac's pixel count; 15 to 25 Mbps at
//   90 fps gives the same quality.
// - Mac: ceiling 55 Mbps, start 45 Mbps. Every loss on the Wi-Fi host sat above
//   50 Mbps; 47.5 to 50 was clean.
//
// The start rate is where the adaptive bitrate begins; it ramps up to the
// ceiling (the user's bitrate) while the link stays clean.
struct DeviceProfile
{
    bool steamDeck = false;
    int width = 0;        // 0: no device default
    int height = 0;
    int fps = 0;
    int ceilingKbps = 0;
    int startKbps = 0;    // 0: start at the ceiling
    int minimumKbps = 0;  // the adaptive bitrate never goes below this (0: no device minimum)

    static bool isSteamDeck()
    {
#ifdef Q_OS_LINUX
        if (qgetenv("SteamDeck") == "1") {
            return true;
        }
        QFile product("/sys/devices/virtual/dmi/id/product_name");
        if (product.open(QIODevice::ReadOnly)) {
            const QByteArray name = product.readAll().trimmed();
            return name == "Jupiter" || name == "Galileo";
        }
#endif
        return false;
    }

    static DeviceProfile current()
    {
        DeviceProfile p;
        if (isSteamDeck()) {
            p.steamDeck = true;
            p.width = 1280;
            p.height = 800;
            p.fps = 90;
            p.ceilingKbps = 30000;
            p.startKbps = 20000;
            p.minimumKbps = 20000;
        }
#ifdef Q_OS_DARWIN
        else {
            p.ceilingKbps = 55000;
            // Starts at the user's bitrate: the adaptive bitrate backs off only
            // for sustained loss or queueing
        }
#endif
        return p;
    }

    // Where the adaptive bitrate starts for a given ceiling
    int startFor(int ceiling) const
    {
        return startKbps > 0 ? std::min(ceiling, startKbps) : ceiling;
    }
};
