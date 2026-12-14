/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief mqprio qdisc configuration
 *
 * Implementation of the mqprio TAPI.
 */

#define TE_LGR_USER     "TAPI CFG mqprio"

#include "te_config.h"
#include "te_defs.h"
#include "te_enum.h"
#include "logger_api.h"
#include "conf_api.h"
#include "tapi_cfg_qdisc.h"
#include "tapi_cfg_ets.h"
#include "tapi_cfg_mqprio.h"

/** OID format of the mqprio node of the root qdisc */
#define MQPRIO_FMT TAPI_CFG_QDISC_ROOT_FMT "/mqprio:"

/** Object of the mqprio node, registered by doc/cm/cm_tc.yml */
#define MQPRIO_OBJ "/agent/interface/tc/qdisc/mqprio"

/** OID format of the tc node of an interface */
#define MQPRIO_TC_FMT "/agent:%s/interface:%s/tc:"

/** Return the status of an expression if it is not zero */
#define MQPRIO_RC(expr_) \
    do {                                    \
        te_errno rc_ = (expr_);             \
                                            \
        if (rc_ != 0)                       \
            return rc_;                     \
    } while (0)

static const te_enum_map tapi_cfg_mqprio_mode_map[] = {
    { .name = "", .value = TAPI_CFG_MQPRIO_MODE_NONE },
    { .name = "dcb", .value = TAPI_CFG_MQPRIO_MODE_DCB },
    { .name = "channel", .value = TAPI_CFG_MQPRIO_MODE_CHANNEL },
    TE_ENUM_MAP_END
};

static const te_enum_map tapi_cfg_mqprio_shaper_map[] = {
    { .name = "", .value = TAPI_CFG_MQPRIO_SHAPER_NONE },
    { .name = "dcb", .value = TAPI_CFG_MQPRIO_SHAPER_DCB },
    { .name = "bw_rlimit", .value = TAPI_CFG_MQPRIO_SHAPER_BW_RLIMIT },
    TE_ENUM_MAP_END
};

/**
 * Check a configuration against the rules the agent applies at commit
 * (see @c doc/cm/cm_tc.yml), before anything is changed in the
 * Configurator database, so that a configuration the agent would refuse
 * changes nothing.
 *
 * @param cfg       Configuration.
 *
 * @return Status code.
 * @retval TE_EINVAL    @p cfg is @c NULL, has an unknown mode or shaper,
 *                      or breaks a rule (logged).
 */
static te_errno
tapi_cfg_mqprio_check(const tapi_cfg_mqprio *cfg)
{
    bool rates;
    unsigned int i;

    if (cfg == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    if (te_enum_map_from_any_value(tapi_cfg_mqprio_mode_map, cfg->mode,
                                   NULL) == NULL ||
        te_enum_map_from_any_value(tapi_cfg_mqprio_shaper_map, cfg->shaper,
                                   NULL) == NULL)
    {
        ERROR("Invalid mqprio configuration: unknown mode %d or shaper %d",
              cfg->mode, cfg->shaper);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    if (cfg->num_tc == 0 || cfg->num_tc > TAPI_CFG_MQPRIO_MAX_TC)
    {
        ERROR("Invalid mqprio configuration: num_tc %u is not in 1..%d",
              cfg->num_tc, TAPI_CFG_MQPRIO_MAX_TC);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
    {
        if (cfg->map[i] >= cfg->num_tc)
        {
            ERROR("Invalid mqprio configuration: priority %u is mapped to "
                  "TC %u, not below num_tc %u", i, cfg->map[i], cfg->num_tc);
            return TE_RC(TE_TAPI, TE_EINVAL);
        }
    }

    rates = cfg->min_rate_set || cfg->max_rate_set;
    if (!cfg->hw && (cfg->mode != TAPI_CFG_MQPRIO_MODE_NONE ||
                     cfg->shaper != TAPI_CFG_MQPRIO_SHAPER_NONE || rates))
    {
        ERROR("Invalid mqprio configuration: mode, shaper and rates need "
              "hw");
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    if (rates && cfg->shaper != TAPI_CFG_MQPRIO_SHAPER_BW_RLIMIT)
    {
        ERROR("Invalid mqprio configuration: rates need the bw_rlimit "
              "shaper");
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    return 0;
}

/**
 * Make sure the read-only mqprio and TC instances are in the
 * Configurator database, so that their leaves can be set locally.
 *
 * The agent lists them under every root qdisc, so they are there after a
 * synchronization. Under a locally added root qdisc, finding an instance
 * creates a dummy of it; read-only instances are not sent to the agent at
 * commit, their leaves are.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_mqprio_local_nodes(const char *ta, const char *if_name)
{
    cfg_handle handle;
    unsigned int i;

    MQPRIO_RC(cfg_find_fmt(&handle, MQPRIO_FMT, ta, if_name));
    for (i = 0; i < TAPI_CFG_MQPRIO_MAX_TC; i++)
    {
        MQPRIO_RC(cfg_find_fmt(&handle, MQPRIO_FMT "/tc:%u",
                               ta, if_name, i));
    }

    return 0;
}

/**
 * Set every mqprio leaf locally. Fields of TCs from @c num_tc on, and
 * rates that are not sent, are set to 0.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param cfg       Checked configuration.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_mqprio_local_set(const char *ta, const char *if_name,
                          const tapi_cfg_mqprio *cfg)
{
    const char *mode = te_enum_map_from_value(tapi_cfg_mqprio_mode_map,
                                              cfg->mode);
    const char *shaper = te_enum_map_from_value(tapi_cfg_mqprio_shaper_map,
                                                cfg->shaper);
    unsigned int i;

    MQPRIO_RC(tapi_cfg_mqprio_local_nodes(ta, if_name));

    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(BOOL, cfg->hw),
                                         MQPRIO_FMT "/hw:", ta, if_name));
    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(STRING, mode),
                                         MQPRIO_FMT "/mode:", ta, if_name));
    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(STRING, shaper),
                                         MQPRIO_FMT "/shaper:",
                                         ta, if_name));
    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(UINT8, cfg->num_tc),
                                         MQPRIO_FMT "/num_tc:",
                                         ta, if_name));
    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(BOOL, cfg->min_rate_set),
                                         MQPRIO_FMT "/send_min_rate:",
                                         ta, if_name));
    MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(BOOL, cfg->max_rate_set),
                                         MQPRIO_FMT "/send_max_rate:",
                                         ta, if_name));

    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
    {
        MQPRIO_RC(cfg_set_instance_local_fmt(CFG_VAL(UINT8, cfg->map[i]),
                                             MQPRIO_FMT "/map:%u",
                                             ta, if_name, i));
    }

    for (i = 0; i < TAPI_CFG_MQPRIO_MAX_TC; i++)
    {
        bool used = i < cfg->num_tc;

        MQPRIO_RC(cfg_set_instance_local_fmt(
                      CFG_VAL(UINT16, used ? cfg->count[i] : 0),
                      MQPRIO_FMT "/tc:%u/count:", ta, if_name, i));
        MQPRIO_RC(cfg_set_instance_local_fmt(
                      CFG_VAL(UINT16, used ? cfg->offset[i] : 0),
                      MQPRIO_FMT "/tc:%u/offset:", ta, if_name, i));
        MQPRIO_RC(cfg_set_instance_local_fmt(
                      CFG_VAL(UINT64, used && cfg->min_rate_set ?
                                      cfg->min_rate[i] : 0),
                      MQPRIO_FMT "/tc:%u/min_rate:", ta, if_name, i));
        MQPRIO_RC(cfg_set_instance_local_fmt(
                      CFG_VAL(UINT64, used && cfg->max_rate_set ?
                                      cfg->max_rate[i] : 0),
                      MQPRIO_FMT "/tc:%u/max_rate:", ta, if_name, i));
    }

    return 0;
}

/**
 * Commit the root qdisc whose leaves are set locally.
 *
 * If the commit fails, Configurator rolls back its database, but the
 * agent may have changed the kernel (a replacement deletes the old mqprio
 * first and creates it again with another handle), so the qdiscs are
 * synchronized.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_mqprio_commit_local(const char *ta, const char *if_name)
{
    te_errno rc;

    rc = cfg_commit_fmt(TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
    if (rc != 0)
    {
        te_errno rc_sync = tapi_cfg_qdisc_sync(ta, if_name);

        if (rc_sync != 0)
        {
            ERROR("Failed to synchronize the qdiscs of %s on %s: %r",
                  if_name, ta, rc_sync);
        }
    }

    return rc;
}

/**
 * Set the leaves of the existing root qdisc locally and commit it.
 *
 * The leaves are in the database once the qdiscs are synchronized, so
 * the first lookup of one fails before anything is changed locally if
 * they are not; a refused local set makes Configurator roll back the
 * local changes, and the agent has seen nothing.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param cfg       Checked configuration.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_mqprio_commit(const char *ta, const char *if_name,
                       const tapi_cfg_mqprio *cfg)
{
    MQPRIO_RC(tapi_cfg_mqprio_local_set(ta, if_name, cfg));

    return tapi_cfg_mqprio_commit_local(ta, if_name);
}

/**
 * Roll back the local command sequence of tapi_cfg_mqprio_add_synced()
 * when a step before its commit fails, so that the root qdisc it has
 * added locally is not left pending.
 *
 * Configurator rolls a local command sequence back when it refuses a
 * local command, but not when a lookup fails (e.g. of a leaf under the
 * root added locally), and it has no request to roll a sequence back.
 * So a local set of the read-only tc node is sent: Configurator refuses
 * it with @c TE_EACCES and rolls the sequence back, which drops the root.
 * A local deletion of the root does not do: Configurator refuses it too,
 * but its history then drops the addition and the deletion as a pair,
 * and the root stays in its database.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 */
static void
tapi_cfg_mqprio_local_add_rollback(const char *ta, const char *if_name)
{
    cfg_handle handle;
    bool local;
    te_errno rc;

    rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        return;     /* Configurator has rolled it back already */
    if (rc == 0)
        rc = cfg_instance_is_local(handle, &local);
    if (rc != 0 || !local)
    {
        ERROR("Cannot roll back the local addition of the root qdisc of %s "
              "on %s: %r", if_name, ta, rc);
        return;
    }

    WARN("Rolling back the local addition of the root qdisc of %s on %s "
         "with a local set of the read-only tc node", if_name, ta);
    rc = cfg_find_fmt(&handle, MQPRIO_TC_FMT, ta, if_name);
    if (rc == 0)
        rc = cfg_set_instance_local(handle, CFG_VAL(NONE, NULL));
    if (TE_RC_GET_ERROR(rc) != TE_EACCES)
        ERROR("The local set of the tc node returned %r, not TE_EACCES", rc);

    if (cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT, ta, if_name) == 0)
    {
        ERROR("The root qdisc of %s on %s is left added locally", if_name,
              ta);
    }
}

/**
 * Create the mqprio root qdisc in one commit. The qdiscs are
 * synchronized and the configuration is checked.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param cfg       Checked configuration.
 *
 * @return Status code.
 * @retval TE_EEXIST        A root qdisc other than the kernel default
 *                          exists.
 * @retval TE_EOPNOTSUPP    The mqprio object is not registered.
 */
static te_errno
tapi_cfg_mqprio_add_synced(const char *ta, const char *if_name,
                           const tapi_cfg_mqprio *cfg)
{
    cfg_handle handle;
    te_errno rc;

    rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
    if (rc == 0)
    {
        ERROR("Cannot add mqprio on %s on %s: a root qdisc exists",
              if_name, ta);
        return TE_RC(TE_TAPI, TE_EEXIST);
    }
    if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
        return rc;

    /*
     * Without the mqprio object the leaves cannot be found under the root
     * added locally: check it before the root is added.
     */
    rc = cfg_find_str(MQPRIO_OBJ, &handle);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        ERROR("Cannot add mqprio on %s on %s: the tc configuration model "
              "is not registered (no %s)", if_name, ta, MQPRIO_OBJ);
        return TE_RC(TE_TAPI, TE_EOPNOTSUPP);
    }
    if (rc != 0)
    {
        ERROR("Failed to find %s: %r", MQPRIO_OBJ, rc);
        return rc;
    }

    /*
     * A refused local command, or a refused commit, makes Configurator
     * roll back the local command sequence; anything else that fails
     * before the commit is rolled back here.
     */
    MQPRIO_RC(cfg_add_instance_local_fmt(NULL, CFG_VAL(STRING, "mqprio"),
                                         TAPI_CFG_QDISC_ROOT_FMT,
                                         ta, if_name));

    rc = tapi_cfg_mqprio_local_set(ta, if_name, cfg);
    if (rc != 0)
    {
        tapi_cfg_mqprio_local_add_rollback(ta, if_name);
        return rc;
    }

    return tapi_cfg_mqprio_commit_local(ta, if_name);
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_is_present(const char *ta, const char *if_name,
                           bool *present)
{
    tapi_cfg_qdisc_kind_t kind;

    if (ta == NULL || if_name == NULL || present == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    /* The qdiscs are synchronized first */
    MQPRIO_RC(tapi_cfg_qdisc_root_get_kind(ta, if_name, &kind));

    *present = kind == TAPI_CFG_QDISC_KIND_MQPRIO;
    return 0;
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_add(const char *ta, const char *if_name,
                    const tapi_cfg_mqprio *cfg)
{
    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);
    MQPRIO_RC(tapi_cfg_mqprio_check(cfg));

    /* A root not known to the database would make the add fail late */
    MQPRIO_RC(tapi_cfg_qdisc_sync(ta, if_name));

    return tapi_cfg_mqprio_add_synced(ta, if_name, cfg);
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_set(const char *ta, const char *if_name,
                    const tapi_cfg_mqprio *cfg)
{
    bool present;

    MQPRIO_RC(tapi_cfg_mqprio_check(cfg));
    MQPRIO_RC(tapi_cfg_mqprio_is_present(ta, if_name, &present));
    if (!present)
    {
        ERROR("Cannot set mqprio on %s on %s: the root qdisc is not mqprio",
              if_name, ta);
        return TE_RC(TE_TAPI, TE_ENOENT);
    }

    /* The agent sends nothing if the configuration does not change */
    return tapi_cfg_mqprio_commit(ta, if_name, cfg);
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_get(const char *ta, const char *if_name,
                    tapi_cfg_mqprio *cfg, bool *offload)
{
    bool present;
    char *s = NULL;
    uint8_t u8;
    int value;
    unsigned int i;

    if (ta == NULL || if_name == NULL || cfg == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    /*
     * The leaves are there whatever the kind of the root, and are read
     * from the database once the qdiscs are synchronized.
     */
    MQPRIO_RC(tapi_cfg_mqprio_is_present(ta, if_name, &present));
    if (!present)
        return TE_RC(TE_TAPI, TE_ENOENT);

    memset(cfg, 0, sizeof(*cfg));

    MQPRIO_RC(cfg_get_bool(&cfg->hw, MQPRIO_FMT "/hw:", ta, if_name));

    MQPRIO_RC(cfg_get_string(&s, MQPRIO_FMT "/mode:", ta, if_name));
    value = te_enum_map_from_str(tapi_cfg_mqprio_mode_map, s, -1);
    if (value < 0)
    {
        ERROR("Unknown mqprio mode '%s' on %s on %s", s, if_name, ta);
        free(s);
        return TE_RC(TE_TAPI, TE_EPROTO);
    }
    free(s);
    cfg->mode = value;

    MQPRIO_RC(cfg_get_string(&s, MQPRIO_FMT "/shaper:", ta, if_name));
    value = te_enum_map_from_str(tapi_cfg_mqprio_shaper_map, s, -1);
    if (value < 0)
    {
        ERROR("Unknown mqprio shaper '%s' on %s on %s", s, if_name, ta);
        free(s);
        return TE_RC(TE_TAPI, TE_EPROTO);
    }
    free(s);
    cfg->shaper = value;

    MQPRIO_RC(cfg_get_uint8(&u8, MQPRIO_FMT "/num_tc:", ta, if_name));
    cfg->num_tc = u8;
    MQPRIO_RC(cfg_get_bool(&cfg->min_rate_set, MQPRIO_FMT "/send_min_rate:",
                           ta, if_name));
    MQPRIO_RC(cfg_get_bool(&cfg->max_rate_set, MQPRIO_FMT "/send_max_rate:",
                           ta, if_name));

    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
    {
        MQPRIO_RC(cfg_get_uint8(&cfg->map[i], MQPRIO_FMT "/map:%u",
                                ta, if_name, i));
    }

    for (i = 0; i < cfg->num_tc && i < TAPI_CFG_MQPRIO_MAX_TC; i++)
    {
        MQPRIO_RC(cfg_get_uint16(&cfg->count[i],
                                 MQPRIO_FMT "/tc:%u/count:",
                                 ta, if_name, i));
        MQPRIO_RC(cfg_get_uint16(&cfg->offset[i],
                                 MQPRIO_FMT "/tc:%u/offset:",
                                 ta, if_name, i));
        if (cfg->min_rate_set)
        {
            MQPRIO_RC(cfg_get_uint64(&cfg->min_rate[i],
                                     MQPRIO_FMT "/tc:%u/min_rate:",
                                     ta, if_name, i));
        }
        if (cfg->max_rate_set)
        {
            MQPRIO_RC(cfg_get_uint64(&cfg->max_rate[i],
                                     MQPRIO_FMT "/tc:%u/max_rate:",
                                     ta, if_name, i));
        }
    }

    /* mqprio never reports TCA_HW_OFFLOAD: hw is what the driver left */
    if (offload != NULL)
        *offload = cfg->hw;

    return 0;
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_del(const char *ta, const char *if_name)
{
    bool present;

    MQPRIO_RC(tapi_cfg_mqprio_is_present(ta, if_name, &present));
    if (!present)
        return TE_RC(TE_TAPI, TE_ENOENT);

    /*
     * The qdiscs are just synchronized; the subtree goes with the
     * instance, in one request.
     */
    return cfg_del_instance_fmt(false, TAPI_CFG_QDISC_ROOT_FMT, ta, if_name);
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_mqprio_from_ets(const tapi_dcb_ets_config *ets,
                         unsigned int num_tc, tapi_cfg_mqprio *cfg)
{
    unsigned int i;

    if (ets == NULL || cfg == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    if (num_tc == 0 || num_tc > TAPI_CFG_MQPRIO_MAX_TC)
    {
        ERROR("Cannot build mqprio from ETS: num_tc %u is not in 1..%d",
              num_tc, TAPI_CFG_MQPRIO_MAX_TC);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    for (i = 0; i < TAPI_DCB_NUM_PRIORITIES; i++)
    {
        if (ets->prio_tc[i] >= num_tc)
        {
            ERROR("Cannot build mqprio from ETS: priority %u is mapped to "
                  "TC %u, not below num_tc %u", i, ets->prio_tc[i], num_tc);
            return TE_RC(TE_TAPI, TE_EINVAL);
        }
    }

    memset(cfg, 0, sizeof(*cfg));
    cfg->hw = true;
    cfg->mode = TAPI_CFG_MQPRIO_MODE_DCB;
    cfg->shaper = TAPI_CFG_MQPRIO_SHAPER_NONE;
    cfg->num_tc = num_tc;

    /* 802.1p priorities above 7 are not in ETS: map them as priority 0 */
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
    {
        cfg->map[i] = i < TAPI_DCB_NUM_PRIORITIES ? ets->prio_tc[i] :
                                                    ets->prio_tc[0];
    }

    for (i = 0; i < num_tc; i++)
    {
        cfg->count[i] = 1;
        cfg->offset[i] = i;
    }

    return 0;
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_dcb_mqprio_apply(const char *ta, const char *if_name,
                          const tapi_dcb_ets_config *ets,
                          const tapi_cfg_mqprio *mqprio)
{
    bool present;
    te_errno rc;

    if (ta == NULL || if_name == NULL || ets == NULL || mqprio == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    /* A configuration the agent would refuse does not change ETS */
    MQPRIO_RC(tapi_cfg_mqprio_check(mqprio));

    rc = tapi_cfg_ets_set(ta, if_name, ets);
    if (rc != 0)
    {
        ERROR("Failed to set ETS before mqprio: %r", rc);
        return rc;
    }

    /*
     * The ETS commit does not make Configurator read the qdiscs again:
     * tapi_cfg_mqprio_is_present() does, once for the creation or the
     * replacement.
     */
    rc = tapi_cfg_mqprio_is_present(ta, if_name, &present);
    if (rc == 0)
    {
        rc = present ? tapi_cfg_mqprio_commit(ta, if_name, mqprio) :
                       tapi_cfg_mqprio_add_synced(ta, if_name, mqprio);
    }
    if (rc != 0)
        ERROR("Failed to set mqprio after ETS: %r", rc);

    return rc;
}

/* See the description in tapi_cfg_mqprio.h */
te_errno
tapi_cfg_dcb_mqprio_remove(const char *ta, const char *if_name,
                           const tapi_dcb_ets_config *ets)
{
    te_errno rc;

    /* Checked before mqprio is deleted */
    if (ta == NULL || if_name == NULL || ets == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_mqprio_del(ta, if_name);
    if (rc != 0 && TE_RC_GET_ERROR(rc) != TE_ENOENT)
    {
        ERROR("Failed to delete mqprio before ETS: %r", rc);
        return rc;
    }

    rc = tapi_cfg_ets_set(ta, if_name, ets);
    if (rc != 0)
        ERROR("Failed to set ETS after deleting mqprio: %r", rc);

    return rc;
}
