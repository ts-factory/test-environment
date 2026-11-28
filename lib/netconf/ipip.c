/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief IP-in-IP tunnel interfaces management using netconf library
 *
 * Implementation of IP-in-IP interfaces configuration commands.
 */

#define TE_LGR_USER "Netconf IPIP"

#include "conf_ip_rule.h"
#include "logger_api.h"
#include "netconf.h"
#include "netconf_internal.h"
#include "te_str.h"
#include "te_string.h"

#include <net/if.h>
#if HAVE_DECL_IFLA_IPTUN_LOCAL
#include <linux/if_tunnel.h>
#endif
#ifdef HAVE_NETCONF_IP6TNL
#include <linux/ip6_tunnel.h>
#endif

#define NETCONF_LINK_KIND_IPIP "ipip"
#define NETCONF_LINK_KIND_SIT "sit"
#define NETCONF_LINK_KIND_IP6TNL "ip6tnl"

/** Default IPv6 hop limit used by iproute2 for ip6tnl. */
#define IP6TNL_DEFAULT_HOP_LIMIT 64

#if HAVE_DECL_IFLA_IPTUN_LOCAL
static bool
ipip_attr_string_equals(const struct rtattr *attr, const char *name)
{
    return attr != NULL && strcmp(RTA_DATA(attr), name) == 0;
}
#endif

/**
 * Check whether a link is a fixed-payload IP-in-IP tunnel to list.
 *
 * @param linkgen   The general link attributes array.
 *
 * @return @c true if the link should be listed.
 */
static bool
ipip_link_is_ipip(struct rtattr **linkgen)
{
#if HAVE_DECL_IFLA_IPTUN_LOCAL
    struct rtattr *li[IFLA_INFO_MAX + 1];
    struct rtattr *tun[IFLA_IPTUN_MAX + 1];
    const struct rtattr *kind;
    bool inner_ipv4;
    bool inner_ipv6;
    uint8_t proto;

    netconf_parse_rtattr_nested(linkgen[IFLA_LINKINFO], li, IFLA_INFO_MAX);
    kind = li[IFLA_INFO_KIND];

    inner_ipv4 = ipip_attr_string_equals(kind, NETCONF_LINK_KIND_IPIP);
    inner_ipv6 = ipip_attr_string_equals(kind, NETCONF_LINK_KIND_SIT);

#ifdef HAVE_NETCONF_IP6TNL
    if (ipip_attr_string_equals(kind, NETCONF_LINK_KIND_IP6TNL))
    {
        inner_ipv4 = true;
        inner_ipv6 = true;
    }
#endif

    if (!inner_ipv4 && !inner_ipv6)
        return false;

    if (li[IFLA_INFO_DATA] == NULL)
        return false;

    netconf_parse_rtattr_nested(li[IFLA_INFO_DATA], tun, IFLA_IPTUN_MAX);

    if (tun[IFLA_IPTUN_PROTO] == NULL)
        return false;

    if (RTA_PAYLOAD(tun[IFLA_IPTUN_PROTO]) != sizeof(proto))
        return false;

    memcpy(&proto, RTA_DATA(tun[IFLA_IPTUN_PROTO]), sizeof(proto));

    return (inner_ipv4 && proto == IPPROTO_IPIP) ||
           (inner_ipv6 && proto == IPPROTO_IPV6);
#else
    UNUSED(linkgen);
    return false;
#endif
}

static int
ipip_list_cb(struct nlmsghdr *h, netconf_list *list, void *cookie)
{
    struct rtattr *linkgen[IFLA_MAX + 1];
    char *ifname;

    UNUSED(cookie);

    netconf_parse_link(h, linkgen, IFLA_MAX);
    if (linkgen[IFLA_LINKINFO] == NULL || linkgen[IFLA_IFNAME] == NULL)
        return 0;

    if (!ipip_link_is_ipip(linkgen))
        return 0;

    ifname = netconf_dup_rta(linkgen[IFLA_IFNAME]);
    if (ifname == NULL)
        return -1;

    if (netconf_list_extend(list, NETCONF_NODE_IPIP) != 0)
    {
        free(ifname);
        return -1;
    }

    list->tail->data.ipip.ifname = ifname;

    return 0;
}

/* See description in netconf_internal.h. */
void
netconf_ipip_node_free(netconf_node *node)
{
    NETCONF_ASSERT(node != NULL);

    free(node->data.ipip.ifname);
    free(node->data.ipip.dev);
    free(node);
}

/* See description in netconf.h. */
te_errno
netconf_ipip_add(netconf_handle nh, const netconf_ipip *ipip)
{
#if HAVE_DECL_IFLA_IPTUN_LOCAL
    char req[NETCONF_MAX_REQ_LEN];
    uint32_t index = 0;
    struct nlmsghdr *h;
    struct rtattr *linkinfo;
    struct rtattr *data;
    const char *kind;
    const void *local;
    const void *remote;
    size_t addr_len;

    if (nh == NULL || ipip == NULL)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (te_str_is_null_or_empty(ipip->ifname))
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (strlen(ipip->ifname) >= IFNAMSIZ)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (ipip->outer_ipv6)
    {
#ifdef HAVE_NETCONF_IP6TNL
        kind = NETCONF_LINK_KIND_IP6TNL;
        local = &ipip->local6;
        remote = &ipip->remote6;
        addr_len = sizeof(ipip->local6);
#else
        return TE_RC(TE_TA_UNIX, TE_EOPNOTSUPP);
#endif
    }
    else
    {
        kind = ipip->inner_ipv6 ? NETCONF_LINK_KIND_SIT :
                                  NETCONF_LINK_KIND_IPIP;
        local = &ipip->local;
        remote = &ipip->remote;
        addr_len = sizeof(ipip->local);
    }

    if (!te_str_is_null_or_empty(ipip->dev))
    {
        if (strlen(ipip->dev) >= IFNAMSIZ)
            return TE_RC(TE_TA_UNIX, TE_EINVAL);

        IFNAME_TO_INDEX(ipip->dev, index);
    }

    memset(req, 0, sizeof(req));
    netconf_init_nlmsghdr(req, nh, RTM_NEWLINK,
                          NLM_F_REQUEST | NLM_F_ACK |
                          NLM_F_CREATE | NLM_F_EXCL,
                          &h);

    netconf_append_rta(h, ipip->ifname, strlen(ipip->ifname) + 1,
                       IFLA_IFNAME);
    netconf_append_rta_nested(h, IFLA_LINKINFO, &linkinfo);
    netconf_append_rta(h, kind, strlen(kind) + 1, IFLA_INFO_KIND);
    netconf_append_rta_nested(h, IFLA_INFO_DATA, &data);
    netconf_append_rta(h, local, addr_len, IFLA_IPTUN_LOCAL);
    netconf_append_rta(h, remote, addr_len, IFLA_IPTUN_REMOTE);

    if (index != 0)
        netconf_append_rta(h, &index, sizeof(index), IFLA_IPTUN_LINK);

    if (ipip->outer_ipv6 || ipip->inner_ipv6)
    {
        const uint8_t proto = ipip->inner_ipv6 ? IPPROTO_IPV6 : IPPROTO_IPIP;

        netconf_append_rta(h, &proto, sizeof(proto), IFLA_IPTUN_PROTO);
    }

    if (!ipip->outer_ipv6)
    {
        /* Inherit the inner TTL and enable outer path MTU discovery. */
        const uint8_t ttl = 0;
        const uint8_t pmtudisc = 1;

        netconf_append_rta(h, &ttl, sizeof(ttl), IFLA_IPTUN_TTL);
        netconf_append_rta(h, &pmtudisc, sizeof(pmtudisc),
                           IFLA_IPTUN_PMTUDISC);
    }
#ifdef HAVE_NETCONF_IP6TNL
    else
    {
        const uint8_t hop_limit = IP6TNL_DEFAULT_HOP_LIMIT;
        /*
         * Avoid inserting a destination option that can
         * interfere with offload.
         */
        const uint32_t flags = IP6_TNL_F_IGN_ENCAP_LIMIT;

        netconf_append_rta(h, &hop_limit, sizeof(hop_limit), IFLA_IPTUN_TTL);
        netconf_append_rta(h, &flags, sizeof(flags), IFLA_IPTUN_FLAGS);
    }
#endif
    netconf_append_rta_nested_end(h, data);
    netconf_append_rta_nested_end(h, linkinfo);

    if (netconf_talk(nh, req, sizeof(req), NULL, NULL, NULL) != 0)
        return TE_OS_RC(TE_TA_UNIX, errno);

    return 0;
#else
    UNUSED(nh);
    UNUSED(ipip);

    return TE_RC(TE_TA_UNIX, TE_EOPNOTSUPP);
#endif
}

/* See description in netconf.h. */
te_errno
netconf_ipip_del(netconf_handle nh, const char *ifname)
{
    char req[NETCONF_MAX_REQ_LEN];
    struct nlmsghdr *h;

    if (nh == NULL)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (te_str_is_null_or_empty(ifname))
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (strlen(ifname) >= IFNAMSIZ)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    memset(req, 0, sizeof(req));

    netconf_init_nlmsghdr(req, nh, RTM_DELLINK,
                          NLM_F_REQUEST | NLM_F_ACK, &h);
    netconf_append_rta(h, ifname, strlen(ifname) + 1, IFLA_IFNAME);

    if (netconf_talk(nh, req, sizeof(req), NULL, NULL, NULL) != 0)
        return TE_OS_RC(TE_TA_UNIX, errno);

    return 0;
}

/* See description in netconf.h. */
te_errno
netconf_ipip_list(netconf_handle nh, netconf_ipip_list_filter_func filter_cb,
                  void *filter_opaque, char **list)
{
    netconf_list *nlist;
    netconf_node *node;
    te_string names = TE_STRING_INIT;
    const char *ifname;

    if (nh == NULL || list == NULL)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    *list = NULL;
    nlist = netconf_dump_request(nh, RTM_GETLINK, AF_UNSPEC,
                                 ipip_list_cb, NULL);
    if (nlist == NULL)
    {
        te_errno rc = TE_OS_RC(TE_TA_UNIX, errno);

        ERROR("Failed to get IP-in-IP interfaces list: %r", rc);
        return rc;
    }

    for (node = nlist->head; node != NULL; node = node->next)
    {
        ifname = node->data.ipip.ifname;
        if (filter_cb == NULL || filter_cb(ifname, filter_opaque))
            te_string_append(&names, "%s ", ifname);
    }

    netconf_list_free(nlist);
    *list = names.ptr;

    return 0;
}
