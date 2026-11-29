/*
 * Forced include for ENet on the PS Vita (AirVita): VitaSDK's newlib has
 * struct in6_addr but no in6addr_any. An all-zero address is the IPv6
 * wildcard, so a zero-initialised constant does the job.
 */
#pragma once

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>

#ifdef __vita__
static const struct in6_addr airvita_in6addr_any;
#define in6addr_any airvita_in6addr_any
#endif
