/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Unix TA Traffic Control qdisc parameters
 *
 * netem and tbf parameters are read from and set in libnl qdisc objects.
 * clsact parameters are BPF programs linked to its hooks as cls_bpf
 * filters named after the program OID, so that a dump tells which
 * program is linked.
 *
 * Copyright (C) 2018-2022 OKTET Labs Ltd. All rights reserved.
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"

#include <arpa/inet.h>
#include <linux/if_ether.h>

#include "te_defs.h"
#include "rcf_common.h"
#include "te_string.h"
#include "te_str.h"
#include "te_kvpair.h"
#include "logger_api.h"

#include "conf_qdisc.h"
#include "conf_qdisc_params.h"
#include "conf_tc_nl.h"
#include "conf_bpf_inner.h"
#include "conf_net_if_wrapper.h"

#include <netlink/attr.h>
#include <netlink/msg.h>
#include <netlink/route/qdisc/netem.h>
#include <netlink/route/qdisc/tbf.h>

typedef int (*netem_getter)(struct rtnl_qdisc *);
typedef void (*netem_setter)(struct rtnl_qdisc *, int);
typedef te_errno (*value_to_string_converter)(int, char *);
typedef te_errno (*string_to_value_converter)(const char *, int *);

/*
 * Some old distros with kernel < 4.5 (e.g. Ubuntu 16.04) may have
 * TC_H_MIN_INGRESS and TC_H_MIN_EGRESS undefined. Handle this case and do
 * not fail the build.
 */
#if defined(TC_H_MIN_INGRESS)
typedef enum clsact_dir {
    CONF_CLSACT_INGRESS = TC_H_MIN_INGRESS,
    CONF_CLSACT_EGRESS = TC_H_MIN_EGRESS,
} clsact_dir;
#else

/* If TC_H_MIN_INGRESS is undefined, declare a dummy type to keep build pass. */
typedef enum clsact_dir {
    CONF_CLSACT_INGRESS,
    CONF_CLSACT_EGRESS,
} clsact_dir;

/*
 * If for some reason TC_H_CLSACT is defined, undefine it to prevent invalid
 * values usage in clsact_bpf_request().
 */
#ifdef TC_H_CLSACT
#undef TC_H_CLSACT
#endif /* TC_H_CLSACT */

#endif /* TC_H_MIN_INGRESS */

/*
 * Linux < 4.4 doesn't support tc BPF classifier (TCA_BPF_FLAG_ACT_DIRECT).
 * Linux < 4.5 doesn't support CLSACT qdisc (TC_H_CLSACT), but some old RHEL
 * kernels have it. So we need to check both defines to link BPF programs.
 */
#if defined(WITH_BPF) && defined(TCA_BPF_FLAG_ACT_DIRECT) && \
    defined(TC_H_CLSACT)
#define CONF_QDISC_CLSACT_BPF 1
#else
#define CONF_QDISC_CLSACT_BPF 0
#endif

/* Kind of tc qdisc discipline */
typedef enum conf_qdisc_kind {
    CONF_QDISC_NETEM,
    CONF_QDISC_TBF,
    CONF_QDISC_CLSACT,
    CONF_QDISC_UNKNOWN,
} conf_qdisc_kind;

static conf_qdisc_kind
conf_qdisc_get_kind(const char *kind)
{
    size_t i;
    static const char *qdisc_kind_names[] = {
        [CONF_QDISC_NETEM] = "netem",
        [CONF_QDISC_TBF] = "tbf",
        [CONF_QDISC_CLSACT] = "clsact",
        [CONF_QDISC_UNKNOWN] = NULL
    };

    if (kind == NULL)
        return CONF_QDISC_UNKNOWN;

    for (i = 0; i < TE_ARRAY_LEN(qdisc_kind_names); i++)
    {
        if (qdisc_kind_names[i] != NULL &&
            strcmp(qdisc_kind_names[i], kind) == 0)
        {
            return i;
        }
    }

    return CONF_QDISC_UNKNOWN;
}

static te_errno
default_val2str(int value, char *string)
{
    snprintf(string, RCF_MAX_VAL, "%d", value);
    return 0;
}

static te_errno
default_str2val(const char *string, int *value)
{
    te_errno rc;
    long int result;

    if ((rc = te_strtol(string, 10, &result)) != 0)
        return TE_RC(TE_TA_UNIX, rc);

    /* The kernel fields are unsigned: a negative value would wrap */
    if (result < 0 || result > INT_MAX)
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    *value = (int) result;
    return 0;
}

static te_errno
prob_val2str(int value, char *string)
{
    double prob = (uint32_t)(value) / (double)(NL_PROB_MAX);
    snprintf(string, RCF_MAX_VAL, "%.2f%%", 100.0 * prob);
    return 0;
}

/*
 * Not nl_prob2int(): it takes a value up to 1 as a fraction, with or
 * without %, so "0.50%" would be 50%.
 */
static te_errno
prob_str2val(const char *string, int *value)
{
    double percent;
    char *end;
    te_errno rc;

    rc = te_strtod_raw(string, &end, &percent);
    if (rc != 0)
        return TE_RC(TE_TA_UNIX, rc);

    /* Written so that nan is out of the range */
    if ((*end != '\0' && strcmp(end, "%") != 0) ||
        !(percent >= 0.0 && percent <= 100.0))
        return TE_RC(TE_TA_UNIX, TE_EINVAL);

    /*
     * 100% gives NL_PROB_MAX + 0.5, which is below 2^32 and is truncated
     * to NL_PROB_MAX.
     */
    *value = (int)(uint32_t)(percent / 100.0 * NL_PROB_MAX + 0.5);
    return 0;
}

struct netem_param {
    const char *name;
    netem_getter get;
    netem_setter set;
    value_to_string_converter val2str;
    string_to_value_converter str2val;
};

static const struct netem_param netem_params[] = {
    /* Packet Delay */
    {
        .name = "delay",
        .get = rtnl_netem_get_delay,
        .set = rtnl_netem_set_delay,
        .val2str = default_val2str,
        .str2val = default_str2val
    },
    {
        .name = "jitter",
        .get = rtnl_netem_get_jitter,
        .set = rtnl_netem_set_jitter,
        .val2str = default_val2str,
        .str2val = default_str2val
    },
    {
        .name = "delay_correlation",
        .get = rtnl_netem_get_delay_correlation,
        .set = rtnl_netem_set_delay_correlation,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    /* Packet Loss */
    {
        .name = "loss",
        .get = rtnl_netem_get_loss,
        .set = rtnl_netem_set_loss,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    {
        .name = "loss_correlation",
        .get = rtnl_netem_get_loss_correlation,
        .set = rtnl_netem_set_loss_correlation,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    /* Packet Duplication */
    {
        .name = "duplicate",
        .get = rtnl_netem_get_duplicate,
        .set = rtnl_netem_set_duplicate,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    {
        .name = "duplicate_correlation",
        .get = rtnl_netem_get_duplicate_correlation,
        .set = rtnl_netem_set_duplicate_correlation,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    /* Queue Limit */
    {
        .name = "limit",
        .get = rtnl_netem_get_limit,
        .set = rtnl_netem_set_limit,
        .val2str = default_val2str,
        .str2val = default_str2val
    },
    /* Packet Re-ordering */
    {
        .name = "gap",
        .get = rtnl_netem_get_gap,
        .set = rtnl_netem_set_gap,
        .val2str = default_val2str,
        .str2val = default_str2val
    },
    {
        .name = "reorder_probability",
        .get = rtnl_netem_get_reorder_probability,
        .set = rtnl_netem_set_reorder_probability,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    {
        .name = "reorder_correlation",
        .get = rtnl_netem_get_reorder_correlation,
        .set = rtnl_netem_set_reorder_correlation,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    /* Corruption */
    {
        .name = "corruption_probability",
        .get = rtnl_netem_get_corruption_probability,
        .set = rtnl_netem_set_corruption_probability,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
    {
        .name = "corruption_correlation",
        .get = rtnl_netem_get_corruption_correlation,
        .set = rtnl_netem_set_corruption_correlation,
        .val2str = prob_val2str,
        .str2val = prob_str2val
    },
};

static te_errno
set_netem_value_with_qdisc(struct rtnl_qdisc *qdisc,
                           const struct netem_param *param,
                           const char *value)
{
    te_errno rc;
    int val = 0;

    if ((rc = param->str2val(value, &val)) != 0)
        return TE_RC(TE_TA_UNIX, rc);

    param->set(qdisc, val);
    return 0;
}

/**
 * tbf parameters that libnl sets together: rate, bucket and cell;
 * peakrate and mtu.
 */
typedef struct tbf_params {
    int bucket;
    int rate;
    int cell;
    int peakrate;
    int mtu;
} tbf_params;

typedef int (*tbf_getter)(struct rtnl_qdisc *);
typedef te_errno (*tbf_setter)(tbf_params *, struct rtnl_qdisc *, int);

static te_errno
conf_qdisc_tbf_rate_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                        int val)
{
    rtnl_qdisc_tbf_set_rate(qdisc, val, params->bucket, params->cell);
    params->rate = val;
    return 0;
}

static te_errno
conf_qdisc_tbf_bucket_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                          int val)
{
    rtnl_qdisc_tbf_set_rate(qdisc, params->rate, val, params->cell);
    params->bucket = val;
    return 0;
}

static te_errno
conf_qdisc_tbf_cell_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                        int val)
{
    /* libnl cannot report it: it would send a broken cell log */
    if ((val & (val - 1)) != 0)
    {
        ERROR("tbf cell %d is not a power of two", val);
        return TE_RC(TE_TA_UNIX, TE_EINVAL);
    }

    rtnl_qdisc_tbf_set_rate(qdisc, params->rate, params->bucket, val);
    params->cell = val;
    return 0;
}

static te_errno
conf_qdisc_tbf_limit_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                         int val)
{
    UNUSED(params);

    rtnl_qdisc_tbf_set_limit(qdisc, val);
    return 0;
}

/* The kernel keeps the limit computed from the latency, not the latency */
static int
conf_qdisc_tbf_latency_get(struct rtnl_qdisc *qdisc)
{
    UNUSED(qdisc);
    return 0;
}

static te_errno
conf_qdisc_tbf_latency_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                           int val)
{
    UNUSED(params);

    return conf_tc_nl_error2te_errno(
               rtnl_qdisc_tbf_set_limit_by_latency(qdisc, val));
}

static te_errno
conf_qdisc_tbf_peakrate_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                            int val)
{
    params->peakrate = val;
    return conf_tc_nl_error2te_errno(
               rtnl_qdisc_tbf_set_peakrate(qdisc, val, params->mtu, 8));
}

static te_errno
conf_qdisc_tbf_mtu_set(tbf_params *params, struct rtnl_qdisc *qdisc,
                       int val)
{
    params->mtu = val;
    return conf_tc_nl_error2te_errno(
               rtnl_qdisc_tbf_set_peakrate(qdisc, params->peakrate, val, 8));
}

struct tbf_param {
    const char *name;
    tbf_getter get;
    tbf_setter set;
};

/*
 * In the order the parameters are set: the limit by latency is computed
 * from the rates and buckets set before it
 */
static const struct tbf_param tbf_params_list[] = {
    {
        /* Rate of tbf qdisc */
        .name = "rate",
        .get = rtnl_qdisc_tbf_get_rate,
        .set = conf_qdisc_tbf_rate_set
    },
    {
        /* Rate bucket size */
        .name = "bucket",
        .get = rtnl_qdisc_tbf_get_rate_bucket,
        .set = conf_qdisc_tbf_bucket_set
    },
    {
        /* Rate cell size */
        .name = "cell",
        .get = rtnl_qdisc_tbf_get_rate_cell,
        .set = conf_qdisc_tbf_cell_set
    },
    {
        /* Peak rate of tbf qdisc */
        .name = "peakrate",
        .get = rtnl_qdisc_tbf_get_peakrate,
        .set = conf_qdisc_tbf_peakrate_set
    },
    {
        /* Peak rate bucket size */
        .name = "mtu",
        .get = rtnl_qdisc_tbf_get_peakrate_bucket,
        .set = conf_qdisc_tbf_mtu_set
    },
    {
        /* Limit of tbf qdisc */
        .name = "limit",
        .get = rtnl_qdisc_tbf_get_limit,
        .set = conf_qdisc_tbf_limit_set
    },
    {
        /* Limit of tbf qdisc by latency */
        .name = "latency",
        .get = conf_qdisc_tbf_latency_get,
        .set = conf_qdisc_tbf_latency_set
    },
};

/** clsact parameters: BPF programs linked to its hooks */
static const struct clsact_param {
    const char *name;
    clsact_dir  dir;
} clsact_param_list[] = {
    { .name = "bpf_ingress", .dir = CONF_CLSACT_INGRESS },
    { .name = "bpf_egress", .dir = CONF_CLSACT_EGRESS },
};

/**
 * Check whether a parameter belongs to any kind the agent knows.
 *
 * @param name      Parameter name.
 *
 * @return @c true if some kind has the parameter.
 */
static bool
conf_qdisc_param_is_known(const char *name)
{
    size_t i;

    for (i = 0; i < TE_ARRAY_LEN(netem_params); i++)
    {
        if (strcmp(netem_params[i].name, name) == 0)
            return true;
    }
    for (i = 0; i < TE_ARRAY_LEN(tbf_params_list); i++)
    {
        if (strcmp(tbf_params_list[i].name, name) == 0)
            return true;
    }
    for (i = 0; i < TE_ARRAY_LEN(clsact_param_list); i++)
    {
        if (strcmp(clsact_param_list[i].name, name) == 0)
            return true;
    }

    return false;
}

/** Name of the first cls_bpf filter of a clsact hook */
typedef struct clsact_bpf_read {
    /** A cls_bpf filter is found */
    bool found;
    /** Its name, "" if it has none */
    char name[RCF_MAX_VAL];
} clsact_bpf_read;

#if CONF_QDISC_CLSACT_BPF
static void
clsact_bpf_read_cb(struct nlmsghdr *nlh, void *arg)
{
    clsact_bpf_read *r = arg;
    struct nlattr *tb[TCA_MAX + 1];
    struct nlattr *opts[TCA_BPF_MAX + 1];

    if (r->found)
        return;

    if (nlmsg_parse(nlh, sizeof(struct tcmsg), tb, TCA_MAX, NULL) < 0)
        return;

    /* Every filter priority is also reported once without options */
    if (tb[TCA_KIND] == NULL || nla_strcmp(tb[TCA_KIND], "bpf") != 0 ||
        tb[TCA_OPTIONS] == NULL)
        return;

    if (nla_parse_nested(opts, TCA_BPF_MAX, tb[TCA_OPTIONS], NULL) < 0)
        return;

    r->found = true;
    if (opts[TCA_BPF_NAME] != NULL)
        te_strlcpy(r->name, nla_get_string(opts[TCA_BPF_NAME]), sizeof(r->name));
}

/**
 * Remove every filter of a clsact hook, or link a BPF program to it as a
 * cls_bpf filter in direct-action mode named after the program OID.
 *
 * @param if_index      Interface index.
 * @param dir           Hook.
 * @param prog_oid      OID of the BPF program to link, or @c NULL to remove
 *                      the filters.
 * @param bpf_fd        Descriptor of the program to link (unused if
 *                      @p prog_oid is @c NULL).
 *
 * @return Status code.
 */
static te_errno
clsact_bpf_request(int if_index, clsact_dir dir, const char *prog_oid,
                   int bpf_fd)
{
    bool link = prog_oid != NULL;
    struct tcmsg tchdr = {
        .tcm_family = AF_UNSPEC,
        .tcm_ifindex = if_index,
        .tcm_parent = TC_H_MAKE(TC_H_CLSACT, dir),
        /*
         * Priority 0: the kernel chooses one for a new filter, and a
         * removal with it removes all the filters of the hook.
         */
        .tcm_info = TC_H_MAKE(0, link ? htons(ETH_P_ALL) : 0),
    };
    struct nlattr *opts = NULL;
    struct nl_msg *msg;
    int err;
    te_errno rc;

    msg = nlmsg_alloc_simple(link ? RTM_NEWTFILTER : RTM_DELTFILTER,
                             link ? NLM_F_EXCL | NLM_F_CREATE : 0);
    if (msg == NULL)
    {
        ERROR("Failed to allocate netlink message");
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);
    }

    err = nlmsg_append(msg, &tchdr, sizeof(tchdr), NLMSG_ALIGNTO);
    if (err >= 0 && link)
    {
        err = nla_put_string(msg, TCA_KIND, "bpf");
        if (err >= 0)
        {
            opts = nla_nest_start(msg, TCA_OPTIONS);
            if (opts == NULL)
                err = -NLE_NOMEM;
        }
        if (err >= 0)
            err = nla_put_u32(msg, TCA_BPF_FD, bpf_fd);
        /* The kernel reports the name back: it tells what is linked */
        if (err >= 0)
            err = nla_put_string(msg, TCA_BPF_NAME, prog_oid);
        if (err >= 0)
            err = nla_put_u32(msg, TCA_BPF_FLAGS, TCA_BPF_FLAG_ACT_DIRECT);
        if (err >= 0)
            nla_nest_end(msg, opts);
    }
    if (err < 0)
    {
        ERROR("Failed to build TC filter netlink request: %s",
              nl_geterror(err));
        nlmsg_free(msg);
        return conf_tc_nl_error2te_errno(err);
    }

    rc = conf_tc_nl_request(msg);
    nlmsg_free(msg);

    return rc;
}
#endif /* CONF_QDISC_CLSACT_BPF */

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_param_get(const ta_conf_ctx *ctx, te_string *val)
{
    const char *param = ta_conf_ctx_inst(ctx, "param");
    const conf_qdisc *q;
    const char *value;
    te_errno rc;

    rc = conf_qdisc_current(ctx, &q);
    if (rc != 0)
        return rc;

    value = te_kvpairs_get(&q->params, param);
    if (value == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    te_string_append(val, "%s", value);
    return 0;
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_param_set(const ta_conf_ctx *ctx, const char *value)
{
    const char *param = ta_conf_ctx_inst(ctx, "param");
    conf_qdisc *q;
    te_errno rc;

    rc = conf_qdisc_pending(ctx, &q);
    if (rc != 0)
        return rc;

    te_kvpairs_del_all(&q->params, param);
    te_kvpair_push(&q->params, param, "%s", value);

    return 0;
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_param_add(const ta_conf_ctx *ctx, const char *value)
{
    return conf_qdisc_param_set(ctx, value);
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_param_del(const ta_conf_ctx *ctx)
{
    const char *param = ta_conf_ctx_inst(ctx, "param");
    conf_qdisc *q;
    te_errno rc;

    if (strcmp(ta_conf_ctx_inst(ctx, "qdisc"), "clsact") != 0)
        return 0;

    rc = conf_qdisc_pending(ctx, &q);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return 0;
    if (rc != 0)
        return rc;

    te_kvpairs_del_all(&q->params, param);
    te_kvpair_push(&q->params, param, "%s", "");

    return 0;
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_param_list(const ta_conf_ctx *ctx, te_vec *names)
{
    const conf_qdisc *q;
    te_errno rc;
    size_t i;

    rc = conf_qdisc_current(ctx, &q);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return 0;
    if (rc != 0)
        return rc;

    switch (conf_qdisc_get_kind(q->kind))
    {
        case CONF_QDISC_NETEM:
            for (i = 0; i < TE_ARRAY_LEN(netem_params); i++)
                te_vec_append_str_fmt(names, "%s", netem_params[i].name);
            break;

        case CONF_QDISC_TBF:
            for (i = 0; i < TE_ARRAY_LEN(tbf_params_list); i++)
                te_vec_append_str_fmt(names, "%s", tbf_params_list[i].name);
            break;

        case CONF_QDISC_CLSACT:
            for (i = 0; i < TE_ARRAY_LEN(clsact_param_list); i++)
                te_vec_append_str_fmt(names, "%s", clsact_param_list[i].name);
            break;

        default:
            break;
    }

    return 0;
}

/* See the description in conf_qdisc_params.h */
void
conf_qdisc_params_read(const char *kind, struct rtnl_qdisc *nl,
                       te_kvpair_h *params)
{
    char value[RCF_MAX_VAL];
    size_t i;
    int val;

    switch (conf_qdisc_get_kind(kind))
    {
        case CONF_QDISC_NETEM:
            for (i = 0; i < TE_ARRAY_LEN(netem_params); i++)
            {
                /* What the kernel does not report is not in effect */
                val = netem_params[i].get(nl);
                if (val == -NLE_NOATTR)
                    val = 0;

                netem_params[i].val2str(val, value);
                te_kvpair_push(params, netem_params[i].name, "%s", value);
            }
            break;

        case CONF_QDISC_TBF:
            for (i = 0; i < TE_ARRAY_LEN(tbf_params_list); i++)
            {
                val = tbf_params_list[i].get(nl);
                te_kvpair_push(params, tbf_params_list[i].name, "%d",
                               MAX(val, 0));
            }
            break;

        default:
            break;
    }
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_clsact_read(int if_index, te_kvpair_h *params)
{
    bool failed = false;
    size_t i;

    for (i = 0; i < TE_ARRAY_LEN(clsact_param_list); i++)
    {
        clsact_bpf_read r = { .found = false };

#if CONF_QDISC_CLSACT_BPF
        te_errno rc = 0;

        /* After a failure, the other hook reads "" too, with no request */
        if (!failed)
        {
            rc = conf_tc_nl_filter_dump(if_index,
                                        TC_H_MAKE(TC_H_CLSACT,
                                                  clsact_param_list[i].dir),
                                        clsact_bpf_read_cb, &r);
        }
        if (TE_RC_GET_ERROR(rc) == TE_EAGAIN)
            return rc;
        if (rc != 0)
        {
            ERROR("Failed to dump the clsact filters of interface %d, its "
                  "BPF programs read as not linked: %r", if_index, rc);
            failed = true;
            r.name[0] = '\0';
        }
#else
        UNUSED(if_index);
        UNUSED(failed);
#endif

        te_kvpair_push(params, clsact_param_list[i].name, "%s", r.name);
    }

    return 0;
}

static te_errno
netem_params_apply(const te_kvpair_h *params, struct rtnl_qdisc *nl,
                   bool lenient)
{
    const te_kvpair *p;
    size_t i;
    te_errno rc;

    TAILQ_FOREACH(p, params, links)
    {
        for (i = 0; i < TE_ARRAY_LEN(netem_params); i++)
        {
            if (strcmp(netem_params[i].name, p->key) == 0)
                break;
        }
        if (i == TE_ARRAY_LEN(netem_params))
        {
            /*
             * A parameter of another kind is a leaf Configurator keeps
             * until it synchronizes the qdisc after a kind switch.
             */
            if (lenient || conf_qdisc_param_is_known(p->key))
            {
                VERB("Skip '%s': not a parameter of netem", p->key);
                continue;
            }
            ERROR("Unknown parameter '%s' of netem qdisc", p->key);
            return TE_RC(TE_TA_UNIX, TE_EINVAL);
        }

        rc = set_netem_value_with_qdisc(nl, &netem_params[i], p->value);
        if (rc != 0)
            return rc;
    }

    return 0;
}

static te_errno
tbf_params_apply(const te_kvpair_h *params, struct rtnl_qdisc *nl,
                 bool lenient)
{
    const te_kvpair *p;
    const char *value;
    bool limit_set = false;
    tbf_params tp;
    size_t i;
    int val;
    te_errno rc;

    TAILQ_FOREACH(p, params, links)
    {
        for (i = 0; i < TE_ARRAY_LEN(tbf_params_list); i++)
        {
            if (strcmp(tbf_params_list[i].name, p->key) == 0)
                break;
        }
        if (i == TE_ARRAY_LEN(tbf_params_list))
        {
            /* See netem_params_apply() */
            if (lenient || conf_qdisc_param_is_known(p->key))
            {
                VERB("Skip '%s': not a parameter of tbf", p->key);
                continue;
            }
            ERROR("Unknown parameter '%s' of tbf qdisc", p->key);
            return TE_RC(TE_TA_UNIX, TE_EINVAL);
        }
    }

    /* The parameters that are set together start from the qdisc's */
    tp.rate = MAX(rtnl_qdisc_tbf_get_rate(nl), 0);
    tp.bucket = MAX(rtnl_qdisc_tbf_get_rate_bucket(nl), 0);
    tp.cell = MAX(rtnl_qdisc_tbf_get_rate_cell(nl), 0);
    tp.peakrate = MAX(rtnl_qdisc_tbf_get_peakrate(nl), 0);
    tp.mtu = MAX(rtnl_qdisc_tbf_get_peakrate_bucket(nl), 0);

    /* In the order of the table, whatever the order of the requests */
    for (i = 0; i < TE_ARRAY_LEN(tbf_params_list); i++)
    {
        value = te_kvpairs_get(params, tbf_params_list[i].name);
        if (value == NULL)
            continue;

        rc = default_str2val(value, &val);
        if (rc != 0)
            return rc;

        /* 0 means "not set", e.g. a listed parameter never set */
        if (val == 0)
            continue;

        /* limit and latency are two ways to set the same limit */
        if (strcmp(tbf_params_list[i].name, "limit") == 0)
        {
            limit_set = true;
        }
        else if (strcmp(tbf_params_list[i].name, "latency") == 0 &&
                 limit_set)
        {
            ERROR("Both limit and latency of tbf qdisc are changed");
            return TE_RC(TE_TA_UNIX, TE_EEXIST);
        }

        rc = tbf_params_list[i].set(&tp, nl, val);
        if (rc != 0)
            return rc;
    }

    return 0;
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_params_apply(const char *kind, const te_kvpair_h *params,
                        struct rtnl_qdisc *nl, bool lenient)
{
    switch (conf_qdisc_get_kind(kind))
    {
        case CONF_QDISC_NETEM:
            return netem_params_apply(params, nl, lenient);

        case CONF_QDISC_TBF:
            return tbf_params_apply(params, nl, lenient);

        default:
            break;
    }

    ERROR("Qdisc kind '%s' has no parameters", kind);
    return TE_RC(TE_TA_UNIX, TE_EINVAL);
}

/* See the description in conf_qdisc_params.h */
te_errno
conf_qdisc_clsact_apply(const char *if_name, const te_kvpair_h *params)
{
    const te_kvpair *p;
    size_t i;
#if CONF_QDISC_CLSACT_BPF
    int if_index = conf_net_if_wrapper_if_nametoindex(if_name);
    int bpf_fd;
    te_errno rc;
#else
    UNUSED(if_name);
#endif

    TAILQ_FOREACH(p, params, links)
    {
        for (i = 0; i < TE_ARRAY_LEN(clsact_param_list); i++)
        {
            if (strcmp(clsact_param_list[i].name, p->key) == 0)
                break;
        }
        if (i == TE_ARRAY_LEN(clsact_param_list))
        {
            ERROR("Unknown parameter '%s' of clsact qdisc", p->key);
            return TE_RC(TE_TA_UNIX, TE_EINVAL);
        }

#if CONF_QDISC_CLSACT_BPF
        bpf_fd = -1;
        if (*p->value != '\0')
        {
            /* Before the hook is emptied: a wrong OID changes nothing */
            bpf_fd = conf_bpf_fd_by_prog_oid(p->value);
            if (bpf_fd == -1)
            {
                ERROR("Failed to obtain BPF program descriptor of '%s'",
                      p->value);
                return TE_RC(TE_TA_UNIX, TE_EINVAL);
            }
        }

        rc = clsact_bpf_request(if_index, clsact_param_list[i].dir, NULL,
                                -1);
        if (rc == 0 && bpf_fd != -1)
        {
            rc = clsact_bpf_request(if_index, clsact_param_list[i].dir,
                                    p->value, bpf_fd);
        }
        if (rc != 0)
        {
            ERROR("Failed to set %s of %s to '%s': %r", p->key, if_name,
                  p->value, rc);
            return rc;
        }
#else
        /* Nothing can be linked, so unlinking is a no-op */
        if (*p->value != '\0')
        {
            ERROR("BPF is not supported");
            return TE_RC(TE_TA_UNIX, TE_EINVAL);
        }
#endif
    }

    return 0;
}

/* See the description in conf_qdisc_params.h */
void
conf_qdisc_clsact_unlink_all(const char *if_name)
{
#if CONF_QDISC_CLSACT_BPF
    int if_index = conf_net_if_wrapper_if_nametoindex(if_name);
    te_errno rc;
    size_t i;

    for (i = 0; i < TE_ARRAY_LEN(clsact_param_list); i++)
    {
        rc = clsact_bpf_request(if_index, clsact_param_list[i].dir, NULL,
                                -1);
        if (rc != 0)
        {
            WARN("Failed to unlink %s of %s: %r", clsact_param_list[i].name,
                 if_name, rc);
        }
    }
#else
    UNUSED(if_name);
#endif
}
