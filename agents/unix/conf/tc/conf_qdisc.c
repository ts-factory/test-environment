/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Unix TA Traffic Control qdisc configuration support
 *
 * Root and clsact qdisc instances. The kernel state is read once per
 * configuration group from a netlink dump. The changes of an instance
 * are collected in the group and sent to the kernel at its commit.
 *
 * Copyright (C) 2018-2022 OKTET Labs Ltd. All rights reserved.
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"
#include "te_defs.h"
#include "te_alloc.h"
#include "te_str.h"
#include "te_string.h"
#include "te_kvpair.h"
#include "te_vector.h"
#include "logger_api.h"
#include "rcf_pch_tree.h"
#include "rcf_pch_ta_cfg.h"

#include "conf_qdisc.h"
#include "conf_qdisc_mqprio.h"
#include "conf_qdisc_params.h"
#include "conf_tc_nl.h"
#include "conf_net_if_wrapper.h"

#include <linux/pkt_sched.h>
#include <netlink/route/tc.h>

#ifndef TC_H_CLSACT
/* Before Linux 4.5 only the ingress qdisc is there */
#define TC_H_CLSACT TC_H_INGRESS
#endif

/** @ref ta_cfg_obj_t type of the pending changes of a qdisc instance */
#define TA_OBJ_TYPE_IF_QDISC "if_qdisc"

/** @ref ta_cfg_obj_t type of the qdiscs of an interface read in a group */
#define TA_OBJ_TYPE_IF_QDISC_READ TA_OBJ_TYPE_IF_QDISC "_read"

/** How many times a dump interrupted by a change is tried */
#define CONF_QDISC_DUMP_ATTEMPTS 3

/** Instance names, indexed by conf_qdisc_parent */
static const char *const conf_qdisc_parent_names[] = {
    [CONF_QDISC_PARENT_ROOT] = "root",
    [CONF_QDISC_PARENT_CLSACT] = "clsact",
};

static te_errno
conf_qdisc_parent_parse(const char *name, conf_qdisc_parent *parent)
{
    unsigned int i;

    for (i = 0; i < CONF_QDISC_PARENT_NUM; i++)
    {
        if (strcmp(name, conf_qdisc_parent_names[i]) == 0)
        {
            *parent = i;
            return 0;
        }
    }

    return TE_RC(TE_TA_UNIX, TE_EINVAL);
}

static void
conf_qdisc_clear(conf_qdisc *q)
{
    if (q->nl != NULL)
        rtnl_qdisc_put(q->nl);
    te_kvpair_fini(&q->params);
    memset(q, 0, sizeof(*q));
    te_kvpair_init(&q->params);
}

static void
conf_qdisc_read_free(void *data)
{
    conf_qdisc_read *r = data;
    unsigned int i;

    for (i = 0; i < CONF_QDISC_PARENT_NUM; i++)
        conf_qdisc_clear(&r->qdisc[i]);
    te_vec_free(&r->children);
    free(r);
}

static void
conf_qdisc_read_cb(struct rtnl_qdisc *nlq, const struct nlattr *options,
                   void *arg)
{
    conf_qdisc_read *r = arg;
    uint32_t parent = rtnl_tc_get_parent(TC_CAST(nlq));
    uint32_t handle = rtnl_tc_get_handle(TC_CAST(nlq));
    const char *kind = rtnl_tc_get_kind(TC_CAST(nlq));
    conf_qdisc *q;

    if (kind == NULL)
        return;

    if (parent == TC_H_ROOT)
    {
        /*
         * The kernel default root (handle 0) is not an instance, but the
         * major of its handle is the one of the children.
         */
        q = &r->qdisc[CONF_QDISC_PARENT_ROOT];
        q->handle = handle;
        if (handle == 0)
            return;
    }
    else if (parent == TC_H_CLSACT &&
             (strcmp(kind, "clsact") == 0 || strcmp(kind, "ingress") == 0))
    {
        q = &r->qdisc[CONF_QDISC_PARENT_CLSACT];
        q->handle = handle;
    }
    else
    {
        conf_qdisc_child child = {
            .parent = parent,
            .packets = rtnl_tc_get_stat(TC_CAST(nlq), RTNL_TC_PACKETS),
            .bytes = rtnl_tc_get_stat(TC_CAST(nlq), RTNL_TC_BYTES),
        };

        te_strlcpy(child.kind, kind, sizeof(child.kind));
        TE_VEC_APPEND(&r->children, child);
        return;
    }

    q->present = true;
    te_strlcpy(q->kind, kind, sizeof(q->kind));
    /* NULL if the clone fails: users of q->nl check it */
    q->nl = (struct rtnl_qdisc *)nl_object_clone(OBJ_CAST(nlq));
    conf_qdisc_params_read(kind, nlq, &q->params);
    if (strcmp(kind, "mqprio") == 0)
        conf_qdisc_mqprio_read(options, &q->mqprio);
}

/**
 * Read the qdiscs of an interface from the kernel.
 *
 * @param r         Where to read them to.
 * @param if_index  Interface index.
 *
 * @return Status code.
 */
static te_errno
conf_qdisc_read_dump(conf_qdisc_read *r, int if_index)
{
    conf_qdisc *clsact = &r->qdisc[CONF_QDISC_PARENT_CLSACT];
    uint32_t root_major;
    unsigned int attempt;
    unsigned int i;
    te_errno rc = 0;

    /* A dump interrupted by a change is read again from scratch */
    for (attempt = 0; attempt < CONF_QDISC_DUMP_ATTEMPTS; attempt++)
    {
        for (i = 0; i < CONF_QDISC_PARENT_NUM; i++)
            conf_qdisc_clear(&r->qdisc[i]);
        te_vec_reset(&r->children);

        rc = conf_tc_nl_qdisc_dump(if_index, conf_qdisc_read_cb, r);
        /* The filters are dumped once the qdisc dump is over */
        if (rc == 0 && clsact->present && strcmp(clsact->kind, "clsact") == 0)
            rc = conf_qdisc_clsact_read(if_index, &clsact->params);
        if (TE_RC_GET_ERROR(rc) != TE_EAGAIN)
            break;
    }
    if (rc != 0)
        return rc;

    /* Only the qdiscs below the root are its children */
    root_major = TC_H_MAJ(r->qdisc[CONF_QDISC_PARENT_ROOT].handle);
    i = 0;
    while (i < te_vec_size(&r->children))
    {
        const conf_qdisc_child *child = te_vec_get(&r->children, i);

        if (TC_H_MAJ(child->parent) != root_major)
            te_vec_remove_index(&r->children, i);
        else
            i++;
    }

    return 0;
}

/* See the description in conf_qdisc.h */
te_errno
conf_qdisc_read_group(unsigned int gid, const char *if_name,
                      conf_qdisc_read **r)
{
    conf_qdisc_read *read;
    ta_cfg_obj_t *obj;
    unsigned int i;
    int if_index;
    te_errno rc;

    obj = ta_obj_find(TA_OBJ_TYPE_IF_QDISC_READ, if_name, gid);
    if (obj != NULL)
    {
        *r = obj->user_data;
        return (*r)->rc;
    }

    read = TE_ALLOC(sizeof(*read));
    for (i = 0; i < CONF_QDISC_PARENT_NUM; i++)
        te_kvpair_init(&read->qdisc[i].params);
    read->children = TE_VEC_INIT(conf_qdisc_child);

    if_index = conf_net_if_wrapper_if_nametoindex(if_name);
    if (if_index <= 0)
        read->rc = TE_RC(TE_TA_UNIX, TE_ENOENT);
    else
        read->rc = conf_qdisc_read_dump(read, if_index);

    rc = ta_obj_add(TA_OBJ_TYPE_IF_QDISC_READ, if_name, "", gid, read,
                    conf_qdisc_read_free, &obj);
    if (rc != 0)
    {
        conf_qdisc_read_free(read);
        return TE_RC(TE_TA_UNIX, rc);
    }

    *r = read;
    return read->rc;
}

/* See the description in conf_qdisc.h */
void
conf_qdisc_read_invalidate(unsigned int gid, const char *if_name)
{
    ta_cfg_obj_t *obj;

    obj = ta_obj_find(TA_OBJ_TYPE_IF_QDISC_READ, if_name, gid);
    if (obj != NULL)
        ta_obj_free(obj);
}

/**
 * Get the @ref ta_cfg_obj_t of the pending changes of a qdisc instance.
 *
 * The pointer is not kept across ta_obj_add() calls, which may move the
 * objects.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 * @param name      Instance name.
 *
 * @return The object, or @c NULL if the instance is not changed in the
 *         group.
 */
static ta_cfg_obj_t *
conf_qdisc_pending_obj(unsigned int gid, const char *if_name,
                       const char *name)
{
    te_string obj_name = TE_STRING_INIT_STATIC(RCF_MAX_NAME * 2);

    te_string_append(&obj_name, "%s:%s", if_name, name);
    return ta_obj_find(TA_OBJ_TYPE_IF_QDISC, te_string_value(&obj_name), gid);
}

static conf_qdisc *
conf_qdisc_pending_find(unsigned int gid, const char *if_name,
                        const char *name)
{
    ta_cfg_obj_t *obj = conf_qdisc_pending_obj(gid, if_name, name);

    return obj == NULL ? NULL : obj->user_data;
}

static void
conf_qdisc_pending_free(void *data)
{
    conf_qdisc *q = data;

    conf_qdisc_clear(q);
    free(q);
}

/**
 * Create the pending changes of a qdisc instance.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 * @param name      Instance name.
 * @param[out] q    Location for the new empty pending state.
 *
 * @return Status code.
 */
static te_errno
conf_qdisc_pending_add(unsigned int gid, const char *if_name,
                       const char *name, conf_qdisc **q)
{
    te_string obj_name = TE_STRING_INIT_STATIC(RCF_MAX_NAME * 2);
    conf_qdisc *pending = TE_ALLOC(sizeof(*pending));
    ta_cfg_obj_t *obj;
    te_errno rc;

    te_kvpair_init(&pending->params);
    te_string_append(&obj_name, "%s:%s", if_name, name);
    rc = ta_obj_add(TA_OBJ_TYPE_IF_QDISC, te_string_value(&obj_name), "",
                    gid, pending, conf_qdisc_pending_free, &obj);
    if (rc != 0)
    {
        conf_qdisc_pending_free(pending);
        return TE_RC(TE_TA_UNIX, rc);
    }

    *q = pending;
    return 0;
}

/**
 * Get the state of a qdisc instance: the pending one if the instance is
 * changed in the group, else the kernel's.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 * @param p         Parent of the instance.
 * @param[out] q    Location for the state (owned by the group).
 *
 * @return Status code.
 * @retval TE_ENOENT    The qdisc does not exist, is not being added or
 *                      is being deleted.
 */
static te_errno
conf_qdisc_state(unsigned int gid, const char *if_name, conf_qdisc_parent p,
                 const conf_qdisc **q)
{
    const conf_qdisc *pending;
    conf_qdisc_read *r;
    te_errno rc;

    pending = conf_qdisc_pending_find(gid, if_name,
                                      conf_qdisc_parent_names[p]);
    if (pending != NULL)
    {
        if (pending->del)
            return TE_RC(TE_TA_UNIX, TE_ENOENT);

        *q = pending;
        return 0;
    }

    rc = conf_qdisc_read_group(gid, if_name, &r);
    if (rc != 0)
        return rc;

    if (!r->qdisc[p].present)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    *q = &r->qdisc[p];
    return 0;
}

/* See the description in conf_qdisc.h */
te_errno
conf_qdisc_current(const ta_conf_ctx *ctx, const conf_qdisc **q)
{
    conf_qdisc_parent p;

    if (conf_qdisc_parent_parse(ta_conf_ctx_inst(ctx, "qdisc"), &p) != 0)
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    return conf_qdisc_state(ta_conf_ctx_gid(ctx),
                            ta_conf_ctx_inst(ctx, "interface"), p, q);
}

/* See the description in conf_qdisc.h */
te_errno
conf_qdisc_pending(const ta_conf_ctx *ctx, conf_qdisc **q)
{
    const char *if_name = ta_conf_ctx_inst(ctx, "interface");
    const char *name = ta_conf_ctx_inst(ctx, "qdisc");
    unsigned int gid = ta_conf_ctx_gid(ctx);
    const conf_qdisc *cur;
    conf_qdisc *pending;
    te_errno rc;

    pending = conf_qdisc_pending_find(gid, if_name, name);
    if (pending != NULL)
    {
        if (pending->del)
            return TE_RC(TE_TA_UNIX, TE_ENOENT);

        *q = pending;
        return 0;
    }

    /* Not changed in the group: this is the kernel state */
    rc = conf_qdisc_current(ctx, &cur);
    if (rc != 0)
        return rc;

    rc = conf_qdisc_pending_add(gid, if_name, name, &pending);
    if (rc != 0)
        return rc;

    /*
     * The commit uses the libnl object of a fresh dump, so the pending
     * state has none.
     */
    pending->present = cur->present;
    pending->handle = cur->handle;
    te_strlcpy(pending->kind, cur->kind, sizeof(pending->kind));
    te_kvpairs_copy(&pending->params, &cur->params);
    pending->mqprio = cur->mqprio;

    *q = pending;
    return 0;
}

static te_errno
conf_qdisc_list(const ta_conf_ctx *ctx, te_vec *names)
{
    const char *if_name = ta_conf_ctx_inst(ctx, "interface");
    unsigned int gid = ta_conf_ctx_gid(ctx);
    const conf_qdisc *q;
    conf_qdisc_read *r;
    unsigned int i;
    te_errno rc;

    rc = conf_qdisc_read_group(gid, if_name, &r);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        /* The interface is gone, there is nothing to list */
        return 0;
    }
    if (rc != 0)
        return rc;

    /* As the instances are got: with the changes of the group */
    for (i = 0; i < CONF_QDISC_PARENT_NUM; i++)
    {
        rc = conf_qdisc_state(gid, if_name, i, &q);
        if (rc == 0)
            te_vec_append_str_fmt(names, "%s", conf_qdisc_parent_names[i]);
        else if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
            return rc;
    }

    return 0;
}

static te_errno
conf_qdisc_kind_get(const ta_conf_ctx *ctx, te_string *val)
{
    const conf_qdisc *q;
    te_errno rc;

    rc = conf_qdisc_current(ctx, &q);
    if (rc != 0)
        return rc;

    te_string_append(val, "%s", q->kind);
    return 0;
}

/**
 * Set the kind of a pending state.
 *
 * @param q         Pending state.
 * @param kind      Kind.
 *
 * @return Status code.
 */
static te_errno
conf_qdisc_kind_copy(conf_qdisc *q, const char *kind)
{
    /* Checked before copying, so that a refused kind changes nothing */
    if (strlen(kind) >= sizeof(q->kind))
    {
        ERROR("Qdisc kind '%s' is too long", kind);
        return TE_RC(TE_TA_UNIX, TE_EINVAL);
    }

    te_strlcpy(q->kind, kind, sizeof(q->kind));

    return 0;
}

static te_errno
conf_qdisc_kind_set(const ta_conf_ctx *ctx, const char *value)
{
    conf_qdisc *q;
    te_errno rc;

    rc = conf_qdisc_pending(ctx, &q);
    if (rc != 0)
        return rc;

    /*
     * Only the pending kind changes: parameters are interpreted at
     * commit, so the order of the requests in a group does not matter.
     */
    return conf_qdisc_kind_copy(q, value);
}

static te_errno
conf_qdisc_handle_get(const ta_conf_ctx *ctx, te_string *val)
{
    const conf_qdisc *q;
    te_errno rc;

    /* A volatile leaf: a failure other than TE_ENOENT would stop a sync */
    rc = conf_qdisc_current(ctx, &q);
    if (rc != 0)
    {
        if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
        {
            ERROR("Failed to read the %s qdisc of %s: %r",
                  ta_conf_ctx_inst(ctx, "qdisc"),
                  ta_conf_ctx_inst(ctx, "interface"), rc);
        }
        return TE_RC(TE_TA_UNIX, TE_ENOENT);
    }

    te_string_append(val, "%x:", TC_H_MAJ(q->handle) >> 16);
    return 0;
}

static te_errno
conf_qdisc_add(const ta_conf_ctx *ctx, const char *value)
{
    const char *if_name = ta_conf_ctx_inst(ctx, "interface");
    const char *name = ta_conf_ctx_inst(ctx, "qdisc");
    unsigned int gid = ta_conf_ctx_gid(ctx);
    const conf_qdisc *cur;
    conf_qdisc_parent p;
    conf_qdisc *q;
    te_errno rc;

    rc = conf_qdisc_parent_parse(name, &p);
    if (rc != 0)
    {
        ERROR("Unknown qdisc instance '%s': only root and clsact", name);
        return rc;
    }

    if (strlen(value) >= sizeof(q->kind))
    {
        ERROR("Qdisc kind '%s' is too long", value);
        return TE_RC(TE_TA_UNIX, TE_EINVAL);
    }

    rc = conf_qdisc_current(ctx, &cur);
    if (rc == 0)
        return TE_RC(TE_TA_UNIX, TE_EEXIST);
    if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
        return rc;

    q = conf_qdisc_pending_find(gid, if_name, name);
    if (q != NULL)
    {
        /*
         * Deleted earlier in this group: start over, and replace the
         * current qdisc instead of changing it.
         */
        conf_qdisc_clear(q);
        q->fresh = true;
    }
    else
    {
        rc = conf_qdisc_pending_add(gid, if_name, name, &q);
        if (rc != 0)
            return rc;
    }

    q->present = true;
    return conf_qdisc_kind_copy(q, value);
}

static te_errno
conf_qdisc_del(const ta_conf_ctx *ctx)
{
    conf_qdisc *q;
    te_errno rc;

    rc = conf_qdisc_pending(ctx, &q);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return 0;   /* Already the default: nothing to delete */
    if (rc != 0)
        return rc;

    q->del = true;
    return 0;
}

/**
 * Get the pending parameters whose values differ from the ones of a
 * kernel qdisc. Configurator sends every parameter of a unit at its
 * commit, and those of the old kind on a kind change: the ones equal to
 * the kernel values are not changes.
 *
 * @param q             Pending state.
 * @param cur           Kernel qdisc that is changed or replaced, or
 *                      @c NULL (every parameter is a change).
 * @param[out] changed  List to add the changed parameters to.
 */
static void
conf_qdisc_params_changed(const conf_qdisc *q, const conf_qdisc *cur,
                          te_kvpair_h *changed)
{
    const te_kvpair *p;
    const char *old;

    TAILQ_FOREACH(p, &q->params, links)
    {
        old = cur == NULL ? NULL : te_kvpairs_get(&cur->params, p->key);
        if (old == NULL || strcmp(old, p->value) != 0)
            te_kvpair_push(changed, p->key, "%s", p->value);
    }
}

/**
 * Build a netem or tbf qdisc.
 *
 * @see conf_qdisc_build_fn
 */
static te_errno
conf_qdisc_build_params(const conf_qdisc *q, const char *if_name,
                        const conf_qdisc *cur, bool lenient,
                        struct rtnl_qdisc **nl)
{
    struct rtnl_qdisc *n;
    te_kvpair_h changed;
    te_errno rc = 0;

    UNUSED(if_name);

    if (cur != NULL && strcmp(cur->kind, q->kind) == 0)
    {
        /*
         * A change starts from the kernel qdisc: a new object would reset
         * the unchanged parameters. Its copy failed at the dump if NULL.
         */
        if (cur->nl == NULL)
            return TE_RC(TE_TA_UNIX, TE_ENOMEM);

        /* The clone has the kind, libnl refuses to set it again */
        n = (struct rtnl_qdisc *)nl_object_clone(OBJ_CAST(cur->nl));
        if (n == NULL)
            return TE_RC(TE_TA_UNIX, TE_ENOMEM);
    }
    else
    {
        n = rtnl_qdisc_alloc();
        if (n == NULL)
            return TE_RC(TE_TA_UNIX, TE_ENOMEM);

        rc = conf_tc_nl_error2te_errno(rtnl_tc_set_kind(TC_CAST(n),
                                                        q->kind));
    }

    if (rc == 0)
    {
        te_kvpair_init(&changed);
        conf_qdisc_params_changed(q, cur, &changed);
        rc = conf_qdisc_params_apply(q->kind, &changed, n, lenient);
        te_kvpair_fini(&changed);
    }
    if (rc != 0)
    {
        rtnl_qdisc_put(n);
        return rc;
    }

    *nl = n;
    return 0;
}

/**
 * Build a clsact qdisc. It has no parameters of its own; BPF programs are
 * linked once it exists.
 *
 * @see conf_qdisc_build_fn
 */
static te_errno
conf_qdisc_build_clsact(const conf_qdisc *q, const char *if_name,
                        const conf_qdisc *cur, bool lenient,
                        struct rtnl_qdisc **nl)
{
    struct rtnl_qdisc *n = rtnl_qdisc_alloc();
    te_errno rc;

    UNUSED(q);
    UNUSED(if_name);
    UNUSED(cur);
    UNUSED(lenient);

    if (n == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);

    rc = conf_tc_nl_error2te_errno(rtnl_tc_set_kind(TC_CAST(n), "clsact"));
    if (rc != 0)
    {
        rtnl_qdisc_put(n);
        return rc;
    }

    *nl = n;
    return 0;
}

/** Kinds the agent can create */
static const conf_qdisc_kind_ops conf_qdisc_kinds[] = {
    { "netem",  CONF_QDISC_PARENT_ROOT,   true,  conf_qdisc_build_params },
    { "tbf",    CONF_QDISC_PARENT_ROOT,   true,  conf_qdisc_build_params },
    { "mqprio", CONF_QDISC_PARENT_ROOT,   false, conf_qdisc_build_mqprio },
    { "clsact", CONF_QDISC_PARENT_CLSACT, false, conf_qdisc_build_clsact },
};

/* See the description in conf_qdisc.h */
const conf_qdisc_kind_ops *
conf_qdisc_kind_ops_find(const char *kind, conf_qdisc_parent parent)
{
    unsigned int i;

    for (i = 0; i < TE_ARRAY_LEN(conf_qdisc_kinds); i++)
    {
        if (conf_qdisc_kinds[i].parent == parent &&
            strcmp(conf_qdisc_kinds[i].name, kind) == 0)
            return &conf_qdisc_kinds[i];
    }

    return NULL;
}

/**
 * Build RTM_NEWQDISC or RTM_DELQDISC for a libnl qdisc.
 *
 * @param nl        libnl qdisc (its interface, parent and handle are set).
 * @param if_index  Interface index.
 * @param parent    Where the qdisc is.
 * @param handle    Handle of the root qdisc: 0 to have the kernel choose
 *                  one; the clsact handle is fixed.
 * @param del       Build RTM_DELQDISC instead of RTM_NEWQDISC.
 * @param flags     Netlink flags of RTM_NEWQDISC.
 * @param[out] msg  Request (to be freed by the caller).
 *
 * @return Status code (a libnl error as conf_tc_nl_error2te_errno()
 *         converts it).
 * @retval TE_EINVAL    A parameter the kind needs is missing.
 */
static te_errno
conf_qdisc_nl_msg(struct rtnl_qdisc *nl, int if_index,
                  conf_qdisc_parent parent, uint32_t handle,
                  bool del, int flags, struct nl_msg **msg)
{
    const char *kind = rtnl_tc_get_kind(TC_CAST(nl));
    int nl_rc;

    rtnl_tc_set_ifindex(TC_CAST(nl), if_index);
    if (parent == CONF_QDISC_PARENT_CLSACT)
    {
        rtnl_tc_set_parent(TC_CAST(nl), TC_H_CLSACT);
        handle = TC_H_MAKE(TC_H_CLSACT, 0);
    }
    else
    {
        rtnl_tc_set_parent(TC_CAST(nl), TC_H_ROOT);
    }
    rtnl_tc_set_handle(TC_CAST(nl), handle);

    if (del)
        nl_rc = rtnl_qdisc_build_delete_request(nl, msg);
    else
        nl_rc = rtnl_qdisc_build_add_request(nl, flags, msg);
    if (nl_rc < 0)
    {
        ERROR("Cannot build a request for a qdisc of kind '%s': %s",
              kind == NULL ? "" : kind, nl_geterror(nl_rc));
        return conf_tc_nl_error2te_errno(nl_rc);
    }

    return 0;
}

/**
 * Send RTM_NEWQDISC or RTM_DELQDISC for a libnl qdisc: see
 * conf_qdisc_nl_msg() for the parameters.
 *
 * @return Status code.
 */
static te_errno
conf_qdisc_nl_send(struct rtnl_qdisc *nl, int if_index,
                   conf_qdisc_parent parent, uint32_t handle,
                   bool del, int flags)
{
    struct nl_msg *msg = NULL;
    te_errno rc;

    rc = conf_qdisc_nl_msg(nl, if_index, parent, handle, del, flags, &msg);
    if (rc != 0)
        return rc;

    rc = conf_tc_nl_request(msg);
    nlmsg_free(msg);

    return rc;
}

/**
 * Send RTM_DELQDISC for a qdisc read from the kernel.
 *
 * @param cur       Qdisc read from the kernel.
 * @param if_index  Interface index.
 * @param parent    Where the qdisc is.
 *
 * @return Status code.
 */
static te_errno
conf_qdisc_nl_del(const conf_qdisc *cur, int if_index,
                  conf_qdisc_parent parent)
{
    struct rtnl_qdisc *nl;
    te_errno rc;

    /* A clone keeps the dump object, the request needs only the ids */
    if (cur->nl != NULL)
        nl = (struct rtnl_qdisc *)nl_object_clone(OBJ_CAST(cur->nl));
    else
        nl = rtnl_qdisc_alloc();
    if (nl == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);

    rc = conf_qdisc_nl_send(nl, if_index, parent, cur->handle, true, 0);
    rtnl_qdisc_put(nl);

    return rc;
}

/**
 * Build a request to re-create a qdisc read from the kernel, to put it
 * back if its replacement is refused.
 *
 * @param[in] cur      Qdisc read from the kernel.
 * @param[in] if_name  Interface name.
 *
 * @return libnl qdisc, or @c NULL if it cannot be re-created.
 */
static struct rtnl_qdisc *
conf_qdisc_restore_build(const conf_qdisc *cur, const char *if_name)
{
    struct rtnl_qdisc *nl = NULL;

    /* The libnl object of a dumped mqprio has wrong rates */
    if (strcmp(cur->kind, "mqprio") == 0)
    {
        if (conf_qdisc_mqprio_restore_build(cur, if_name, &nl) != 0)
            return NULL;
        return nl;
    }

    if (cur->nl == NULL)
        return NULL;

    return (struct rtnl_qdisc *)nl_object_clone(OBJ_CAST(cur->nl));
}

/**
 * Apply the pending changes of a qdisc instance: one qdisc request (two
 * for a replacement, three if it is refused and the previous qdisc is put
 * back), plus the BPF links of clsact.
 */
static te_errno
conf_qdisc_commit(const ta_conf_ctx *ctx)
{
    const char *if_name = ta_conf_ctx_inst(ctx, "interface");
    const char *name = ta_conf_ctx_inst(ctx, "qdisc");
    unsigned int gid = ta_conf_ctx_gid(ctx);
    const conf_qdisc_kind_ops *ops;
    struct rtnl_qdisc *nl = NULL;
    struct rtnl_qdisc *old = NULL;
    struct nl_msg *msg = NULL;
    struct nl_msg *old_msg = NULL;
    const conf_qdisc *cur = NULL;
    const conf_qdisc *base;
    te_kvpair_h changed;
    conf_qdisc_read *r;
    conf_qdisc_parent p;
    ta_cfg_obj_t *obj;
    conf_qdisc *q;
    bool lenient;
    int if_index;
    te_errno rc;

    q = conf_qdisc_pending_find(gid, if_name, name);
    if (q == NULL)
        return 0;   /* Nothing is changed in the group */

    te_kvpair_init(&changed);

    rc = conf_qdisc_parent_parse(name, &p);
    if (rc != 0)
        goto out;

    if_index = conf_net_if_wrapper_if_nametoindex(if_name);
    if (if_index <= 0)
    {
        rc = TE_RC(TE_TA_UNIX, TE_ENOENT);
        goto out;
    }

    /* The kernel state now, not the one read earlier in the group */
    conf_qdisc_read_invalidate(gid, if_name);
    rc = conf_qdisc_read_group(gid, if_name, &r);
    if (rc != 0)
        goto out;
    if (r->qdisc[p].present)
        cur = &r->qdisc[p];

    if (q->del)
    {
        /* Nothing to delete if it is the kernel default already */
        if (cur != NULL)
        {
            /* The qdisc owns the filters: unlink the programs first */
            if (p == CONF_QDISC_PARENT_CLSACT)
                conf_qdisc_clsact_unlink_all(if_name);
            rc = conf_qdisc_nl_del(cur, if_index, p);
        }
        goto out;
    }

    /* A qdisc added after a delete in the group is not a change of cur */
    base = q->fresh ? NULL : cur;
    conf_qdisc_params_changed(q, base, &changed);

    /*
     * Configurator sends every leaf of the unit at its commit: an
     * unchanged qdisc, even of a kind the agent cannot create, is left
     * alone. The mqprio leaves count for an mqprio qdisc only.
     */
    if (base != NULL && strcmp(base->kind, q->kind) == 0 &&
        TAILQ_EMPTY(&changed) &&
        (strcmp(q->kind, "mqprio") != 0 ||
         conf_qdisc_mqprio_equal(&base->mqprio, &q->mqprio)))
        goto out;

    ops = conf_qdisc_kind_ops_find(q->kind, p);
    if (ops == NULL)
    {
        ERROR("Cannot create or change a qdisc of kind '%s' at %s of %s",
              q->kind, name, if_name);
        rc = TE_RC(TE_TA_UNIX, q->kind[0] == '\0' ? TE_EINVAL :
                                                     TE_EOPNOTSUPP);
        goto out;
    }

    /* clsact itself has nothing to change: only its BPF links */
    if (p == CONF_QDISC_PARENT_CLSACT && base != NULL &&
        strcmp(base->kind, q->kind) == 0)
        goto links;

    /* Leftover parameters of the old kind are expected on a kind switch */
    lenient = base != NULL && strcmp(base->kind, q->kind) != 0;
    rc = ops->build(q, if_name, base, lenient, &nl);
    if (rc != 0)
        goto out;

    if (base != NULL && ops->can_change && strcmp(base->kind, q->kind) == 0)
    {
        rc = conf_qdisc_nl_send(nl, if_index, p, base->handle, false,
                                NLM_F_REPLACE);
        goto out;
    }

    /*
     * No change in place: delete the current qdisc, create the new one,
     * and put the previous one back if the new one is refused. The
     * requests are built first, so that a qdisc libnl cannot build a
     * request for (e.g. tbf without rate) leaves the kernel as it is.
     */
    rc = conf_qdisc_nl_msg(nl, if_index, p, 0, false,
                           NLM_F_CREATE | NLM_F_EXCL, &msg);
    if (rc != 0)
        goto out;

    if (cur != NULL)
    {
        old = conf_qdisc_restore_build(cur, if_name);
        if (old == NULL ||
            conf_qdisc_nl_msg(old, if_index, p, 0, false,
                              NLM_F_CREATE | NLM_F_EXCL, &old_msg) != 0)
        {
            WARN("The previous %s qdisc of %s cannot be restored if its "
                 "replacement is refused", name, if_name);
        }

        if (p == CONF_QDISC_PARENT_CLSACT)
            conf_qdisc_clsact_unlink_all(if_name);
        rc = conf_qdisc_nl_del(cur, if_index, p);
        if (rc != 0)
            goto out;
    }

    rc = conf_tc_nl_request(msg);
    if (rc != 0)
    {
        te_errno rc_back;

        if (cur == NULL)
            goto out;

        if (old_msg == NULL)
        {
            ERROR("The previous %s qdisc of %s is deleted and cannot be "
                  "restored", name, if_name);
            goto out;
        }

        rc_back = conf_tc_nl_request(old_msg);
        if (rc_back != 0)
        {
            ERROR("Failed to restore the previous %s qdisc of %s: %r",
                  name, if_name, rc_back);
        }
        goto out;
    }

links:
    if (p == CONF_QDISC_PARENT_CLSACT)
        rc = conf_qdisc_clsact_apply(if_name, &changed);

out:
    te_kvpair_fini(&changed);
    if (msg != NULL)
        nlmsg_free(msg);
    if (old_msg != NULL)
        nlmsg_free(old_msg);
    if (nl != NULL)
        rtnl_qdisc_put(nl);
    if (old != NULL)
        rtnl_qdisc_put(old);

    /* Found again: adding the read cache may have moved the objects */
    obj = conf_qdisc_pending_obj(gid, if_name, name);
    if (obj != NULL)
        ta_obj_free(obj);
    conf_qdisc_read_invalidate(gid, if_name);

    return rc;
}

/*
 * The parameters and mqprio change the pending state of the qdisc
 * instance like its value does, so they are in its tree, under its
 * commit. Their handlers are in conf_qdisc_params.c and
 * conf_qdisc_mqprio.c.
 */
static const ta_conf_node *const node_tc =
    TA_CONF_NA("tc",
        TA_CONF_COLL_STR_RW_COMMIT("qdisc", conf_qdisc_kind_get,
                                   conf_qdisc_kind_set, conf_qdisc_add,
                                   conf_qdisc_del, conf_qdisc_list,
                                   conf_qdisc_commit,
            TA_CONF_RO_STR("handle", conf_qdisc_handle_get),
            TA_CONF_COLL_STR_RW("param", conf_qdisc_param_get,
                                conf_qdisc_param_set, conf_qdisc_param_add,
                                conf_qdisc_param_del,
                                conf_qdisc_param_list),
            TA_CONF_LIST("mqprio", conf_qdisc_mqprio_list,
                TA_CONF_RW_BOOL("hw", conf_qdisc_mqprio_hw_get,
                                conf_qdisc_mqprio_hw_set),
                TA_CONF_RW_ENUM("mode", conf_qdisc_mqprio_mode_map,
                                conf_qdisc_mqprio_mode_get,
                                conf_qdisc_mqprio_mode_set),
                TA_CONF_RW_ENUM("shaper", conf_qdisc_mqprio_shaper_map,
                                conf_qdisc_mqprio_shaper_get,
                                conf_qdisc_mqprio_shaper_set),
                TA_CONF_RW_UINT8("num_tc", conf_qdisc_mqprio_num_tc_get,
                                 conf_qdisc_mqprio_num_tc_set),
                TA_CONF_RW_BOOL("send_min_rate",
                                conf_qdisc_mqprio_send_min_rate_get,
                                conf_qdisc_mqprio_send_min_rate_set),
                TA_CONF_RW_BOOL("send_max_rate",
                                conf_qdisc_mqprio_send_max_rate_get,
                                conf_qdisc_mqprio_send_max_rate_set),
                TA_CONF_RW_COLL_UINT8("map", conf_qdisc_mqprio_map_get,
                                      conf_qdisc_mqprio_map_set,
                                      conf_qdisc_mqprio_index_list),
                TA_CONF_LIST("tc", conf_qdisc_mqprio_index_list,
                    TA_CONF_RW_UINT16("count",
                                      conf_qdisc_mqprio_tc_count_get,
                                      conf_qdisc_mqprio_tc_count_set),
                    TA_CONF_RW_UINT16("offset",
                                      conf_qdisc_mqprio_tc_offset_get,
                                      conf_qdisc_mqprio_tc_offset_set),
                    TA_CONF_RW_UINT64("min_rate",
                                      conf_qdisc_mqprio_tc_min_rate_get,
                                      conf_qdisc_mqprio_tc_min_rate_set),
                    TA_CONF_RW_UINT64("max_rate",
                                      conf_qdisc_mqprio_tc_max_rate_get,
                                      conf_qdisc_mqprio_tc_max_rate_set)))));

/* See the description in conf_qdisc.h */
te_errno
conf_qdisc_init(void)
{
    te_errno rc;

    rc = ta_conf_register("/agent/interface", node_tc);
    if (rc != 0)
        return TE_RC(TE_TA_UNIX, rc);

    return 0;
}
