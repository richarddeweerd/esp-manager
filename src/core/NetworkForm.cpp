#include "core/NetworkForm.h"

#include <string>

namespace espmgr
{

namespace
{

// Reads one address field. Empty leaves `out` unset; returns false for anything else that
// isn't IPv4.
bool readAddress(const HttpRequest& request, const char* name, Ipv4Address& out)
{
    const std::string text = request.arg(name).value_or("");
    if (text.empty())
    {
        out = Ipv4Address();
        return true;
    }
    const std::optional<Ipv4Address> parsed = Ipv4Address::parse(text);
    if (!parsed)
    {
        return false;
    }
    out = *parsed;
    return true;
}

}  // namespace

SavedNetwork::Problem readNetworkForm(const HttpRequest& request, SavedNetwork& network)
{
    network.ssid = request.arg("ssid").value_or("");
    network.password = request.arg("password").value_or("");
    network.dhcp = request.arg("addressing").value_or("dhcp") != "static";
    network.staticIp = StaticIpConfig();
    if (!network.dhcp)
    {
        StaticIpConfig& ip = network.staticIp;
        if (!readAddress(request, "ip", ip.ip) || !readAddress(request, "gateway", ip.gateway) ||
            !readAddress(request, "subnet", ip.subnet) || !readAddress(request, "dns1", ip.dns1) ||
            !readAddress(request, "dns2", ip.dns2))
        {
            return SavedNetwork::Problem::AddressInvalid;
        }
    }
    return network.validate();
}

}  // namespace espmgr
