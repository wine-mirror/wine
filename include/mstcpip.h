/*
 * Copyright 2008 Hans Leidekker for CodeWeavers.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */
#ifndef __WINE_MSTCPIP_H
#define __WINE_MSTCPIP_H

#include <nldef.h>

#define _SECURE_SOCKET_TYPES_DEFINED_

struct tcp_keepalive
{
    ULONG onoff;
    ULONG keepalivetime;
    ULONG keepaliveinterval;
};

typedef struct _TCP_INITIAL_RTO_PARAMETERS
{
    USHORT Rtt;
    UCHAR MaxSynRetransmissions;
} TCP_INITIAL_RTO_PARAMETERS, *PTCP_INITIAL_RTO_PARAMETERS;

#define TCP_INITIAL_RTO_UNSPECIFIED_RTT                     ((USHORT)-1)
#define TCP_INITIAL_RTO_UNSPECIFIED_MAX_SYN_RETRANSMISSIONS ((UCHAR)-1)
#define TCP_INITIAL_RTO_DEFAULT_RTT                         0
#define TCP_INITIAL_RTO_DEFAULT_MAX_SYN_RETRANSMISSIONS     0
#define TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS              ((UCHAR)-2)

typedef enum _SOCKET_SECURITY_PROTOCOL
{
    SOCKET_SECURITY_PROTOCOL_DEFAULT,
    SOCKET_SECURITY_PROTOCOL_IPSEC,
    SOCKET_SECURITY_PROTOCOL_IPSEC2,
    SOCKET_SECURITY_PROTOCOL_INVALID
} SOCKET_SECURITY_PROTOCOL;

typedef struct _SOCKET_SECURITY_SETTINGS
{
    SOCKET_SECURITY_PROTOCOL SecurityProtocol;
    ULONG SecurityFlags;
} SOCKET_SECURITY_SETTINGS;

#ifndef USE_WS_PREFIX

#define SIO_RCVALL            _WSAIOW(IOC_VENDOR, 1)
#define SIO_RCVALL_MCAST      _WSAIOW(IOC_VENDOR, 2)
#define SIO_RCVALL_IGMPMCAST  _WSAIOW(IOC_VENDOR, 3)
#define SIO_KEEPALIVE_VALS    _WSAIOW(IOC_VENDOR, 4)
#define SIO_ABSORB_RTRALERT   _WSAIOW(IOC_VENDOR, 5)
#define SIO_UCAST_IF          _WSAIOW(IOC_VENDOR, 6)
#define SIO_LIMIT_BROADCASTS  _WSAIOW(IOC_VENDOR, 7)
#define SIO_INDEX_BIND        _WSAIOW(IOC_VENDOR, 8)
#define SIO_INDEX_MCASTIF     _WSAIOW(IOC_VENDOR, 9)
#define SIO_INDEX_ADD_MCAST   _WSAIOW(IOC_VENDOR, 10)
#define SIO_INDEX_DEL_MCAST   _WSAIOW(IOC_VENDOR, 11)
#define SIO_TCP_INITIAL_RTO   _WSAIOW(IOC_VENDOR, 17)

#define RCVALL_OFF             0
#define RCVALL_ON              1
#define RCVALL_SOCKETLEVELONLY 2

#define IN4ADDR_ANY_INIT                        { 0, 0, 0, 0 }
#define IN4ADDR_LOOPBACK_INIT                   { 127, 0, 0, 1 }
#define IN4ADDR_BROADCAST_INIT                  { 255, 255, 255, 255 }
#define IN4ADDR_ALLNODESONLINK_INIT             { 224, 0, 0, 1 }
#define IN4ADDR_ALLROUTERSONLINK_INIT           { 224, 0, 0, 2 }
#define IN4ADDR_ALLIGMPV3ROUTERSONLINK_INIT     { 224, 0, 0, 22 }
#define IN4ADDR_ALLTEREDONODESONLINK_INIT       { 224, 0, 0, 253 }
#define IN4ADDR_LINKLOCALPREFIX_INIT            { 169, 254, 0, 0 }
#define IN4ADDR_MULTICASTPREFIX_INIT            { 224, 0, 0, 0 }

#else

#define WS_SIO_RCVALL            _WSAIOW(WS_IOC_VENDOR, 1)
#define WS_SIO_RCVALL_MCAST      _WSAIOW(WS_IOC_VENDOR, 2)
#define WS_SIO_RCVALL_IGMPMCAST  _WSAIOW(WS_IOC_VENDOR, 3)
#define WS_SIO_KEEPALIVE_VALS    _WSAIOW(WS_IOC_VENDOR, 4)
#define WS_SIO_ABSORB_RTRALERT   _WSAIOW(WS_IOC_VENDOR, 5)
#define WS_SIO_UCAST_IF          _WSAIOW(WS_IOC_VENDOR, 6)
#define WS_SIO_LIMIT_BROADCASTS  _WSAIOW(WS_IOC_VENDOR, 7)
#define WS_SIO_INDEX_BIND        _WSAIOW(WS_IOC_VENDOR, 8)
#define WS_SIO_INDEX_MCASTIF     _WSAIOW(WS_IOC_VENDOR, 9)
#define WS_SIO_INDEX_ADD_MCAST   _WSAIOW(WS_IOC_VENDOR, 10)
#define WS_SIO_INDEX_DEL_MCAST   _WSAIOW(WS_IOC_VENDOR, 11)
#define WS_SIO_TCP_INITIAL_RTO   _WSAIOW(WS_IOC_VENDOR, 17)

#define WS_RCVALL_OFF             0
#define WS_RCVALL_ON              1
#define WS_RCVALL_SOCKETLEVELONLY 2

#define WS_IN4ADDR_ANY_INIT                     { 0, 0, 0, 0 }
#define WS_IN4ADDR_LOOPBACK_INIT                { 127, 0, 0, 1 }
#define WS_IN4ADDR_BROADCAST_INIT               { 255, 255, 255, 255 }
#define WS_IN4ADDR_ALLNODESONLINK_INIT          { 224, 0, 0, 1 }
#define WS_IN4ADDR_ALLROUTERSONLINK_INIT        { 224, 0, 0, 2 }
#define WS_IN4ADDR_ALLIGMPV3ROUTERSONLINK_INIT  { 224, 0, 0, 22 }
#define WS_IN4ADDR_ALLTEREDONODESONLINK_INIT    { 224, 0, 0, 253 }
#define WS_IN4ADDR_LINKLOCALPREFIX_INIT         { 169, 254, 0, 0 }
#define WS_IN4ADDR_MULTICASTPREFIX_INIT         { 224, 0, 0, 0 }

#endif /* USE_WS_PREFIX */

#endif /* __WINE_MSTCPIP_H */
