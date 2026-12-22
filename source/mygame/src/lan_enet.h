#pragma once
#include <winsock2.h>
/* Only the frame thread (or server main thread) services the transport.
 * ENet link IDs are opaque, never passed to Winsock. */
#define LAN_LINKS 8
static inline int lan_is_enet(SOCKET s) {
    return s!=INVALID_SOCKET && s>=INVALID_SOCKET-LAN_LINKS;
}
int lan_enet_init(void);
SOCKET lan_listen(unsigned short port, const char *name, int seats, int locked, DWORD instance);
void lan_service(int occupied, int admit);
SOCKET lan_accept(void);
int lan_pending(SOCKET s);
void lan_stop(void);
SOCKET lan_dial(const struct sockaddr_in *endpoint);
int lan_connected(SOCKET s,DWORD timeout);
int lan_endpoint(SOCKET s,struct sockaddr_in *endpoint);
void lan_close(SOCKET s);
int lan_write_frame(SOCKET s,const void *data,int size);
int lan_write(SOCKET s,const void *data,int size);
int lan_read(SOCKET s,void *data,int size,DWORD wait);
DWORD lan_rtt(SOCKET s,DWORD fallback);
void lan_timeout(SOCKET s,DWORD ms);
