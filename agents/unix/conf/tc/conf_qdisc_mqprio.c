/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control mqprio qdisc support
 *
 * mqprio configuration of the root qdisc. Every leaf only changes the
 * pending state of the qdisc instance; the request is checked, built and
 * sent by the commit of the instance (see conf_qdisc.c), so the order of
 * the leaves in a group does not matter.
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"
#include "te_defs.h"
#include "te_enum.h"
#include "te_str.h"
#include "te_string.h"
#include "logger_api.h"
#include "rcf_pch_tree.h"

#include "conf_qdisc.h"
#include "conf_qdisc_mqprio.h"
#include "conf_tc_nl.h"

#include <linux/pkt_sched.h>
#include <netlink/attr.h>
#include <netlink/route/tc.h>
#ifdef HAVE_NETLINK_ROUTE_QDISC_MQPRIO_H
#include <netlink/route/qdisc/mqprio.h>
#endif

/**
 * mqprio leaves. mqprio_field_index() relies on the order: the leaves
 * before @c MQPRIO_MAP are not indexed, @c MQPRIO_MAP is indexed by
 * priority and the following ones by TC.
 */
typedef enum mqprio_field {
    /** @c hw: hardware offload */
    MQPRIO_HW,
    /** @c mode: mqprio mode */
    MQPRIO_MODE,
    /** @c shaper: mqprio shaper */
    MQPRIO_SHAPER,
    /** @c num_tc: number of TCs */
    MQPRIO_NUM_TC,
    /** @c send_min_rate: minimum rates are sent */
    MQPRIO_SEND_MIN_RATE,
    /** @c send_max_rate: maximum rates are sent */
    MQPRIO_SEND_MAX_RATE,
    /** @c map: TC of a priority */
    MQPRIO_MAP,
    /** @c tc/count: number of Tx queues of a TC */
    MQPRIO_TC_COUNT,
    /** @c tc/offset: first Tx queue of a TC */
    MQPRIO_TC_OFFSET,
    /** @c tc/min_rate: minimum rate of a TC, bytes/s */
    MQPRIO_TC_MIN_RATE,
    /** @c tc/max_rate: maximum rate of a TC, bytes/s */
    MQPRIO_TC_MAX_RATE,
} mqprio_field;

/* See the description in conf_qdisc_mqprio.h */
const te_enum_map conf_qdisc_mqprio_mode_map[] = {
    { .name = "", .value = CONF_MQPRIO_MODE_NONE },
    { .name = "dcb", .value = CONF_MQPRIO_MODE_DCB },
    { .name = "channel", .value = CONF_MQPRIO_MODE_CHANNEL },
    TE_ENUM_MAP_END
};

/* See the description in conf_qdisc_mqprio.h */
const te_enum_map conf_qdisc_mqprio_shaper_map[] = {
    { .name = "", .value = CONF_MQPRIO_SHAPER_NONE },
    { .name = "dcb", .value = CONF_MQPRIO_SHAPER_DCB },
    { .name = "bw_rlimit", .value = CONF_MQPRIO_SHAPER_BW_RLIMIT },
    TE_ENUM_MAP_END
};

/** mqprio configuration of a qdisc of another kind */
static const conf_mqprio mqprio_none;

/*
 * Mode, shaper and rates appeared in Linux 4.15 headers, with
 * TCA_MQPRIO_MAX_RATE64. An agent built with older ones reads them as not
 * sent, and refuses mode and shaper (rates need the bw_rlimit shaper).
 */
#ifdef HAVE_TCA_MQPRIO_MAX_RATE64
/**
 * Get the rates of the TCs from a rate nest of a dump.
 *
 * @param[in]  nest   @c TCA_MQPRIO_MIN_RATE64 or @c TCA_MQPRIO_MAX_RATE64
 *                    nest, or @c NULL.
 * @param[in]  type   Type of the nest and of its items.
 * @param[out] rates  Rates of the TCs, in the order of the items.
 *
 * @return @c true if the rates are reported.
 */
static bool
mqprio_rates_read(const struct nlattr *nest, int type, uint64_t *rates)
{
    struct nlattr *a;
    unsigned int i = 0;
    int rem;

    if (nest == NULL)
        return false;

    nla_for_each_nested(a, nest, rem)
    {
        if (i >= CONF_MQPRIO_MAX_TC)
            break;
        if (nla_type(a) != type || nla_len(a) < (int)sizeof(uint64_t))
            continue;
        rates[i++] = nla_get_u64(a);
    }

    return true;
}

/**
 * Get a 16-bit attribute of a dump.
 *
 * @param[in]  attr  Attribute, or @c NULL.
 * @param[out] val   Its value.
 *
 * @return @c true if the attribute is reported.
 */
static bool
mqprio_u16_read(const struct nlattr *attr, uint16_t *val)
{
    if (attr == NULL || nla_len(attr) < (int)sizeof(uint16_t))
        return false;

    *val = nla_get_u16(attr);
    return true;
}

/**
 * Get the mode, the shaper and the rates of a dumped mqprio from the
 * attributes that follow struct tc_mqprio_qopt in its options.
 *
 * @param[in]     options  Raw @c TCA_OPTIONS, at least struct tc_mqprio_qopt
 *                         long.
 * @param[in,out] m        Configuration to fill in.
 */
static void
mqprio_attrs_read(const struct nlattr *options, conf_mqprio *m)
{
    struct nlattr *tb[TCA_MQPRIO_MAX + 1];
    int qopt_len = NLA_ALIGN(sizeof(struct tc_mqprio_qopt));
    uint16_t val;
    int len;

    len = nla_len(options) - qopt_len;
    if (len <= 0)
        return;

    if (nla_parse(tb, TCA_MQPRIO_MAX,
                  (struct nlattr *)((uint8_t *)nla_data(options) + qopt_len),
                  len, NULL) < 0)
    {
        WARN("Cannot parse the attributes of a dumped mqprio qdisc");
        return;
    }

    if (mqprio_u16_read(tb[TCA_MQPRIO_MODE], &val))
    {
        switch (val)
        {
            case TC_MQPRIO_MODE_DCB:
                m->mode = CONF_MQPRIO_MODE_DCB;
                break;

            case TC_MQPRIO_MODE_CHANNEL:
                m->mode = CONF_MQPRIO_MODE_CHANNEL;
                break;

            default:
                WARN("A dumped mqprio qdisc has unknown mode %u", val);
                break;
        }
    }

    if (mqprio_u16_read(tb[TCA_MQPRIO_SHAPER], &val))
    {
        switch (val)
        {
            case TC_MQPRIO_SHAPER_DCB:
                m->shaper = CONF_MQPRIO_SHAPER_DCB;
                break;

            case TC_MQPRIO_SHAPER_BW_RATE:
                m->shaper = CONF_MQPRIO_SHAPER_BW_RLIMIT;
                break;

            default:
                WARN("A dumped mqprio qdisc has unknown shaper %u", val);
                break;
        }
    }

    m->send_min_rate = mqprio_rates_read(tb[TCA_MQPRIO_MIN_RATE64],
                                         TCA_MQPRIO_MIN_RATE64, m->min_rate);
    m->send_max_rate = mqprio_rates_read(tb[TCA_MQPRIO_MAX_RATE64],
                                         TCA_MQPRIO_MAX_RATE64, m->max_rate);
}
#else
static void
mqprio_attrs_read(const struct nlattr *options, conf_mqprio *m)
{
    UNUSED(options);
    UNUSED(m);
}
#endif /* HAVE_TCA_MQPRIO_MAX_RATE64 */

/* See the description in conf_qdisc_mqprio.h */
void
conf_qdisc_mqprio_read(const struct nlattr *options, conf_mqprio *m)
{
    const struct tc_mqprio_qopt *qopt;

    TE_COMPILE_TIME_ASSERT(sizeof(m->map) == sizeof(qopt->prio_tc_map));
    TE_COMPILE_TIME_ASSERT(sizeof(m->count) == sizeof(qopt->count));
    TE_COMPILE_TIME_ASSERT(sizeof(m->offset) == sizeof(qopt->offset));

    memset(m, 0, sizeof(*m));

    if (options == NULL || nla_len(options) < (int)sizeof(*qopt))
    {
        WARN("A dumped mqprio qdisc has no configuration");
        return;
    }

    /* What the kernel builds from the state of the interface, as it is */
    qopt = nla_data(options);
    m->hw = qopt->hw != 0;
    m->num_tc = qopt->num_tc;
    memcpy(m->map, qopt->prio_tc_map, sizeof(m->map));
    memcpy(m->count, qopt->count, sizeof(m->count));
    memcpy(m->offset, qopt->offset, sizeof(m->offset));

    mqprio_attrs_read(options, m);
}

/* See the description in conf_qdisc_mqprio.h */
bool
conf_qdisc_mqprio_equal(const conf_mqprio *a, const conf_mqprio *b)
{
    unsigned int i;

    if (a->hw != b->hw || a->mode != b->mode || a->shaper != b->shaper ||
        a->num_tc != b->num_tc ||
        a->send_min_rate != b->send_min_rate ||
        a->send_max_rate != b->send_max_rate ||
        memcmp(a->map, b->map, sizeof(a->map)) != 0)
        return false;

    for (i = 0; i < a->num_tc && i < CONF_MQPRIO_MAX_TC; i++)
    {
        if (a->count[i] != b->count[i] || a->offset[i] != b->offset[i])
            return false;
        if (a->send_min_rate && a->min_rate[i] != b->min_rate[i])
            return false;
        if (a->send_max_rate && a->max_rate[i] != b->max_rate[i])
            return false;
    }

    return true;
}

#ifdef HAVE_NETLINK_ROUTE_QDISC_MQPRIO_H
/**
 * Check an mqprio configuration before a request is built from it.
 *
 * @param[in] m        Configuration.
 * @param[in] if_name  Interface name.
 * @param[in] quiet    Do not log why the configuration is refused.
 *
 * @return Status code.
 * @retval TE_EINVAL    The configuration is refused.
 */
static te_errno
mqprio_check(const conf_mqprio *m, const char *if_name, bool quiet)
{
    te_string reason = TE_STRING_INIT_STATIC(128);
    unsigned int i;

    if (m->num_tc == 0 || m->num_tc > CONF_MQPRIO_MAX_TC)
    {
        te_string_append(&reason, "num_tc %u is not in 1..%d",
                         m->num_tc, CONF_MQPRIO_MAX_TC);
    }
    for (i = 0; reason.len == 0 && i < CONF_MQPRIO_PRIOS; i++)
    {
        if (m->map[i] >= m->num_tc)
        {
            te_string_append(&reason, "priority %u is mapped to TC %u, "
                             "not below num_tc %u", i, m->map[i], m->num_tc);
        }
    }
#ifndef HAVE_TCA_MQPRIO_MAX_RATE64
    if (reason.len == 0 && (m->mode != CONF_MQPRIO_MODE_NONE ||
                            m->shaper != CONF_MQPRIO_SHAPER_NONE))
    {
        te_string_append(&reason, "mode and shaper need an agent built "
                         "with Linux 4.15 headers");
    }
#endif
    /* libnl puts mode, shaper and rates into the request only with hw */
    if (reason.len == 0 && !m->hw &&
        (m->mode != CONF_MQPRIO_MODE_NONE ||
         m->shaper != CONF_MQPRIO_SHAPER_NONE ||
         m->send_min_rate || m->send_max_rate))
    {
        te_string_append(&reason, "mode, shaper and rates need hw 1");
    }
    if (reason.len == 0 && (m->send_min_rate || m->send_max_rate) &&
        m->shaper != CONF_MQPRIO_SHAPER_BW_RLIMIT)
    {
        te_string_append(&reason, "rates need the bw_rlimit shaper");
    }

    if (reason.len == 0)
        return 0;

    if (!quiet)
        ERROR("Cannot create mqprio on %s: %s", if_name,
              te_string_value(&reason));
    return TE_RC(TE_TA_UNIX, TE_EINVAL);
}

/**
 * Build the libnl qdisc of a request creating mqprio from a checked
 * configuration.
 *
 * @param[in]  m        Configuration.
 * @param[in]  if_name  Interface name.
 * @param[in]  quiet    Do not log why libnl refuses the configuration.
 * @param[out] nl       New libnl qdisc (to be put by the caller).
 *
 * @return Status code (a libnl error as conf_tc_nl_error2te_errno()
 *         converts it).
 * @retval TE_EINVAL    libnl refuses the configuration.
 */
static te_errno
mqprio_nl_build(const conf_mqprio *m, const char *if_name, bool quiet,
                struct rtnl_qdisc **nl)
{
    struct rtnl_qdisc *n;
    uint8_t map[CONF_MQPRIO_PRIOS];
    uint16_t count[CONF_MQPRIO_MAX_TC];
    uint16_t offset[CONF_MQPRIO_MAX_TC];
    uint64_t rate[CONF_MQPRIO_MAX_TC];
    int nl_rc;

    n = rtnl_qdisc_alloc();
    if (n == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);

    /* libnl setters take non-const arrays */
    memcpy(map, m->map, sizeof(map));
    memcpy(count, m->count, sizeof(count));
    memcpy(offset, m->offset, sizeof(offset));

    /*
     * The order matters to libnl: the map and the queues need num_tc,
     * mode needs hw, rates need the bw_rlimit shaper.
     */
    nl_rc = rtnl_tc_set_kind(TC_CAST(n), "mqprio");
    if (nl_rc >= 0)
        nl_rc = rtnl_qdisc_mqprio_set_num_tc(n, m->num_tc);
    if (nl_rc >= 0)
        nl_rc = rtnl_qdisc_mqprio_set_priomap(n, map, CONF_MQPRIO_PRIOS);
    if (nl_rc >= 0)
        nl_rc = rtnl_qdisc_mqprio_hw_offload(n, m->hw ? 1 : 0);
    if (nl_rc >= 0)
        nl_rc = rtnl_qdisc_mqprio_set_queue(n, count, offset, m->num_tc);
#ifdef HAVE_TCA_MQPRIO_MAX_RATE64
    if (nl_rc >= 0 && m->mode != CONF_MQPRIO_MODE_NONE)
    {
        nl_rc = rtnl_qdisc_mqprio_set_mode(n,
                    m->mode == CONF_MQPRIO_MODE_DCB ? TC_MQPRIO_MODE_DCB :
                                                      TC_MQPRIO_MODE_CHANNEL);
    }
    if (nl_rc >= 0 && m->shaper != CONF_MQPRIO_SHAPER_NONE)
    {
        nl_rc = rtnl_qdisc_mqprio_set_shaper(n,
                    m->shaper == CONF_MQPRIO_SHAPER_DCB ?
                        TC_MQPRIO_SHAPER_DCB : TC_MQPRIO_SHAPER_BW_RATE);
    }
#endif
    if (nl_rc >= 0 && m->send_min_rate)
    {
        memcpy(rate, m->min_rate, sizeof(rate));
        nl_rc = rtnl_qdisc_mqprio_set_min_rate(n, rate, m->num_tc);
    }
    if (nl_rc >= 0 && m->send_max_rate)
    {
        memcpy(rate, m->max_rate, sizeof(rate));
        nl_rc = rtnl_qdisc_mqprio_set_max_rate(n, rate, m->num_tc);
    }

    if (nl_rc < 0)
    {
        if (!quiet)
        {
            ERROR("libnl refuses the mqprio configuration of %s: %s",
                  if_name, nl_geterror(nl_rc));
        }
        rtnl_qdisc_put(n);
        return conf_tc_nl_error2te_errno(nl_rc);
    }

    *nl = n;
    return 0;
}
#endif /* HAVE_NETLINK_ROUTE_QDISC_MQPRIO_H */

/* See the description in conf_qdisc_mqprio.h */
te_errno
conf_qdisc_build_mqprio(const conf_qdisc *q, const char *if_name,
                        const conf_qdisc *cur, bool lenient,
                        struct rtnl_qdisc **nl)
{
#ifdef HAVE_NETLINK_ROUTE_QDISC_MQPRIO_H
    te_errno rc;

    UNUSED(cur);
    UNUSED(lenient);

    rc = mqprio_check(&q->mqprio, if_name, false);
    if (rc != 0)
        return rc;

    return mqprio_nl_build(&q->mqprio, if_name, false, nl);
#else
    UNUSED(q);
    UNUSED(cur);
    UNUSED(lenient);
    UNUSED(nl);

    ERROR("Cannot create mqprio on %s: the agent is built without libnl "
          "mqprio support", if_name);
    return TE_RC(TE_TA_UNIX, TE_EOPNOTSUPP);
#endif
}

/* See the description in conf_qdisc_mqprio.h */
te_errno
conf_qdisc_mqprio_restore_build(const conf_qdisc *cur, const char *if_name,
                                struct rtnl_qdisc **nl)
{
#ifdef HAVE_NETLINK_ROUTE_QDISC_MQPRIO_H
    te_errno rc;

    rc = mqprio_check(&cur->mqprio, if_name, true);
    if (rc != 0)
        return rc;

    return mqprio_nl_build(&cur->mqprio, if_name, true, nl);
#else
    UNUSED(cur);
    UNUSED(if_name);
    UNUSED(nl);

    return TE_RC(TE_TA_UNIX, TE_EOPNOTSUPP);
#endif
}

/**
 * Check that a request is to the mqprio subtree of the root instance.
 *
 * @param[in] ctx   Context of the request.
 *
 * @return Status code.
 * @retval TE_ENOENT    It is under another instance.
 */
static te_errno
mqprio_check_root(const ta_conf_ctx *ctx)
{
    if (strcmp(ta_conf_ctx_inst(ctx, "qdisc"), "root") != 0)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    return 0;
}

/**
 * Get the mqprio configuration of the root qdisc as the kernel reports
 * it, or as it is set in the group.
 *
 * @param[in]  ctx  Context of the request.
 * @param[out] m    Configuration: zeros when the kind is not mqprio.
 *
 * @return Status code.
 * @retval TE_ENOENT    There is no root qdisc.
 */
static te_errno
mqprio_current(const ta_conf_ctx *ctx, const conf_mqprio **m)
{
    const conf_qdisc *q;
    te_errno rc;

    rc = mqprio_check_root(ctx);
    if (rc != 0)
        return rc;

    rc = conf_qdisc_current(ctx, &q);
    if (rc != 0)
        return rc;

    *m = strcmp(q->kind, "mqprio") == 0 ? &q->mqprio : &mqprio_none;
    return 0;
}

/**
 * Get the pending mqprio configuration of the root qdisc for
 * modification, whatever its kind: the kind may be set later in the
 * group, and is checked at commit.
 *
 * @param[in]  ctx  Context of the request.
 * @param[out] m    Pending configuration.
 *
 * @return Status code.
 * @retval TE_ENOENT    There is no root qdisc, or it is being deleted.
 */
static te_errno
mqprio_pending(const ta_conf_ctx *ctx, conf_mqprio **m)
{
    conf_qdisc *q;
    te_errno rc;

    rc = mqprio_check_root(ctx);
    if (rc != 0)
        return rc;

    rc = conf_qdisc_pending(ctx, &q);
    if (rc != 0)
        return rc;

    *m = &q->mqprio;
    return 0;
}

/**
 * Parse the index of a priority or a TC.
 *
 * @param[in]  name  Instance name.
 * @param[out] i     Index.
 *
 * @return Status code.
 * @retval TE_ENOENT    Not an index below 16.
 */
static te_errno
mqprio_index_parse(const char *name, unsigned int *i)
{
    uintmax_t v;

    TE_COMPILE_TIME_ASSERT(CONF_MQPRIO_PRIOS == CONF_MQPRIO_MAX_TC);

    if (te_strtoumax(name, 10, &v) != 0 || v >= CONF_MQPRIO_MAX_TC)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    *i = v;
    return 0;
}

/**
 * Get the index of the priority or the TC of a request.
 *
 * @param[in]  ctx    Context of the request.
 * @param[in]  field  Leaf.
 * @param[out] i      Index (@c 0 for a leaf that is not indexed).
 *
 * @return Status code.
 */
static te_errno
mqprio_field_index(const ta_conf_ctx *ctx, mqprio_field field,
                   unsigned int *i)
{
    *i = 0;
    if (field < MQPRIO_MAP)
        return 0;

    return mqprio_index_parse(ta_conf_ctx_inst(ctx, field == MQPRIO_MAP ?
                                                    "map" : "tc"), i);
}

/**
 * Get the value of an mqprio leaf.
 *
 * @param[in]  ctx    Context of the request.
 * @param[in]  field  Leaf.
 * @param[out] val    Value.
 *
 * @return Status code.
 */
static te_errno
mqprio_field_get(const ta_conf_ctx *ctx, mqprio_field field, uint64_t *val)
{
    const conf_mqprio *m;
    unsigned int i;
    te_errno rc;

    rc = mqprio_field_index(ctx, field, &i);
    if (rc == 0)
        rc = mqprio_current(ctx, &m);
    if (rc != 0)
        return rc;

    switch (field)
    {
        case MQPRIO_HW:             *val = m->hw; break;
        case MQPRIO_MODE:           *val = m->mode; break;
        case MQPRIO_SHAPER:         *val = m->shaper; break;
        case MQPRIO_NUM_TC:         *val = m->num_tc; break;
        case MQPRIO_SEND_MIN_RATE:  *val = m->send_min_rate; break;
        case MQPRIO_SEND_MAX_RATE:  *val = m->send_max_rate; break;
        case MQPRIO_MAP:            *val = m->map[i]; break;
        case MQPRIO_TC_COUNT:       *val = m->count[i]; break;
        case MQPRIO_TC_OFFSET:      *val = m->offset[i]; break;
        case MQPRIO_TC_MIN_RATE:    *val = m->min_rate[i]; break;
        case MQPRIO_TC_MAX_RATE:    *val = m->max_rate[i]; break;
    }

    return 0;
}

/**
 * Set the pending value of an mqprio leaf. The value is in the range of
 * the type of the leaf (the framework checks it); everything else is
 * checked at commit.
 *
 * @param[in] ctx    Context of the request.
 * @param[in] field  Leaf.
 * @param[in] val    New value.
 *
 * @return Status code.
 */
static te_errno
mqprio_field_set(const ta_conf_ctx *ctx, mqprio_field field, uint64_t val)
{
    conf_mqprio *m;
    unsigned int i;
    te_errno rc;

    rc = mqprio_field_index(ctx, field, &i);
    if (rc == 0)
        rc = mqprio_pending(ctx, &m);
    if (rc != 0)
        return rc;

    switch (field)
    {
        case MQPRIO_HW:             m->hw = val != 0; break;
        case MQPRIO_MODE:           m->mode = val; break;
        case MQPRIO_SHAPER:         m->shaper = val; break;
        case MQPRIO_NUM_TC:         m->num_tc = val; break;
        case MQPRIO_SEND_MIN_RATE:  m->send_min_rate = val != 0; break;
        case MQPRIO_SEND_MAX_RATE:  m->send_max_rate = val != 0; break;
        case MQPRIO_MAP:            m->map[i] = val; break;
        case MQPRIO_TC_COUNT:       m->count[i] = val; break;
        case MQPRIO_TC_OFFSET:      m->offset[i] = val; break;
        case MQPRIO_TC_MIN_RATE:    m->min_rate[i] = val; break;
        case MQPRIO_TC_MAX_RATE:    m->max_rate[i] = val; break;
    }

    return 0;
}

/**
 * Define the get and set handlers of an mqprio leaf.
 *
 * @param name_     Leaf name used in the handler names.
 * @param field_    Leaf (mqprio_field).
 * @param type_     C type of the value in the handlers.
 */
#define MQPRIO_LEAF_METHODS(name_, field_, type_) \
    te_errno                                                                \
    conf_qdisc_mqprio_##name_##_get(const ta_conf_ctx *ctx, type_ *val)     \
    {                                                                       \
        uint64_t v;                                                         \
        te_errno rc;                                                        \
                                                                            \
        rc = mqprio_field_get(ctx, field_, &v);                             \
        if (rc == 0)                                                        \
            *val = v;                                                       \
        return rc;                                                          \
    }                                                                       \
                                                                            \
    te_errno                                                                \
    conf_qdisc_mqprio_##name_##_set(const ta_conf_ctx *ctx, type_ val)      \
    {                                                                       \
        return mqprio_field_set(ctx, field_, val);                          \
    }

MQPRIO_LEAF_METHODS(hw, MQPRIO_HW, bool)
MQPRIO_LEAF_METHODS(mode, MQPRIO_MODE, int)
MQPRIO_LEAF_METHODS(shaper, MQPRIO_SHAPER, int)
MQPRIO_LEAF_METHODS(num_tc, MQPRIO_NUM_TC, uint8_t)
MQPRIO_LEAF_METHODS(send_min_rate, MQPRIO_SEND_MIN_RATE, bool)
MQPRIO_LEAF_METHODS(send_max_rate, MQPRIO_SEND_MAX_RATE, bool)
MQPRIO_LEAF_METHODS(map, MQPRIO_MAP, uint8_t)
MQPRIO_LEAF_METHODS(tc_count, MQPRIO_TC_COUNT, uint16_t)
MQPRIO_LEAF_METHODS(tc_offset, MQPRIO_TC_OFFSET, uint16_t)
MQPRIO_LEAF_METHODS(tc_min_rate, MQPRIO_TC_MIN_RATE, uint64_t)
MQPRIO_LEAF_METHODS(tc_max_rate, MQPRIO_TC_MAX_RATE, uint64_t)

#undef MQPRIO_LEAF_METHODS

/* See the description in conf_qdisc_mqprio.h */
te_errno
conf_qdisc_mqprio_list(const ta_conf_ctx *ctx, te_vec *names)
{
    const conf_qdisc *q;
    te_errno rc;

    /* The list handler runs on the qdisc instance */
    if (mqprio_check_root(ctx) != 0)
        return 0;

    /*
     * No root qdisc (the kernel default one, or one deleted in the
     * group): no mqprio node
     */
    rc = conf_qdisc_current(ctx, &q);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return 0;
    if (rc != 0)
        return rc;

    /* Whatever the kind: see the description of the handlers */
    te_vec_append_str_fmt(names, "%s", "");
    return 0;
}

/* See the description in conf_qdisc_mqprio.h */
te_errno
conf_qdisc_mqprio_index_list(const ta_conf_ctx *ctx, te_vec *names)
{
    unsigned int i;

    UNUSED(ctx);

    /* Whatever the kind and num_tc: see the description of the handlers */
    for (i = 0; i < CONF_MQPRIO_MAX_TC; i++)
        te_vec_append_str_fmt(names, "%u", i);

    return 0;
}
