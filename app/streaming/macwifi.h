#pragma once

// The Mac's current Wi-Fi transmit rate in Mbps, or 0 when unknown (no Wi-Fi,
// not a Mac). Reading it needs no location permission.
int macWifiTransmitRateMbps();

// One line describing the Mac's Wi-Fi link (band, channel, width, signal,
// noise, PHY, transmit rate), or empty when unknown. Changes only when the
// link moves: channel/width/PHY change, signal moves 6 dB or rate 25%.
// `force` returns the line even when nothing changed.
const char* macWifiLinkChange(bool force);
