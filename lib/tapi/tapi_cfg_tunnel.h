/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2024 OKTET Labs Ltd. All rights reserved. */
/** @file
 * @brief Test API to configure tunnel.
 *
 * @defgroup tapi_conf_tunnel Tunnels
 * @ingroup tapi_conf_serv
 * @{
 *
 * Definition of TAPI to configure tunnel.
 */

#ifndef __TE_TAPI_CFG_TUNNEL_H__
#define __TE_TAPI_CFG_TUNNEL_H__

#if HAVE_SYS_SOCKET_H
#include <sys/socket.h>
#endif

#include "te_defs.h"
#include "te_errno.h"
#include "te_stdint.h"

#ifdef __cplusplus
extern "C" {
#endif

/** List of supported tunnels. */
typedef enum tapi_cfg_tunnel_type {
    TAPI_CFG_TUNNEL_TYPE_VXLAN,
    TAPI_CFG_TUNNEL_TYPE_IPIP,
} tapi_cfg_tunnel_type;

/** VxLAN tunnel configuration. */
typedef struct tapi_cfg_tunnel_vxlan {
    /** Source IP address (cannot be @c NULL). */
    struct sockaddr *local;
    /** Unicast or multicast destination IP address (cannot be @c NULL). */
    struct sockaddr *remote;
    /** Physical interface (cannot be @c NULL or empty). */
    char *if_name;
    /** Virtual Network Identifier. */
    int32_t vni;
    /** UDP destination port (@c 4789 by default). */
    uint16_t port;
} tapi_cfg_tunnel_vxlan;

/**
 * IP-in-IP tunnel configuration. IPv4 outer tunnels use Linux ipip or SIT;
 * IPv6 outer tunnels use ip6tnl with the encapsulation limit option disabled.
 *
 * At least one endpoint must be specified to enable the tunnel. If both
 * are specified, they must use the same address family. An @c AF_UNSPEC
 * endpoint is a wildcard in the peer's family.
 */
typedef struct tapi_cfg_tunnel_ipip {
    /** Local outer address (cannot be @c NULL). */
    struct sockaddr *local;
    /** Remote outer address (cannot be @c NULL). */
    struct sockaddr *remote;
    /**
     * Underlying interface name, or @c NULL to let routing select it.
     * An empty name (@c "") is invalid.
     */
    char *if_name;
    /** Use IPv6 instead of IPv4 for the inner packets. */
    bool inner_ipv6;
} tapi_cfg_tunnel_ipip;

/** Tunnel configuration. */
typedef struct tapi_cfg_tunnel {
    /** Tunnel name (cannot be @c NULL). */
    char *tunnel_name;
    /** Tunnel type (@sa tapi_cfg_tunnel_type). */
    enum tapi_cfg_tunnel_type type;
    /** Tunnel status (if @c 1 created or @c 0). */
    bool status;
    /** Tunnel specific information. */
    union {
        tapi_cfg_tunnel_vxlan vxlan;
        tapi_cfg_tunnel_ipip ipip;
    };
} tapi_cfg_tunnel;

/**
 * Add tunnel interface.
 *
 * @param ta            Test Agent.
 * @param conf          Tunnel configuration.
 *
 * @return Status code
 */
extern te_errno tapi_cfg_tunnel_add(const char *ta,
                                    const tapi_cfg_tunnel *conf);

/**
 * Enable tunnel.
 *
 * @param ta            Test Agent.
 * @param conf          Tunnel configuration.
 *
 * @return Status code
 *
 * @note This does not set the administrative interface state to UP.
 */
extern te_errno tapi_cfg_tunnel_enable(const char *ta,
                                       const tapi_cfg_tunnel *conf);

/**
 * Disable tunnel.
 *
 * @param ta            Test Agent.
 * @param conf          Tunnel configuration.
 *
 * @return Status code
 *
 * @note The tunnel configuration is preserved.
 */
extern te_errno tapi_cfg_tunnel_disable(const char *ta,
                                        const tapi_cfg_tunnel *conf);

/**
 * Delete tunnel.
 *
 * @param ta            Test Agent.
 * @param tunnel_name   Tunnel name.
 *
 * @return Status code
 */
extern te_errno tapi_cfg_tunnel_del(const char *ta, const char *tunnel_name);

/**
 * Get tunnel configuration information.
 *
 * @param ta            Test Agent.
 * @param tunnel_name   Tunnel name.
 * @param conf          Pointer of tunnel configuration to store.
 *
 * @return Status code
 *
 * @note On success, release the returned configuration with
 *       tapi_cfg_tunnel_free().
 */
extern te_errno tapi_cfg_tunnel_get(const char *ta,
                                    const char *tunnel_name,
                                    tapi_cfg_tunnel *conf);

/**
 * Release the fields allocated by tapi_cfg_tunnel_get() and reset the
 * configuration to zero. The structure itself is not freed.
 *
 * @param conf  Configuration from a successful tapi_cfg_tunnel_get(),
 *              a zero-initialized configuration, or @c NULL.
 *
 * @note Do not pass configurations with borrowed fields, such as input to
 *       tapi_cfg_tunnel_add().
 */
extern void tapi_cfg_tunnel_free(tapi_cfg_tunnel *conf);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* !__TE_TAPI_CFG_TUNNEL_H__ */

/**@} <!-- END tapi_conf_tunnel --> */
