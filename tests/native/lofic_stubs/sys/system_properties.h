#pragma once

// Host-only stand-in for Android's debug properties. LoficGrab uses the default when no override is published.
#define PROP_VALUE_MAX 92
inline int __system_property_get(const char*, char*) { return 0; }
