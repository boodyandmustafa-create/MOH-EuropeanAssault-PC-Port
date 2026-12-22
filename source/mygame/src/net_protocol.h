#pragma once

/* Keep browser probes and menu handshakes on the same revision as gameplay. */
#define LAN_VERSION 14
#define LAN_PREFIX "MOHEA14"
#ifdef LAN_TEST_LOOPBACK
#ifndef LAN_PORT
#define LAN_PORT 37960
#endif
#define LAN_BIND INADDR_LOOPBACK
#else
#define LAN_PORT 27960
#define LAN_BIND INADDR_ANY
#endif
#define LAN_DISCOVERY_PORT (LAN_PORT+1)
