#ifndef ORBIT_TEST_SHIM_SOCKET_H
#define ORBIT_TEST_SHIM_SOCKET_H

#ifdef _WIN32
typedef unsigned int socklen_t;
#else
#include_next <sys/socket.h>
#endif

#endif
