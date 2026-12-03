#pragma once

#include "core/HttpServer.h"
#include "core/SavedNetwork.h"

namespace espmgr
{

// Reads a network from a web form, as both sites send it (US13.2.1, US13.2.2): `ssid`,
// `password` and `addressing`, which is `dhcp` (the default) or `static`. A static address
// also takes `ip`, `gateway`, `subnet`, and optionally `dns1` and `dns2`; empty DNS fields
// stay unset. Address fields are ignored with DHCP.
//
// Returns the first problem: AddressInvalid for address text that isn't IPv4, then whatever
// SavedNetwork::validate() finds.
SavedNetwork::Problem readNetworkForm(const HttpRequest& request, SavedNetwork& network);

}  // namespace espmgr
