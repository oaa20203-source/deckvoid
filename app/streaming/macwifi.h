#pragma once

// The Mac's current Wi-Fi transmit rate in Mbps, or 0 when unknown (no Wi-Fi,
// not a Mac). Reading it needs no location permission.
int macWifiTransmitRateMbps();
