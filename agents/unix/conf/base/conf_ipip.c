/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief IP-in-IP tunnel interface configuration support
 */

#define TE_LGR_USER "Unix Conf IPIP"

#include "te_config.h"
#if HAVE_CONFIG_H
#include "config.h"
#endif

#include "te_errno.h"
#include "logger_api.h"

#ifdef USE_LIBNETCONF

#include <arpa/inet.h>
#include <net/if.h>

#include "conf_netconf.h"
#include "rcf_pch.h"
#include "te_alloc.h"
#include "te_str.h"
#include "te_string.h"
#include "unix_internal.h"

/** Pending configuration and state of an interface created by this agent. */
typedef struct ipip_entry {
    /** Link in the list of tunnel configurations. */
    SLIST_ENTRY(ipip_entry) links;
    /** Parameters to pass to netconf when creating the tunnel. */
    netconf_ipip conf;
    /** Local outer address family, or @c AF_UNSPEC if unset. */
    sa_family_t local_family;
    /** Remote outer address family, or @c AF_UNSPEC if unset. */
    sa_family_t remote_family;
    /** Whether the tunnel should exist in the kernel after commit. */
    bool enabled;
    /** Whether the agent has created the tunnel interface in the kernel. */
    bool added;
    /** Whether the initial ADD has yet to be committed. */
    bool pending_add;
    /** Whether to remove this configuration entry at commit. */
    bool to_be_deleted;
} ipip_entry;

static SLIST_HEAD(, ipip_entry) ipip_tunnels =
    SLIST_HEAD_INITIALIZER(ipip_tunnels);

static ipip_entry *
ipip_find(const char *ifname)
{
    ipip_entry *entry;

    SLIST_FOREACH(entry, &ipip_tunnels, links)
    {
        if (strcmp(entry->conf.ifname, ifname) == 0)
            return entry;
    }

    return NULL;
}

static bool
ipip_entry_valid(const ipip_entry *entry)
{
    return entry != NULL && !entry->to_be_deleted;
}

static void
ipip_entry_remove(ipip_entry *entry)
{
    SLIST_REMOVE(&ipip_tunnels, entry, ipip_entry, links);
    free(entry->conf.ifname);
    free(entry->conf.dev);
    free(entry);
}

static te_errno
ipip_commit_error(ipip_entry *entry, te_errno rc)
{
    if (entry->pending_add)
    {
        ipip_entry_remove(entry);
    }
    else
    {
        entry->enabled = entry->added;
        entry->to_be_deleted = false;
    }

    return rc;
}

static te_errno
ipip_commit(unsigned int gid, const cfg_oid *oid)
{
    const char *ifname = CFG_OID_GET_INST_NAME(oid, oid->len - 1);
    ipip_entry *entry = ipip_find(ifname);
    te_errno rc;

    UNUSED(gid);

    if (entry == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    if (entry->enabled && entry->conf.dev != NULL &&
        !rcf_pch_rsrc_accessible("/agent:%s/interface:%s", ta_name,
                                entry->conf.dev))
    {
        return ipip_commit_error(entry, TE_RC(TE_TA_UNIX, TE_EINVAL));
    }

    if (entry->added && !entry->enabled)
    {
        /* The names of managed tunnels must not change outside this node. */
        rc = netconf_ipip_del(nh, ifname);
        if (rc != 0 &&
            TE_RC_GET_ERROR(rc) != TE_ENODEV &&
            TE_RC_GET_ERROR(rc) != TE_ENOENT)
        {
            ERROR("Failed to delete IPIP interface %s: %r", ifname, rc);
            return ipip_commit_error(entry, rc);
        }

        entry->added = false;
    }

    if (entry->enabled && !entry->added)
    {
        /* An unbound wildcard tunnel can collide with tunl0 or sit0. */
        if (entry->local_family == AF_UNSPEC &&
            entry->remote_family == AF_UNSPEC)
        {
            ERROR("IPIP interface %s requires at least one outer endpoint",
                  ifname);
            return ipip_commit_error(entry, TE_RC(TE_TA_UNIX, TE_EINVAL));
        }

        if (entry->local_family != AF_UNSPEC &&
            entry->remote_family != AF_UNSPEC &&
            entry->local_family != entry->remote_family)
        {
            ERROR("IPIP interface %s has mismatched outer address families",
                  ifname);

            return ipip_commit_error(entry, TE_RC(TE_TA_UNIX, TE_EINVAL));
        }

        entry->conf.outer_ipv6 = entry->local_family == AF_INET6 ||
                                 entry->remote_family == AF_INET6;
        rc = netconf_ipip_add(nh, &entry->conf);
        if (rc != 0)
        {
            ERROR("Failed to create IPIP interface %s: %r", ifname, rc);
            return ipip_commit_error(entry, rc);
        }

        entry->added = true;
    }

    if (entry->to_be_deleted)
        ipip_entry_remove(entry);
    else
        entry->pending_add = false;

    return 0;
}

static te_errno
ipip_add(unsigned int gid, const char *oid, const char *value,
         const char *tunnel, const char *ifname)
{
    ipip_entry *entry;
    unsigned int enabled;
    te_errno rc;

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (te_str_is_null_or_empty(ifname))
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (strlen(ifname) >= IFNAMSIZ)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (ipip_find(ifname) != NULL)
        return TE_RC(TE_TA_UNIX, TE_EEXIST);

    if (!rcf_pch_rsrc_accessible("/agent:%s/interface:%s", ta_name, ifname))
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    rc = te_strtoui(value, 0, &enabled);
    if (rc != 0)
        return rc;

    if (enabled > 1)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    entry = TE_ALLOC(sizeof(*entry));
    entry->conf.ifname = TE_STRDUP(ifname);
    entry->enabled = enabled;
    entry->pending_add = true;

    SLIST_INSERT_HEAD(&ipip_tunnels, entry, links);

    return 0;
}

static te_errno
ipip_del(unsigned int gid, const char *oid, const char *tunnel,
         const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    entry->enabled = false;
    entry->to_be_deleted = true;

    return 0;
}

static te_errno
ipip_list(unsigned int gid, const char *oid, const char *sub_id, char **list)
{
    te_string names = TE_STRING_INIT;
    ipip_entry *entry;

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(sub_id);

    SLIST_FOREACH(entry, &ipip_tunnels, links)
    {
        if (ipip_entry_valid(entry) &&
            rcf_pch_rsrc_accessible("/agent:%s/interface:%s", ta_name,
                                    entry->conf.ifname))
        {
            te_string_append(&names, "%s ", entry->conf.ifname);
        }
    }

    *list = names.ptr;

    return 0;
}

static te_errno
ipip_get(unsigned int gid, const char *oid, char *value,
         const char *tunnel, const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    return te_snprintf(value, RCF_MAX_VAL, "%u",
                       (unsigned int)entry->enabled);
}

static te_errno
ipip_set(unsigned int gid, const char *oid, const char *value,
         const char *tunnel, const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);
    unsigned int enabled;
    te_errno rc;

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    rc = te_strtoui(value, 0, &enabled);
    if (rc != 0)
        return rc;

    if (enabled > 1)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    entry->enabled = enabled;

    return 0;
}

static te_errno
ipip_addr_get(const char *ifname, bool local, char *value)
{
    const ipip_entry *entry = ipip_find(ifname);
    sa_family_t family;
    const void *addr;

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    family = local ? entry->local_family : entry->remote_family;
    if (family == AF_UNSPEC)
    {
        value[0] = '\0';
        return 0;
    }

    if (family == AF_INET6)
        addr = local ? &entry->conf.local6 : &entry->conf.remote6;
    else
        addr = local ? &entry->conf.local : &entry->conf.remote;

    if (inet_ntop(family, addr, value, RCF_MAX_VAL) == NULL)
        return TE_OS_RC(TE_TA_UNIX, errno);

    return 0;
}

static te_errno
ipip_addr_set(const char *ifname, bool local, const char *value)
{
    ipip_entry *entry = ipip_find(ifname);
    struct in_addr addr4 = {0};
    struct in6_addr addr6 = IN6ADDR_ANY_INIT;
    struct in_addr *target4;
    struct in6_addr *target6;
    sa_family_t family;
    sa_family_t *target_family;

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    if (value[0] == '\0')
        family = AF_UNSPEC;
    else if (inet_pton(AF_INET, value, &addr4) == 1)
        family = AF_INET;
    else if (inet_pton(AF_INET6, value, &addr6) == 1)
        family = AF_INET6;
    else
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    target4 = local ? &entry->conf.local : &entry->conf.remote;
    target6 = local ? &entry->conf.local6 : &entry->conf.remote6;
    target_family = local ? &entry->local_family : &entry->remote_family;

    if (*target_family == family && target4->s_addr == addr4.s_addr &&
        memcmp(target6, &addr6, sizeof(addr6)) == 0)
    {
        return 0;
    }

    if (entry->added)
        return TE_RC(TE_TA_UNIX, TE_EBUSY);

    /* Endpoints are staged independently so both can change family. */
    *target_family = family;
    *target4 = addr4;
    *target6 = addr6;

    return 0;
}

static te_errno
ipip_local_get(unsigned int gid, const char *oid, char *value,
               const char *tunnel, const char *ifname)
{
    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    return ipip_addr_get(ifname, true, value);
}

static te_errno
ipip_local_set(unsigned int gid, const char *oid, const char *value,
               const char *tunnel, const char *ifname)
{
    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    return ipip_addr_set(ifname, true, value);
}

static te_errno
ipip_remote_get(unsigned int gid, const char *oid, char *value,
                const char *tunnel, const char *ifname)
{
    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    return ipip_addr_get(ifname, false, value);
}

static te_errno
ipip_remote_set(unsigned int gid, const char *oid, const char *value,
                const char *tunnel, const char *ifname)
{
    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    return ipip_addr_set(ifname, false, value);
}

static te_errno
ipip_dev_get(unsigned int gid, const char *oid, char *value,
             const char *tunnel, const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    if (entry->conf.dev == NULL)
    {
        value[0] = '\0';
        return 0;
    }

    return te_snprintf(value, RCF_MAX_VAL, "/agent:%s/interface:%s",
                       ta_name, entry->conf.dev);
}

static const char *
ipip_dev_name(const cfg_oid *dev_oid, const char *ifname)
{
    const cfg_inst_subid *ids;
    const char *name;

    if (!dev_oid->inst || dev_oid->len != 3)
        return NULL;

    ids = (const cfg_inst_subid *)dev_oid->ids;
    if (strcmp(ids[1].subid, "agent") != 0 ||
        strcmp(ids[1].name, ta_name) != 0 ||
        strcmp(ids[2].subid, "interface") != 0)
    {
        return NULL;
    }

    name = ids[2].name;
    if (name[0] == '\0' || strlen(name) >= IFNAMSIZ ||
        strcmp(name, ifname) == 0)
    {
        return NULL;
    }

    return name;
}

static te_errno
ipip_dev_set(unsigned int gid, const char *oid, const char *value,
             const char *tunnel, const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);
    char *dev = NULL;

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    if (value[0] != '\0')
    {
        cfg_oid *dev_oid = cfg_convert_oid_str(value);
        const char *name;

        if (dev_oid == NULL)
            return TE_RC(TE_TA_UNIX, TE_EINVAL);

        name = ipip_dev_name(dev_oid, ifname);

        if (name != NULL && rcf_pch_rsrc_accessible("%s", value))
            dev = TE_STRDUP(name);

        cfg_free_oid(dev_oid);

        if (dev == NULL)
            return TE_RC(TE_TA_UNIX, TE_EINVAL);
    }

    if ((entry->conf.dev == NULL && dev == NULL) ||
        (entry->conf.dev != NULL && dev != NULL &&
         strcmp(entry->conf.dev, dev) == 0))
    {
        free(dev);
        return 0;
    }

    if (entry->added)
    {
        free(dev);
        return TE_RC(TE_TA_UNIX, TE_EBUSY);
    }

    free(entry->conf.dev);
    entry->conf.dev = dev;

    return 0;
}

static te_errno
ipip_inner_ipv6_get(unsigned int gid, const char *oid, char *value,
                    const char *tunnel, const char *ifname)
{
    const ipip_entry *entry = ipip_find(ifname);

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    return te_snprintf(value, RCF_MAX_VAL, "%d", entry->conf.inner_ipv6);
}

static te_errno
ipip_inner_ipv6_set(unsigned int gid, const char *oid, const char *value,
                    const char *tunnel, const char *ifname)
{
    ipip_entry *entry = ipip_find(ifname);
    unsigned int inner_ipv6;
    te_errno rc;

    UNUSED(gid);
    UNUSED(oid);
    UNUSED(tunnel);

    if (!ipip_entry_valid(entry))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    rc = te_strtoui(value, 0, &inner_ipv6);
    if (rc != 0)
        return rc;

    if (inner_ipv6 > 1)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    if (entry->added && entry->conf.inner_ipv6 != (inner_ipv6 != 0))
        return TE_RC(TE_TA_UNIX, TE_EBUSY);

    entry->conf.inner_ipv6 = (inner_ipv6 != 0);

    return 0;
}

RCF_PCH_CFG_NODE_RW(node_ipip_local, "local", NULL, NULL,
                    ipip_local_get, ipip_local_set);
RCF_PCH_CFG_NODE_RW(node_ipip_remote, "remote", NULL, &node_ipip_local,
                    ipip_remote_get, ipip_remote_set);
RCF_PCH_CFG_NODE_RW(node_ipip_dev, "dev", NULL, &node_ipip_remote,
                    ipip_dev_get, ipip_dev_set);
RCF_PCH_CFG_NODE_RW(node_ipip_inner_ipv6, "inner_ipv6", NULL, &node_ipip_dev,
                    ipip_inner_ipv6_get, ipip_inner_ipv6_set);
RCF_PCH_CFG_NODE_RW_COLLECTION(node_ipip, "ipip", &node_ipip_inner_ipv6, NULL,
                               ipip_get, ipip_set, ipip_add, ipip_del,
                               ipip_list, ipip_commit);

#endif /* USE_LIBNETCONF */

te_errno
ta_unix_conf_ipip_init(void)
{
#ifdef USE_LIBNETCONF
    return rcf_pch_add_node("/agent/tunnel", &node_ipip);
#else
    INFO("IPIP interfaces configuration is not supported");
    return 0;
#endif
}
