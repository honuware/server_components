#pragma once

#include <string>

namespace Util {

// The address a server listens on, from HONUWARE_BIND_ADDRESS.
//
// Unset, or set but empty: "0.0.0.0" (every network address, Crow's own
// default), so production and a developer's own runs don't change.
// Streams and walkthroughs set "127.0.0.1": a program that listens only on
// this machine's own address never triggers the Windows Firewall prompt, which
// is remembered per program file and so asks again for every worktree's build
// (Better using Claude for Agentic development, D8 / 2.1).
//
// Throws std::runtime_error naming the variable and the value when the value
// isn't an IPv4 or IPv6 address, so a typo stops the server at startup rather
// than inside Crow's run().
constexpr const char* kBindAddressEnvVar = "HONUWARE_BIND_ADDRESS";
constexpr const char* kDefaultBindAddress = "0.0.0.0";

std::string ReadBindAddress();

// The check ReadBindAddress applies: true for an IPv4 or IPv6 address, false
// for anything else (a host name, an empty string, a port suffix).
bool IsIpAddress(const std::string& value);

}  // namespace Util
