/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Queuing Discipline configuration
 *
 * Queuing Discipline configuration: the root and clsact qdisc instances
 * of an interface.
 *
 * Copyright (C) 2004-2022 OKTET Labs Ltd. All rights reserved.
 */

#define TE_LGR_USER     "TAPI CFG qdisc"

#include "conf_api.h"
#include "logger_api.h"
#include "tapi_cfg.h"
#include "te_str.h"

#include "tapi_cfg_qdisc.h"

/** Name of the root qdisc instance */
#define QDISC_ROOT      "root"

/** Name of the clsact qdisc instance */
#define QDISC_CLSACT    "clsact"

/** OID format of a parameter of a qdisc instance */
#define QDISC_PARAM_FMT TAPI_CFG_QDISC_FMT "/param:%s"

/** OID format of the tc subtree of an interface */
#define QDISC_TC_FMT    "/agent:%s/interface:%s/tc:"

/** State of a qdisc instance */
typedef enum tapi_cfg_qdisc_state {
    /** No instance */
    TAPI_CFG_QDISC_ABSENT,
    /**
     * Added locally by tapi_cfg_qdisc_set_kind() and not enabled yet: it
     * exists only in the Configurator database
     */
    TAPI_CFG_QDISC_PENDING,
    /** Committed */
    TAPI_CFG_QDISC_ENABLED,
} tapi_cfg_qdisc_state;

/**
 * Get the state of a qdisc instance. Configurator serves the requests
 * made here while a local command sequence is open, and none of them
 * changes its database.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  name     Instance name.
 * @param[out] state    State of the instance.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_state_get(const char *ta, const char *if_name,
                         const char *name, tapi_cfg_qdisc_state *state)
{
    cfg_handle handle;
    bool local;
    te_errno rc;

    rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_FMT, ta, if_name, name);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        *state = TAPI_CFG_QDISC_ABSENT;
        return 0;
    }
    if (rc != 0)
        return rc;

    rc = cfg_instance_is_local(handle, &local);
    if (rc != 0)
        return rc;

    *state = local ? TAPI_CFG_QDISC_PENDING : TAPI_CFG_QDISC_ENABLED;
    return 0;
}

/**
 * Get the states of the root and the clsact qdisc instances.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] root     State of the root qdisc instance.
 * @param[out] clsact   State of the clsact qdisc instance.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_states_get(const char *ta, const char *if_name,
                          tapi_cfg_qdisc_state *root,
                          tapi_cfg_qdisc_state *clsact)
{
    te_errno rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_ROOT, root);
    if (rc != 0)
        return rc;

    return tapi_cfg_qdisc_state_get(ta, if_name, QDISC_CLSACT, clsact);
}

/**
 * Synchronize the tc subtree of an interface, unless a qdisc instance is
 * pending: a synchronization would drop it, and nothing of it is in the
 * kernel.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param what      What is refused, for the log.
 *
 * @return Status code.
 * @retval TE_EBUSY A qdisc instance is pending.
 */
static te_errno
tapi_cfg_qdisc_tc_sync(const char *ta, const char *if_name, const char *what)
{
    tapi_cfg_qdisc_state root;
    tapi_cfg_qdisc_state clsact;
    te_errno rc;

    rc = tapi_cfg_qdisc_states_get(ta, if_name, &root, &clsact);
    if (rc != 0)
        return rc;

    if (root == TAPI_CFG_QDISC_PENDING || clsact == TAPI_CFG_QDISC_PENDING)
    {
        ERROR("Cannot %s: the %s qdisc of %s on %s is not enabled yet",
              what, root == TAPI_CFG_QDISC_PENDING ? QDISC_ROOT : QDISC_CLSACT,
              if_name, ta);
        return TE_RC(TE_TAPI, TE_EBUSY);
    }

    return cfg_synchronize_fmt(true, QDISC_TC_FMT, ta, if_name);
}

/**
 * Find the qdisc instance the functions of the earlier TAPI work on: the
 * pending one; otherwise clsact if it exists and the root qdisc does not;
 * otherwise the root qdisc. Unless an instance is pending, the tc subtree
 * is synchronized first if @p sync is @c true.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  sync     Whether to synchronize the tc subtree.
 * @param[out] name     Name of the instance.
 * @param[out] state    State of the instance.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_old_get(const char *ta, const char *if_name, bool sync,
                       const char **name, tapi_cfg_qdisc_state *state)
{
    tapi_cfg_qdisc_state root;
    tapi_cfg_qdisc_state clsact;
    te_errno rc;

    rc = tapi_cfg_qdisc_states_get(ta, if_name, &root, &clsact);
    if (rc != 0)
        return rc;

    if (sync && root != TAPI_CFG_QDISC_PENDING &&
        clsact != TAPI_CFG_QDISC_PENDING)
    {
        rc = cfg_synchronize_fmt(true, QDISC_TC_FMT, ta, if_name);
        if (rc != 0)
            return rc;

        rc = tapi_cfg_qdisc_states_get(ta, if_name, &root, &clsact);
        if (rc != 0)
            return rc;
    }

    if (root != TAPI_CFG_QDISC_PENDING &&
        (clsact == TAPI_CFG_QDISC_PENDING ||
         (root == TAPI_CFG_QDISC_ABSENT && clsact != TAPI_CFG_QDISC_ABSENT)))
    {
        *name = QDISC_CLSACT;
        *state = clsact;
    }
    else
    {
        *name = QDISC_ROOT;
        *state = root;
    }

    return 0;
}

/**
 * Find the qdisc instance the earlier TAPI works on, synchronizing the
 * tc subtree first, and refuse a pending or absent one.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  what     What is refused, for the log.
 * @param[out] name     Name of the instance.
 *
 * @return Status code.
 * @retval TE_EBUSY     The instance is pending.
 * @retval TE_ENOENT    There is no instance.
 */
static te_errno
tapi_cfg_qdisc_old_get_enabled(const char *ta, const char *if_name,
                               const char *what, const char **name)
{
    tapi_cfg_qdisc_state state;
    te_errno rc;

    rc = tapi_cfg_qdisc_old_get(ta, if_name, true, name, &state);
    if (rc != 0)
        return rc;

    switch (state)
    {
        case TAPI_CFG_QDISC_ABSENT:
            ERROR("Cannot %s: there is no qdisc on %s on %s",
                  what, if_name, ta);
            return TE_RC(TE_TAPI, TE_ENOENT);

        case TAPI_CFG_QDISC_PENDING:
            ERROR("Cannot %s: the %s qdisc of %s on %s is not enabled yet",
                  what, *name, if_name, ta);
            return TE_RC(TE_TAPI, TE_EBUSY);

        case TAPI_CFG_QDISC_ENABLED:
            return 0;
    }

    return TE_RC(TE_TAPI, TE_EINVAL);
}

/**
 * Delete a qdisc instance with one request: the agent unlinks the BPF
 * programs of clsact itself, and Configurator drops the subtree from its
 * database. The parameters are not deleted first: the agent lists every
 * parameter of the kind, so a rollback of the dynamic history could not
 * add them back after re-creating the qdisc. Deleting the read-only
 * leaves would make Configurator log an error for each.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param name      Instance name.
 *
 * @return Status code.
 * @retval 0        Success, also when there is no instance.
 */
static te_errno
tapi_cfg_qdisc_inst_del(const char *ta, const char *if_name,
                        const char *name)
{
    cfg_handle handle;
    te_errno rc;

    rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_FMT, ta, if_name, name);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return 0;
    if (rc != 0)
        return rc;

    return cfg_del_instance(handle, false);
}

/**
 * Add or set a parameter of a committed qdisc instance at once: the
 * agent commits the qdisc. While a local command sequence is open,
 * Configurator refuses it with @c TE_EACCES and changes nothing.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param name      Instance name.
 * @param param     Parameter name.
 * @param value     Parameter value.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_param_set(const char *ta, const char *if_name,
                         const char *name, const char *param,
                         const char *value)
{
    cfg_handle handle;
    te_errno rc;

    rc = cfg_find_fmt(&handle, QDISC_PARAM_FMT, ta, if_name, name, param);
    if (rc == 0)
        return cfg_set_instance(handle, CFG_VAL(STRING, value));
    if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
        return rc;

    return cfg_add_instance_fmt(NULL, CFG_VAL(STRING, value),
                                QDISC_PARAM_FMT, ta, if_name, name, param);
}

/**
 * Add or set a parameter of a pending qdisc instance locally: enabling
 * sends it with the qdisc. The parameter is looked up by a pattern: a
 * lookup by name under a locally added instance would add an empty one.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param name      Instance name.
 * @param param     Parameter name.
 * @param value     Parameter value.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_param_set_local(const char *ta, const char *if_name,
                               const char *name, const char *param,
                               const char *value)
{
    cfg_handle *handles = NULL;
    unsigned int num = 0;
    te_errno rc;

    rc = cfg_find_pattern_fmt(&num, &handles, QDISC_PARAM_FMT,
                              ta, if_name, name, param);
    if (rc != 0)
        return rc;

    if (num > 0)
    {
        rc = cfg_set_instance_local(handles[0], CFG_VAL(STRING, value));
        free(handles);
        return rc;
    }

    return cfg_add_instance_local_fmt(NULL, CFG_VAL(STRING, value),
                                      QDISC_PARAM_FMT,
                                      ta, if_name, name, param);
}

/**
 * Get the kind of a committed qdisc instance.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  name     Instance name.
 * @param[out] kind     Kind of the instance: @c TAPI_CFG_QDISC_KIND_OTHER
 *                      for a kind this TAPI does not know.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_qdisc_inst_get_kind(const char *ta, const char *if_name,
                             const char *name, tapi_cfg_qdisc_kind_t *kind)
{
    char *kind_str = NULL;
    te_errno rc;

    rc = cfg_get_instance_string_fmt(&kind_str, TAPI_CFG_QDISC_FMT,
                                     ta, if_name, name);
    if (rc != 0)
        return rc;

    *kind = tapi_cfg_qdisc_str2kind(kind_str);
    if (*kind == TAPI_CFG_QDISC_KIND_UNKNOWN)
        *kind = TAPI_CFG_QDISC_KIND_OTHER;
    free(kind_str);

    return 0;
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_sync(const char *ta, const char *if_name)
{
    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    return tapi_cfg_qdisc_tc_sync(ta, if_name, "synchronize qdiscs");
}

static const char *kinds[] = {
    [TAPI_CFG_QDISC_KIND_NETEM] = "netem",
    [TAPI_CFG_QDISC_KIND_TBF] = "tbf",
    [TAPI_CFG_QDISC_KIND_CLSACT] = "clsact",
    [TAPI_CFG_QDISC_KIND_MQPRIO] = "mqprio",
};

/* See description in tapi_cfg_qdisc.h */
const char *
tapi_cfg_qdisc_kind2str(tapi_cfg_qdisc_kind_t kind)
{
    if (kind >= 0 && kind < TE_ARRAY_LEN(kinds))
        return kinds[kind];

    return NULL;
}

/* See description in tapi_cfg_qdisc.h */
tapi_cfg_qdisc_kind_t
tapi_cfg_qdisc_str2kind(const char *string)
{
    size_t kind;

    if (string == NULL)
        return TAPI_CFG_QDISC_KIND_UNKNOWN;

    for (kind = 0; kind < TE_ARRAY_LEN(kinds); kind++)
        if (kinds[kind] != NULL && strcmp(kinds[kind], string) == 0)
            return (tapi_cfg_qdisc_kind_t)kind;

    return TAPI_CFG_QDISC_KIND_UNKNOWN;
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_get_kind(const char *ta, const char *if_name,
                             tapi_cfg_qdisc_kind_t *kind)
{
    tapi_cfg_qdisc_state state;
    te_errno rc;

    if (ta == NULL || if_name == NULL || kind == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "get the kind of the root qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_ROOT, &state);
    if (rc != 0)
        return rc;

    if (state == TAPI_CFG_QDISC_ABSENT)
    {
        *kind = TAPI_CFG_QDISC_KIND_DEFAULT;
        return 0;
    }

    return tapi_cfg_qdisc_inst_get_kind(ta, if_name, QDISC_ROOT, kind);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_get_handle(const char *ta, const char *if_name,
                               char **handle)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || handle == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name,
                                "get the handle of the root qdisc");
    if (rc != 0)
        return rc;

    return cfg_get_instance_string_fmt(handle,
                                       TAPI_CFG_QDISC_ROOT_FMT "/handle:",
                                       ta, if_name);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_add(const char *ta, const char *if_name,
                        tapi_cfg_qdisc_kind_t kind,
                        const te_kvpair_h *params)
{
    const char *kind_str = tapi_cfg_qdisc_kind2str(kind);
    tapi_cfg_qdisc_state state;
    const te_kvpair *p;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    if (kind_str == NULL || kind == TAPI_CFG_QDISC_KIND_CLSACT)
    {
        ERROR("%s(): kind %d is not a kind of a root qdisc",
              __func__, kind);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }
    if (kind == TAPI_CFG_QDISC_KIND_MQPRIO)
    {
        ERROR("mqprio needs its configuration: use tapi_cfg_mqprio_add()");
        return TE_RC(TE_TAPI, TE_EOPNOTSUPP);
    }

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "add the root qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_ROOT, &state);
    if (rc != 0)
        return rc;

    if (state != TAPI_CFG_QDISC_ABSENT)
    {
        ERROR("Cannot add the root qdisc of %s on %s: it exists",
              if_name, ta);
        return TE_RC(TE_TAPI, TE_EEXIST);
    }

    /*
     * A failed local addition makes Configurator roll back the local
     * command sequence, so nothing is left of a failed call.
     */
    rc = cfg_add_instance_local_fmt(NULL, CFG_VAL(STRING, kind_str),
                                    TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
    if (rc != 0)
        return rc;

    if (params != NULL)
    {
        TAILQ_FOREACH(p, params, links)
        {
            rc = cfg_add_instance_local_fmt(NULL, CFG_VAL(STRING, p->value),
                                            TAPI_CFG_QDISC_PARAM_FMT,
                                            ta, if_name, p->key);
            if (rc != 0)
                return rc;
        }
    }

    return cfg_commit_fmt(TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_del(const char *ta, const char *if_name)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "delete the root qdisc");
    if (rc != 0)
        return rc;

    return tapi_cfg_qdisc_inst_del(ta, if_name, QDISC_ROOT);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_get_param(const char *ta, const char *if_name,
                              const char *param, char **value)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || param == NULL || value == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name,
                                "get a parameter of the root qdisc");
    if (rc != 0)
        return rc;

    return cfg_get_instance_string_fmt(value, TAPI_CFG_QDISC_PARAM_FMT,
                                       ta, if_name, param);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_root_set_param(const char *ta, const char *if_name,
                              const char *param, const char *value)
{
    tapi_cfg_qdisc_state state;
    te_errno rc;

    if (ta == NULL || if_name == NULL || param == NULL || value == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name,
                                "set a parameter of the root qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_ROOT, &state);
    if (rc != 0)
        return rc;

    if (state == TAPI_CFG_QDISC_ABSENT)
    {
        ERROR("Cannot set '%s' of the root qdisc of %s on %s: there is no "
              "root qdisc", param, if_name, ta);
        return TE_RC(TE_TAPI, TE_ENOENT);
    }

    return tapi_cfg_qdisc_param_set(ta, if_name, QDISC_ROOT, param, value);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_clsact_add(const char *ta, const char *if_name)
{
    const char *clsact = tapi_cfg_qdisc_kind2str(TAPI_CFG_QDISC_KIND_CLSACT);
    tapi_cfg_qdisc_state state;
    char *kind_str = NULL;
    bool same;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "add the clsact qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_CLSACT, &state);
    if (rc != 0)
        return rc;

    if (state == TAPI_CFG_QDISC_ABSENT)
    {
        return cfg_add_instance_fmt(NULL, CFG_VAL(STRING, clsact),
                                    TAPI_CFG_QDISC_CLSACT_FMT, ta, if_name);
    }

    /* A legacy ingress qdisc is listed as the clsact instance */
    rc = cfg_get_instance_string_fmt(&kind_str, TAPI_CFG_QDISC_CLSACT_FMT,
                                     ta, if_name);
    if (rc != 0)
        return rc;

    same = strcmp(kind_str, clsact) == 0;
    free(kind_str);
    if (same)
        return 0;

    return cfg_set_instance_fmt(CFG_VAL(STRING, clsact),
                                TAPI_CFG_QDISC_CLSACT_FMT, ta, if_name);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_clsact_del(const char *ta, const char *if_name)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "delete the clsact qdisc");
    if (rc != 0)
        return rc;

    return tapi_cfg_qdisc_inst_del(ta, if_name, QDISC_CLSACT);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_clsact_is_present(const char *ta, const char *if_name,
                                 bool *present)
{
    tapi_cfg_qdisc_state state;
    te_errno rc;

    if (ta == NULL || if_name == NULL || present == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name,
                                "check the clsact qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_CLSACT, &state);
    if (rc != 0)
        return rc;

    *present = (state != TAPI_CFG_QDISC_ABSENT);
    return 0;
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_clsact_set_param(const char *ta, const char *if_name,
                                const char *param, const char *value)
{
    tapi_cfg_qdisc_state state;
    te_errno rc;

    if (ta == NULL || if_name == NULL || param == NULL || value == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name,
                                "set a parameter of the clsact qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, QDISC_CLSACT, &state);
    if (rc != 0)
        return rc;

    if (state == TAPI_CFG_QDISC_ABSENT)
    {
        /* Nothing is linked when there is no clsact: unlinking is a no-op */
        if (value[0] == '\0')
            return 0;

        ERROR("Cannot set '%s' of the clsact qdisc of %s on %s: there is "
              "no clsact qdisc", param, if_name, ta);
        return TE_RC(TE_TAPI, TE_ENOENT);
    }

    /* Each request runs the clsact commit, which applies the BPF link */
    return tapi_cfg_qdisc_param_set(ta, if_name, QDISC_CLSACT,
                                    param, value);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_get_enabled(const char *ta, const char *if_name,
                           bool *enabled)
{
    tapi_cfg_qdisc_state state;
    const char *name;
    te_errno rc;

    if (ta == NULL || if_name == NULL || enabled == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_old_get(ta, if_name, true, &name, &state);
    if (rc != 0)
        return rc;

    *enabled = (state == TAPI_CFG_QDISC_ENABLED);
    return 0;
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_set_enabled(const char *ta, const char *if_name,
                           bool enabled)
{
    tapi_cfg_qdisc_state state;
    const char *name;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_old_get(ta, if_name, true, &name, &state);
    if (rc != 0)
        return rc;

    switch (state)
    {
        case TAPI_CFG_QDISC_ABSENT:
            if (!enabled)
                return 0;
            ERROR("Cannot enable the qdisc of %s on %s: set its kind first",
                  if_name, ta);
            return TE_RC(TE_TAPI, TE_ENOENT);

        case TAPI_CFG_QDISC_PENDING:
            if (enabled)
            {
                return cfg_commit_fmt(TAPI_CFG_QDISC_FMT,
                                      ta, if_name, name);
            }
            ERROR("Cannot disable the %s qdisc of %s on %s: it is not "
                  "enabled yet", name, if_name, ta);
            return TE_RC(TE_TAPI, TE_EBUSY);

        case TAPI_CFG_QDISC_ENABLED:
            if (enabled)
                return 0;
            return tapi_cfg_qdisc_inst_del(ta, if_name, name);
    }

    return TE_RC(TE_TAPI, TE_EINVAL);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_set_kind(const char *ta, const char *if_name,
                        tapi_cfg_qdisc_kind_t kind)
{
    const char *kind_str = tapi_cfg_qdisc_kind2str(kind);
    const char *name = kind == TAPI_CFG_QDISC_KIND_CLSACT ?
                       QDISC_CLSACT : QDISC_ROOT;
    tapi_cfg_qdisc_state state;
    char *old_kind = NULL;
    bool same;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    if (kind_str == NULL)
    {
        ERROR("Unknown kind='%d'", kind);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }
    if (kind == TAPI_CFG_QDISC_KIND_MQPRIO)
    {
        ERROR("mqprio needs its configuration: use tapi_cfg_mqprio_add() "
              "or tapi_cfg_mqprio_set()");
        return TE_RC(TE_TAPI, TE_EOPNOTSUPP);
    }

    rc = tapi_cfg_qdisc_tc_sync(ta, if_name, "set the kind of a qdisc");
    if (rc != 0)
        return rc;

    rc = tapi_cfg_qdisc_state_get(ta, if_name, name, &state);
    if (rc != 0)
        return rc;

    if (state == TAPI_CFG_QDISC_ABSENT)
    {
        /* Pending until enabled; the parameters set meanwhile are queued */
        return cfg_add_instance_local_fmt(NULL, CFG_VAL(STRING, kind_str),
                                          TAPI_CFG_QDISC_FMT,
                                          ta, if_name, name);
    }

    rc = cfg_get_instance_string_fmt(&old_kind, TAPI_CFG_QDISC_FMT,
                                     ta, if_name, name);
    if (rc != 0)
        return rc;

    same = strcmp(old_kind, kind_str) == 0;
    free(old_kind);
    if (same)
        return 0;

    /* The agent replaces the qdisc with one of the new kind at once */
    return cfg_set_instance_fmt(CFG_VAL(STRING, kind_str),
                                TAPI_CFG_QDISC_FMT, ta, if_name, name);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_get_kind(const char *ta, const char *if_name,
                        tapi_cfg_qdisc_kind_t *kind)
{
    tapi_cfg_qdisc_kind_t k;
    char *kind_str = NULL;
    const char *name;
    te_errno rc;

    if (ta == NULL || if_name == NULL || kind == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_old_get_enabled(ta, if_name, "get the qdisc kind",
                                        &name);
    if (rc != 0)
        return rc;

    rc = cfg_get_instance_string_fmt(&kind_str, TAPI_CFG_QDISC_FMT,
                                     ta, if_name, name);
    if (rc != 0)
    {
        ERROR("Failed to get kind of qdisc on %s Agent, rc=%r", ta, rc);
        return rc;
    }

    if ((k = tapi_cfg_qdisc_str2kind(kind_str)) == TAPI_CFG_QDISC_KIND_UNKNOWN)
    {
        ERROR("The %s qdisc of %s on %s has kind '%s' this TAPI does not "
              "know", name, if_name, ta, kind_str);
        rc = TE_RC(TE_TAPI, TE_EINVAL);
    }
    else
    {
        *kind = k;
    }

    free(kind_str);
    return rc;
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_get_param(const char *ta, const char *if_name,
                         const char *param, char **value)
{
    const char *name;
    te_errno rc;

    if (ta == NULL || if_name == NULL || param == NULL || value == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_old_get_enabled(ta, if_name,
                                        "get a qdisc parameter", &name);
    if (rc != 0)
        return rc;

    return cfg_get_instance_string_fmt(value, QDISC_PARAM_FMT,
                                       ta, if_name, name, param);
}

/* See description in tapi_cfg_qdisc.h */
te_errno
tapi_cfg_qdisc_set_param(const char *ta, const char *if_name,
                         const char *param, const char *value)
{
    tapi_cfg_qdisc_state state;
    const char *name;
    te_errno rc;

    if (ta == NULL || if_name == NULL || param == NULL || value == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_qdisc_old_get(ta, if_name, true, &name, &state);
    if (rc != 0)
        return rc;

    switch (state)
    {
        case TAPI_CFG_QDISC_ABSENT:
            ERROR("Cannot set '%s' of the qdisc of %s on %s: set its kind "
                  "first", param, if_name, ta);
            return TE_RC(TE_TAPI, TE_ENOENT);

        case TAPI_CFG_QDISC_PENDING:
            return tapi_cfg_qdisc_param_set_local(ta, if_name, name,
                                                  param, value);

        case TAPI_CFG_QDISC_ENABLED:
            return tapi_cfg_qdisc_param_set(ta, if_name, name,
                                            param, value);
    }

    return TE_RC(TE_TAPI, TE_EINVAL);
}
