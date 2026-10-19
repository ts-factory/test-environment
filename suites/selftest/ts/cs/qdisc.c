/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Test Environment
 *
 * Check root and clsact qdisc support in Configurator
 */

/** @page qdisc Check root and clsact qdiscs
 *
 * @objective Check that the root and the clsact qdiscs of an interface
 *            can be listed, created, changed, deleted and restored
 *            through Configurator.
 *
 * The test changes the qdiscs of one end of a veth pair it creates, not
 * those of the IUT interface, and deletes the pair at the end. The
 * @c rollback and @c mqprio_rollback scenarios leave the pair with a
 * netem or an mqprio root qdisc: Tester rolls back the configuration
 * history at the end of the test, and the next iteration checks what it
 * left.
 *
 * The mqprio scenarios give the test interface @c QDISC_TEST_TXQ Tx
 * queues and create software mqprio qdiscs (no hardware offload) with 2
 * traffic classes of one queue each. They are skipped if the interface
 * cannot have that many Tx queues: a veth has one per possible CPU at
 * most.
 *
 * @par Scenario:
 */

#define TE_TEST_NAME    "cs/qdisc"

#ifndef TEST_START_VARS
#define TEST_START_VARS TEST_START_ENV_VARS
#endif
#ifndef TEST_START_SPECIFIC
#define TEST_START_SPECIFIC TEST_START_ENV
#endif
#ifndef TEST_END_SPECIFIC
#define TEST_END_SPECIFIC TEST_END_ENV
#endif

#include "te_config.h"

#include "te_kvpair.h"
#include "tapi_cfg_base.h"
#include "tapi_cfg_if_chan.h"
#include "tapi_cfg_qdisc.h"
#include "tapi_cfg_mqprio.h"
#include "tapi_cfg_netem.h"
#include "tapi_cfg_txq.h"
#include "tapi_rpc_stdio.h"
#include "tapi_test.h"
#include "tapi_env.h"

/** Name of the test interface: one end of a veth pair */
#define QDISC_TEST_IF "te_qd0"

/** Name of the other end of the veth pair */
#define QDISC_TEST_PEER "te_qd1"

/**
 * Number of Tx queues the mqprio scenarios give the test interface:
 * mqprio needs several, and a veth has one per possible CPU at most.
 */
#define QDISC_TEST_TXQ 2

/** OID format of the mqprio node of the root qdisc */
#define QDISC_MQPRIO_FMT TAPI_CFG_QDISC_ROOT_FMT "/mqprio:"

/** Scenarios */
typedef enum qdisc_case {
    QDISC_CASE_DEFAULT,
    QDISC_CASE_FOREIGN_ROOT,
    QDISC_CASE_NETEM,
    QDISC_CASE_TBF,
    QDISC_CASE_KIND_SWITCH,
    QDISC_CASE_DEFAULT_DEL,
    QDISC_CASE_CLSACT,
    QDISC_CASE_OLD_TAPI,
    QDISC_CASE_RESTORE_ADD,
    QDISC_CASE_RESTORE_DEL,
    QDISC_CASE_ROLLBACK,
    QDISC_CASE_MQPRIO,
    QDISC_CASE_MQPRIO_REPLACE,
    QDISC_CASE_MQPRIO_REPLACE_FAIL,
    QDISC_CASE_MQPRIO_ERRNO,
    QDISC_CASE_MQPRIO_CHANNELS,
    QDISC_CASE_MQPRIO_RESTORE,
    QDISC_CASE_MQPRIO_CLSACT,
    QDISC_CASE_MQPRIO_ROLLBACK,
} qdisc_case;

#define QDISC_CASE_MAPPING_LIST \
    { "default", QDISC_CASE_DEFAULT },                          \
    { "foreign_root", QDISC_CASE_FOREIGN_ROOT },                \
    { "netem", QDISC_CASE_NETEM },                              \
    { "tbf", QDISC_CASE_TBF },                                  \
    { "kind_switch", QDISC_CASE_KIND_SWITCH },                  \
    { "default_del", QDISC_CASE_DEFAULT_DEL },                  \
    { "clsact", QDISC_CASE_CLSACT },                            \
    { "old_tapi", QDISC_CASE_OLD_TAPI },                        \
    { "restore_add", QDISC_CASE_RESTORE_ADD },                  \
    { "restore_del", QDISC_CASE_RESTORE_DEL },                  \
    { "rollback", QDISC_CASE_ROLLBACK },                        \
    { "mqprio", QDISC_CASE_MQPRIO },                            \
    { "mqprio_replace", QDISC_CASE_MQPRIO_REPLACE },            \
    { "mqprio_replace_fail", QDISC_CASE_MQPRIO_REPLACE_FAIL },  \
    { "mqprio_errno", QDISC_CASE_MQPRIO_ERRNO },                \
    { "mqprio_channels", QDISC_CASE_MQPRIO_CHANNELS },          \
    { "mqprio_restore", QDISC_CASE_MQPRIO_RESTORE },            \
    { "mqprio_clsact", QDISC_CASE_MQPRIO_CLSACT },              \
    { "mqprio_rollback", QDISC_CASE_MQPRIO_ROLLBACK }

/**
 * Parameters of the tbf root qdiscs the test creates: tbf needs all of
 * them. Names and values, ending with @c NULL.
 */
static const char *const qdisc_tbf_params[] = {
    "rate", "125000", "bucket", "1500", "limit", "10000", NULL
};

/**
 * Run a shell command on the IUT and skip the test if it fails.
 *
 * @param rpcs  RPC server.
 * @param cmd   Command.
 * @param what  What the command does, for the skip message.
 */
static void
qdisc_run_or_skip(rcf_rpc_server *rpcs, const char *cmd, const char *what)
{
    rpc_wait_status st;

    RPC_AWAIT_ERROR(rpcs);
    st = rpc_system(rpcs, cmd);
    if (st.flag != RPC_WAIT_STATUS_EXITED || st.value != 0)
        TEST_SKIP("Cannot %s", what);
}

/**
 * Check that a call on a pending root qdisc (its kind is set, and it is
 * not enabled yet) was refused with @c TE_EBUSY.
 *
 * @param rc    Status code of the call.
 * @param what  What the call does, for the verdict.
 */
static void
qdisc_check_busy(te_errno rc, const char *what)
{
    if (TE_RC_GET_ERROR(rc) != TE_EBUSY)
        TEST_VERDICT("%s of a pending root returned %r instead of "
                     "TE_EBUSY", what, rc);
}

/**
 * Create the veth pair whose first end is the test interface.
 *
 * Configurator creates the pair, grabs both ends as resources and brings
 * them up, so that they are in its database.
 *
 * @param ta        Test Agent.
 * @param created   Set to @c true as soon as the pair exists, so that
 *                  cleanup deletes it even if a later step fails.
 */
static void
qdisc_test_if_create(const char *ta, bool *created)
{
    cfg_handle handle;
    te_errno rc;

    /* The rollback scenario relies on Tester deleting its pair */
    if (cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta, QDISC_TEST_IF) == 0)
    {
        *created = true;
        TEST_VERDICT("The test interface exists before the test");
    }

    rc = tapi_cfg_base_if_add_veth(ta, QDISC_TEST_IF, QDISC_TEST_PEER);
    if (rc != 0 &&
        cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta, QDISC_TEST_IF) != 0)
    {
        RING("The veth pair cannot be created: %r", rc);
        TEST_SKIP("Cannot create a veth pair");
    }
    *created = true;
    CHECK_RC(rc);
}

/**
 * Create a backup of the configuration with the test interfaces
 * synchronized first: their IPv6 link-local addresses appear when both
 * ends are up, after Configurator read the interfaces, and a backup
 * without them would differ from the configuration after a restore,
 * which makes the restore fall back from the history to the backup file.
 *
 * @param ta        Test Agent.
 * @param backup    Where to store the backup name; release the backup
 *                  with cfg_release_backup().
 */
static void
qdisc_backup_create(const char *ta, char **backup)
{
    CHECK_RC(cfg_synchronize_fmt(true, "/agent:%s/interface:%s",
                                 ta, QDISC_TEST_IF));
    CHECK_RC(cfg_synchronize_fmt(true, "/agent:%s/interface:%s",
                                 ta, QDISC_TEST_PEER));
    CHECK_RC(cfg_create_backup(backup));
}

/**
 * Get a printable name of a qdisc kind.
 *
 * @param kind  Kind.
 *
 * @return Name of the kind.
 */
static const char *
qdisc_kind_name(tapi_cfg_qdisc_kind_t kind)
{
    const char *name;

    switch (kind)
    {
        case TAPI_CFG_QDISC_KIND_DEFAULT:
            return "default";

        case TAPI_CFG_QDISC_KIND_OTHER:
            return "other";

        default:
            name = tapi_cfg_qdisc_kind2str(kind);
            return name == NULL ? "unknown" : name;
    }
}

/**
 * Check the kind of the root qdisc, as the agent reports it.
 *
 * @param ta        Test Agent.
 * @param expected  Expected kind.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_root_kind(const char *ta, tapi_cfg_qdisc_kind_t expected,
                      const char *what)
{
    tapi_cfg_qdisc_kind_t kind;

    CHECK_RC(tapi_cfg_qdisc_root_get_kind(ta, QDISC_TEST_IF, &kind));
    if (kind != expected)
    {
        RING("The root qdisc is %s instead of %s", qdisc_kind_name(kind),
             qdisc_kind_name(expected));
        TEST_VERDICT("%s: unexpected root qdisc kind", what);
    }
}

/**
 * Check a parameter of the root qdisc, as the agent reports it.
 *
 * @param ta        Test Agent.
 * @param param     Parameter name.
 * @param expected  Expected value.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_root_param(const char *ta, const char *param,
                       const char *expected, const char *what)
{
    char *value = NULL;
    bool same;

    CHECK_RC(tapi_cfg_qdisc_root_get_param(ta, QDISC_TEST_IF, param,
                                           &value));
    same = (strcmp(value, expected) == 0);
    if (!same)
    {
        RING("The %s of the root qdisc is '%s' instead of '%s'",
             param, value, expected);
    }
    free(value);

    if (!same)
        TEST_VERDICT("%s: unexpected %s of the root qdisc", what, param);
}

/**
 * Check the parameters of the root qdisc, as the agent reports them.
 *
 * @param ta        Test Agent.
 * @param params    Parameter names and expected values, ending with
 *                  @c NULL.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_root_params(const char *ta, const char *const *params,
                        const char *what)
{
    unsigned int i;

    for (i = 0; params[i] != NULL; i += 2)
        qdisc_check_root_param(ta, params[i], params[i + 1], what);
}

/**
 * Check that the root qdisc has a handle, as the agent reports it: it is
 * not re-created.
 *
 * @param ta        Test Agent.
 * @param expected  Expected handle.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_root_handle(const char *ta, const char *expected,
                        const char *what)
{
    char *handle = NULL;
    bool same;

    CHECK_RC(tapi_cfg_qdisc_root_get_handle(ta, QDISC_TEST_IF, &handle));
    same = (strcmp(handle, expected) == 0);
    if (!same)
    {
        RING("The handle of the root qdisc is '%s' instead of '%s'",
             handle, expected);
    }
    free(handle);

    if (!same)
        TEST_VERDICT("%s: the root qdisc is re-created", what);
}

/**
 * Check the delay of the netem qdisc read with the earlier TAPI.
 *
 * @param ta        Test Agent.
 * @param expected  Expected delay in microseconds.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_netem_delay(const char *ta, uint32_t expected, const char *what)
{
    uint32_t delay;

    CHECK_RC(tapi_cfg_netem_get_delay(ta, QDISC_TEST_IF, &delay));
    if (delay != expected)
    {
        RING("The netem delay is %u us instead of %u us", delay, expected);
        TEST_VERDICT("%s: unexpected netem delay", what);
    }
}

/**
 * Check whether the earlier TAPI reports the qdisc as enabled.
 *
 * @param ta        Test Agent.
 * @param expected  Expected state.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_enabled(const char *ta, bool expected, const char *what)
{
    bool enabled;

    CHECK_RC(tapi_cfg_qdisc_get_enabled(ta, QDISC_TEST_IF, &enabled));
    if (enabled != expected)
    {
        TEST_VERDICT("%s: the qdisc is reported as %s", what,
                     enabled ? "enabled" : "not enabled");
    }
}

/**
 * Create the root qdisc with its parameters in one commit.
 *
 * @param ta        Test Agent.
 * @param kind      Kind.
 * @param params    Parameter names and values, ending with @c NULL, or
 *                  @c NULL for none.
 */
static void
qdisc_root_add(const char *ta, tapi_cfg_qdisc_kind_t kind,
               const char *const *params)
{
    te_kvpair_h kv;
    unsigned int i;
    te_errno rc = 0;

    te_kvpair_init(&kv);
    for (i = 0; params != NULL && params[i] != NULL && rc == 0; i += 2)
        rc = te_kvpair_add(&kv, params[i], "%s", params[i + 1]);
    if (rc == 0)
        rc = tapi_cfg_qdisc_root_add(ta, QDISC_TEST_IF, kind, &kv);
    te_kvpair_fini(&kv);

    CHECK_RC(rc);
}

/**
 * Check whether the clsact qdisc exists.
 *
 * @param ta        Test Agent.
 * @param expected  Whether it is expected to exist.
 * @param what      Step description for the verdict.
 */
static void
qdisc_check_clsact(const char *ta, bool expected, const char *what)
{
    bool present;

    CHECK_RC(tapi_cfg_qdisc_clsact_is_present(ta, QDISC_TEST_IF, &present));
    if (present != expected)
    {
        TEST_VERDICT("%s: clsact is %s", what,
                     present ? "listed" : "not listed");
    }
}

/**
 * Check whether a scenario creates mqprio, which needs several Tx queues.
 *
 * @param test_case Scenario.
 *
 * @return @c true for the mqprio scenarios.
 */
static bool
qdisc_case_is_mqprio(qdisc_case test_case)
{
    switch (test_case)
    {
        case QDISC_CASE_MQPRIO:
        case QDISC_CASE_MQPRIO_REPLACE:
        case QDISC_CASE_MQPRIO_REPLACE_FAIL:
        case QDISC_CASE_MQPRIO_ERRNO:
        case QDISC_CASE_MQPRIO_CHANNELS:
        case QDISC_CASE_MQPRIO_RESTORE:
        case QDISC_CASE_MQPRIO_CLSACT:
        case QDISC_CASE_MQPRIO_ROLLBACK:
            return true;

        default:
            return false;
    }
}

/**
 * Set the number of Tx channels of the test interface.
 *
 * @param ta    Test Agent.
 * @param num   Number of Tx channels.
 */
static void
qdisc_test_if_txq_set(const char *ta, int num)
{
    CHECK_RC(tapi_cfg_if_chan_cur_set(ta, QDISC_TEST_IF, TAPI_CFG_IF_CHAN_TX,
                                      num));
}

/**
 * Give the test interface QDISC_TEST_TXQ Tx queues, or skip the test if
 * it cannot have them.
 *
 * @param ta    Test Agent.
 */
static void
qdisc_test_if_txq_or_skip(const char *ta)
{
    unsigned int count;
    int max;

    CHECK_RC(tapi_cfg_if_chan_max_get(ta, QDISC_TEST_IF,
                                      TAPI_CFG_IF_CHAN_TX, &max));
    if (max < QDISC_TEST_TXQ)
    {
        RING("The veth pair can have %d Tx queues", max);
        TEST_SKIP("The veth pair cannot have enough Tx queues");
    }
    qdisc_test_if_txq_set(ta, QDISC_TEST_TXQ);

    CHECK_RC(tapi_cfg_txq_count(ta, QDISC_TEST_IF, &count));
    if (count != QDISC_TEST_TXQ)
    {
        RING("%u Tx queues are listed with %d Tx channels", count,
             QDISC_TEST_TXQ);
        TEST_VERDICT("The number of Tx queues is not the number of Tx "
                     "channels");
    }
}

/**
 * Make a software mqprio with @p num_tc TCs, one queue each, TC @c i at
 * queue @c i, and priorities spread round-robin over the TCs.
 *
 * @param num_tc    Number of TCs.
 * @param cfg       Configuration to fill in.
 */
static void
qdisc_mqprio_make(unsigned int num_tc, tapi_cfg_mqprio *cfg)
{
    unsigned int i;

    memset(cfg, 0, sizeof(*cfg));
    cfg->hw = false;
    cfg->mode = TAPI_CFG_MQPRIO_MODE_NONE;
    cfg->shaper = TAPI_CFG_MQPRIO_SHAPER_NONE;
    cfg->num_tc = num_tc;
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
        cfg->map[i] = i % num_tc;
    for (i = 0; i < num_tc; i++)
    {
        cfg->count[i] = 1;
        cfg->offset[i] = i;
    }
}

/**
 * Add an mqprio root, skipping the test if mqprio is not supported by the
 * agent or by the kernel (no @c sch_mqprio).
 *
 * @param ta    Test Agent.
 * @param cfg   mqprio configuration.
 */
static void
qdisc_mqprio_add_or_skip(const char *ta, const tapi_cfg_mqprio *cfg)
{
    te_errno rc = tapi_cfg_mqprio_add(ta, QDISC_TEST_IF, cfg);

    if (TE_RC_GET_ERROR(rc) == TE_EOPNOTSUPP)
        TEST_SKIP("mqprio is not supported");
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        TEST_SKIP("mqprio is not supported by the kernel");
    CHECK_RC(rc);
}

/**
 * Compare an mqprio configuration read back with the expected one, as the
 * agent does: the queues of the TCs below @c num_tc, all the priorities,
 * and the rates only when they are sent. Every difference is logged.
 *
 * @param got       Configuration read back.
 * @param expected  Expected configuration.
 *
 * @return @c true if they are equal.
 */
static bool
qdisc_mqprio_equal(const tapi_cfg_mqprio *got,
                   const tapi_cfg_mqprio *expected)
{
    bool equal = true;
    unsigned int i;

#define QDISC_MQPRIO_CMP(field_, fmt_, ...) \
    do {                                                            \
        if (got->field_ != expected->field_)                        \
        {                                                           \
            RING("mqprio " fmt_ " is %" PRIu64 " instead of %"      \
                 PRIu64, ##__VA_ARGS__, (uint64_t)got->field_,      \
                 (uint64_t)expected->field_);                       \
            equal = false;                                          \
        }                                                           \
    } while (0)

    QDISC_MQPRIO_CMP(hw, "hw");
    QDISC_MQPRIO_CMP(mode, "mode");
    QDISC_MQPRIO_CMP(shaper, "shaper");
    QDISC_MQPRIO_CMP(num_tc, "num_tc");
    QDISC_MQPRIO_CMP(min_rate_set, "send_min_rate");
    QDISC_MQPRIO_CMP(max_rate_set, "send_max_rate");
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
        QDISC_MQPRIO_CMP(map[i], "TC of priority %u", i);
    for (i = 0; i < expected->num_tc && i < TAPI_CFG_MQPRIO_MAX_TC; i++)
    {
        QDISC_MQPRIO_CMP(count[i], "count of TC %u", i);
        QDISC_MQPRIO_CMP(offset[i], "offset of TC %u", i);
        if (expected->min_rate_set)
            QDISC_MQPRIO_CMP(min_rate[i], "min_rate of TC %u", i);
        if (expected->max_rate_set)
            QDISC_MQPRIO_CMP(max_rate[i], "max_rate of TC %u", i);
    }

#undef QDISC_MQPRIO_CMP

    return equal;
}

/**
 * Check that the root qdisc is mqprio with the expected configuration, as
 * the agent reports it.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  expected Expected configuration.
 * @param[in]  verdict  Verdict if the root is not mqprio or differs.
 * @param[out] offload  Whether the driver offloads the qdisc (may be
 *                      @c NULL).
 */
static void
qdisc_mqprio_check(const char *ta, const tapi_cfg_mqprio *expected,
                   const char *verdict, bool *offload)
{
    tapi_cfg_mqprio got;
    te_errno rc;

    rc = tapi_cfg_mqprio_get(ta, QDISC_TEST_IF, &got, offload);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        RING("The root qdisc is not mqprio");
        TEST_VERDICT("%s", verdict);
    }
    CHECK_RC(rc);

    if (!qdisc_mqprio_equal(&got, expected))
        TEST_VERDICT("%s", verdict);
}

int
main(int argc, char *argv[])
{
    rcf_rpc_server *pco_iut = NULL;
    qdisc_case test_case;
    bool if_created = false;
    bool keep_if = false;
    cfg_handle handle;
    tapi_cfg_mqprio mq;
    tapi_cfg_mqprio mq2;
    char *backup = NULL;
    char *handle1 = NULL;
    char *handle2 = NULL;
    char *kind = NULL;
    char cmd[RCF_MAX_PATH];

    TEST_START;

    TEST_PARAM_DOC(env, "IUT host");
    TEST_GET_PCO(pco_iut);
    TEST_PARAM_DOC(test_case,
        "Scenario to run:",
        "- default: a new interface has no root qdisc instance, its root "
        "qdisc is the default one",
        "- foreign_root: a root created outside TE is listed with its kind "
        "and handle, can be deleted, and restore cannot create it again",
        "- netem: create a netem root, change its delay in place, set a "
        "loss below 1%, delete it",
        "- tbf: create a tbf root and delete it",
        "- kind_switch: switch a netem root to tbf by deleting and adding "
        "it, then to netem by setting the kind; setting the kind to tbf "
        "fails without the tbf parameters",
        "- default_del: deleting the root of a new interface succeeds",
        "- clsact: clsact and the root are added and deleted next to each "
        "other, and neither changes the other",
        "- old_tapi: the earlier TAPI creates a pending root, enables, "
        "changes and disables it",
        "- restore_add: backup restore deletes a root added after the backup",
        "- restore_del: backup restore creates a root deleted after the "
        "backup again, with its parameters",
        "- rollback: the test ends with a netem root it added; the next "
        "iteration checks that Tester removed it",
        "- mqprio: create an mqprio root, read it back, check that every "
        "Tx queue has a qdisc under it, delete it",
        "- mqprio_replace: replace an mqprio root with one of another "
        "priority map: the new one has another handle",
        "- mqprio_replace_fail: a replace that the kernel refuses keeps "
        "the previous mqprio",
        "- mqprio_errno: an mqprio with a priority mapped to a TC not "
        "below num_tc is refused with TE_EINVAL by the TAPI and, when it "
        "replaces an mqprio, by the agent before any request (the handle "
        "stays); a local addition of it is refused at the commit and "
        "rolled back",
        "- mqprio_channels: mqprio reads back as the kernel changes it when "
        "the Tx queues are reduced (the priorities of a TC without queues "
        "are mapped to TC 0, and no TCs are left once TC 0 has no queue), "
        "and setting it as created again re-creates it",
        "- mqprio_restore: backup restore deletes an mqprio added after "
        "the backup, creates one deleted after it, and brings one back "
        "over a netem root it was switched to",
        "- mqprio_clsact: mqprio and clsact exist next to each other",
        "- mqprio_rollback: the test ends with an mqprio root it added; "
        "the next iteration checks that Tester removed it");
    TEST_GET_ENUM_PARAM(test_case, QDISC_CASE_MAPPING_LIST);

    TEST_STEP("Create a veth pair, one end of which is tested");
    qdisc_test_if_create(pco_iut->ta, &if_created);

    if (qdisc_case_is_mqprio(test_case))
    {
        TEST_STEP("For mqprio, give the test interface %d Tx queues, or "
                  "skip the test if it cannot have them", QDISC_TEST_TXQ);
        qdisc_test_if_txq_or_skip(pco_iut->ta);
    }

    switch (test_case)
    {
        case QDISC_CASE_DEFAULT:
            TEST_STEP("Check that a new interface has no root qdisc "
                      "instance");
            if (cfg_find_fmt(&handle, "/agent:%s/interface:%s/tc:",
                             pco_iut->ta, QDISC_TEST_IF) != 0)
                TEST_VERDICT("The interface has no tc subtree");
            CHECK_RC(tapi_cfg_qdisc_sync(pco_iut->ta, QDISC_TEST_IF));
            rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT,
                              pco_iut->ta, QDISC_TEST_IF);
            if (rc == 0)
                TEST_VERDICT("A new interface has a root qdisc instance");
            if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
                TEST_FAIL("Failed to look up the root qdisc: %r", rc);

            TEST_STEP("Check that its root qdisc is the default one");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "New interface");
            break;

        case QDISC_CASE_FOREIGN_ROOT:
            TEST_STEP("Create a pfifo root qdisc with handle 5: outside TE");
            TE_SPRINTF(cmd, "tc qdisc add dev %s root handle 5: pfifo",
                       QDISC_TEST_IF);
            qdisc_run_or_skip(pco_iut, cmd, "create a pfifo root qdisc");

            TEST_STEP("Check that it is listed with its kind and handle");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_OTHER,
                                  "Foreign root");
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));
            if (strcmp(handle1, "5:") != 0)
            {
                RING("The handle is '%s'", handle1);
                TEST_VERDICT("Unexpected handle of the foreign root");
            }

            TEST_STEP("Create a backup and delete the root through TE");
            qdisc_backup_create(pco_iut->ta, &backup);
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted foreign root");

            TEST_STEP("Check that restoring the backup fails with "
                      "TE_EOPNOTSUPP: TE cannot create a pfifo qdisc");
            rc = cfg_restore_backup(backup);
            if (rc == 0)
                TEST_VERDICT("Restore rebuilt a foreign root");
            if (TE_RC_GET_ERROR(rc) != TE_EOPNOTSUPP)
                TEST_VERDICT("Restoring the backup returned %r instead of "
                             "TE_EOPNOTSUPP", rc);
            RING("Restoring the backup failed as expected: %r", rc);
            TEST_SUBSTEP("Check that the database still has no root qdisc "
                         "instance, and the kernel has the default root");
            if (cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT,
                             pco_iut->ta, QDISC_TEST_IF) == 0)
                TEST_VERDICT("A failed restore left a root qdisc instance");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Failed restore");

            TEST_STEP("Create the pfifo root again outside TE and delete it "
                      "through TE");
            qdisc_run_or_skip(pco_iut, cmd, "create a pfifo root qdisc");
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted foreign root again");
            break;

        case QDISC_CASE_NETEM:
        {
            static const char *const params[] = { "delay", "200000", NULL };

            TEST_STEP("Create a netem root with a delay of 200000 us in one "
                      "commit");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, params);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Created netem");
            qdisc_check_root_param(pco_iut->ta, "delay", "200000",
                                   "Created netem");

            TEST_STEP("Change the delay to 100000 us and check that the "
                      "qdisc is changed in place: its handle is the same");
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));
            CHECK_RC(tapi_cfg_qdisc_root_set_param(pco_iut->ta,
                                                   QDISC_TEST_IF,
                                                   "delay", "100000"));
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle2));
            if (strcmp(handle1, handle2) != 0)
            {
                RING("The handle changed from '%s' to '%s'", handle1,
                     handle2);
                TEST_VERDICT("In-place change re-created the qdisc");
            }
            qdisc_check_root_param(pco_iut->ta, "delay", "100000",
                                   "Changed netem");

            TEST_STEP("Set a loss of 0.5%% and check that it reads 0.50%%, "
                      "not as a fraction (50%%)");
            CHECK_RC(tapi_cfg_qdisc_root_set_param(pco_iut->ta,
                                                   QDISC_TEST_IF,
                                                   "loss", "0.50%"));
            qdisc_check_root_param(pco_iut->ta, "loss", "0.50%",
                                   "Changed netem loss");

            TEST_STEP("Delete it and check that the default root is back");
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted netem");
            break;
        }

        case QDISC_CASE_TBF:
            TEST_STEP("Create a tbf root with its rate, bucket and limit in "
                      "one commit");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_TBF,
                           qdisc_tbf_params);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_TBF,
                                  "Created tbf");
            qdisc_check_root_params(pco_iut->ta, qdisc_tbf_params,
                                    "Created tbf");

            TEST_STEP("Delete it and check that the default root is back");
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted tbf");
            break;

        case QDISC_CASE_KIND_SWITCH:
        {
            static const char *const params[] = { "delay", "1000", NULL };

            TEST_STEP("Create a netem root with a delay");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, params);
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));

            TEST_STEP("Switch it to tbf: delete it, then add a tbf root");
            TEST_SUBSTEP("Configurator refuses a local delete and add of the "
                         "root in one commit (the root has a read-only "
                         "handle leaf), so this is the documented way");
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_TBF,
                           qdisc_tbf_params);
            TEST_SUBSTEP("Check that the root is tbf with a new handle");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_TBF,
                                  "Switched to tbf");
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle2));
            if (strcmp(handle1, handle2) == 0)
            {
                RING("Both roots have handle '%s'", handle1);
                TEST_VERDICT("The tbf root has the handle of the netem one");
            }

            TEST_STEP("Switch it to netem by setting the kind at once");
            CHECK_RC(cfg_set_instance_fmt(CFG_VAL(STRING, "netem"),
                                          TAPI_CFG_QDISC_ROOT_FMT,
                                          pco_iut->ta, QDISC_TEST_IF));
            TEST_SUBSTEP("Check that the root is netem with default "
                         "parameters: no delay");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Switched to netem");
            qdisc_check_root_param(pco_iut->ta, "delay", "0",
                                   "Switched to netem");

            TEST_STEP("Check that setting the kind to tbf fails: tbf needs "
                      "its rate and limit");
            rc = cfg_set_instance_fmt(CFG_VAL(STRING, "tbf"),
                                      TAPI_CFG_QDISC_ROOT_FMT,
                                      pco_iut->ta, QDISC_TEST_IF);
            if (TE_RC_GET_ERROR(rc) != TE_EINVAL)
                TEST_VERDICT("Switching to tbf without its parameters "
                             "returned %r instead of TE_EINVAL", rc);
            TEST_SUBSTEP("Check that the root is still netem");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Refused switch to tbf");
            break;
        }

        case QDISC_CASE_DEFAULT_DEL:
            TEST_STEP("Delete the root qdisc of the new interface, which is "
                      "the default one");
            rc = tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF);
            if (rc != 0)
                TEST_VERDICT("Deleting the default root returned %r", rc);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted default root");
            break;

        case QDISC_CASE_CLSACT:
            TEST_STEP("Add clsact and check that it is listed");
            CHECK_RC(tapi_cfg_qdisc_clsact_add(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_clsact(pco_iut->ta, true, "Added clsact");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Root next to added clsact");

            TEST_STEP("Add a netem root next to it and check that both "
                      "exist");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, NULL);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Root added next to clsact");
            qdisc_check_clsact(pco_iut->ta, true, "Root added next to clsact");
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));

            TEST_STEP("Delete clsact and check that the root stays with its "
                      "handle");
            CHECK_RC(tapi_cfg_qdisc_clsact_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_clsact(pco_iut->ta, false,
                               "Deleted clsact next to root");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Deleted clsact next to root");
            qdisc_check_root_handle(pco_iut->ta, handle1,
                                    "Deleted clsact next to root");

            TEST_STEP("Add clsact again and check that the root stays with "
                      "its handle");
            CHECK_RC(tapi_cfg_qdisc_clsact_add(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_clsact(pco_iut->ta, true, "Added clsact next to root");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Added clsact next to root");
            qdisc_check_root_handle(pco_iut->ta, handle1,
                                    "Added clsact next to root");

            TEST_STEP("Delete the root and check that clsact stays");
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted root next to clsact");
            qdisc_check_clsact(pco_iut->ta, true, "Deleted root");

            TEST_STEP("Delete clsact and check that it is gone");
            CHECK_RC(tapi_cfg_qdisc_clsact_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_clsact(pco_iut->ta, false, "Deleted clsact");
            break;

        case QDISC_CASE_OLD_TAPI:
            TEST_STEP("Set the kind of the root with the earlier TAPI: the "
                      "root is pending");
            TEST_SUBSTEP("While it is pending, Configurator refuses every "
                         "read of an instance value, so only calls of this "
                         "TAPI that do not read one are made until it is "
                         "enabled");
            CHECK_RC(tapi_cfg_qdisc_set_kind(pco_iut->ta, QDISC_TEST_IF,
                                             TAPI_CFG_QDISC_KIND_NETEM));
            qdisc_check_enabled(pco_iut->ta, false, "Pending root");

            TEST_STEP("Check that getting the kind and synchronizing the "
                      "qdiscs are refused");
            {
                tapi_cfg_qdisc_kind_t kind;

                qdisc_check_busy(tapi_cfg_qdisc_get_kind(pco_iut->ta,
                                                         QDISC_TEST_IF,
                                                         &kind),
                                 "Getting the kind");
            }
            qdisc_check_busy(tapi_cfg_qdisc_sync(pco_iut->ta, QDISC_TEST_IF),
                             "Synchronizing the qdiscs");

            TEST_STEP("Queue a delay of 1000 us and enable the root");
            CHECK_RC(tapi_cfg_qdisc_set_param(pco_iut->ta, QDISC_TEST_IF,
                                              "delay", "1000"));
            CHECK_RC(tapi_cfg_qdisc_enable(pco_iut->ta, QDISC_TEST_IF));

            TEST_STEP("Check that the root is enabled netem with the delay");
            qdisc_check_enabled(pco_iut->ta, true, "Enabled root");
            {
                tapi_cfg_qdisc_kind_t kind;

                CHECK_RC(tapi_cfg_qdisc_get_kind(pco_iut->ta, QDISC_TEST_IF,
                                                 &kind));
                if (kind != TAPI_CFG_QDISC_KIND_NETEM)
                {
                    RING("The kind is %s", qdisc_kind_name(kind));
                    TEST_VERDICT("Enabled root: unexpected kind");
                }
            }
            qdisc_check_netem_delay(pco_iut->ta, 1000, "Enabled root");

            TEST_STEP("Set a delay of 2000 us: it is applied at once");
            CHECK_RC(tapi_cfg_qdisc_set_param(pco_iut->ta, QDISC_TEST_IF,
                                              "delay", "2000"));
            qdisc_check_netem_delay(pco_iut->ta, 2000, "Changed root");

            TEST_STEP("Disable the root and check that it is not enabled");
            CHECK_RC(tapi_cfg_qdisc_disable(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_enabled(pco_iut->ta, false, "Disabled root");
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Disabled root");
            break;

        case QDISC_CASE_RESTORE_ADD:
            TEST_STEP("Create a backup and add a netem root");
            qdisc_backup_create(pco_iut->ta, &backup);
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, NULL);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Added netem");

            TEST_STEP("Restore the backup and check that the default root is "
                      "back");
            CHECK_RC(cfg_restore_backup(backup));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Restored backup");
            break;

        case QDISC_CASE_RESTORE_DEL:
        {
            static const char *const params[] = { "delay", "1000", NULL };
            tapi_cfg_qdisc_kind_t kind;

            TEST_STEP("Add a netem root with a delay, create a backup and "
                      "delete the root");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, params);
            qdisc_backup_create(pco_iut->ta, &backup);
            CHECK_RC(tapi_cfg_qdisc_root_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted netem");

            TEST_STEP("Restore the backup and check that the netem root is "
                      "back with its delay");
            CHECK_RC(cfg_restore_backup(backup));
            CHECK_RC(tapi_cfg_qdisc_root_get_kind(pco_iut->ta, QDISC_TEST_IF,
                                                  &kind));
            if (kind != TAPI_CFG_QDISC_KIND_NETEM)
            {
                RING("The root qdisc is %s", qdisc_kind_name(kind));
                TEST_VERDICT("Restore did not re-create the netem root");
            }
            qdisc_check_root_param(pco_iut->ta, "delay", "1000",
                                   "Restored netem");
            break;
        }

        case QDISC_CASE_ROLLBACK:
        {
            static const char *const params[] = { "delay", "1000", NULL };

            TEST_STEP("Add a netem root with a delay and change the delay");
            qdisc_root_add(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM, params);
            CHECK_RC(tapi_cfg_qdisc_root_set_param(pco_iut->ta,
                                                   QDISC_TEST_IF,
                                                   "delay", "2000"));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "Added netem");

            TEST_STEP("End the test with the root and the veth pair: Tester "
                      "rolls back the configuration history, which deletes "
                      "both, and the next iteration checks that");
            keep_if = true;
            break;
        }

        case QDISC_CASE_MQPRIO:
        {
            bool offload;
            unsigned int i;

            TEST_STEP("Create an mqprio root with 2 TCs of one queue each");
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_MQPRIO,
                                  "Created mqprio");

            TEST_STEP("Check that it reads back as created, is not "
                      "offloaded and has a handle");
            qdisc_mqprio_check(pco_iut->ta, &mq,
                               "Read-back of a created mqprio differs from "
                               "it", &offload);
            if (offload)
                TEST_VERDICT("A software mqprio is reported as offloaded");
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));
            RING("The handle of the mqprio root is '%s'", handle1);
            if (handle1[0] == '\0')
                TEST_VERDICT("A created mqprio has no handle");

            TEST_STEP("Check that every Tx queue has a qdisc under it");
            for (i = 0; i < QDISC_TEST_TXQ; i++)
            {
                CHECK_RC(tapi_cfg_txq_qdisc_get(pco_iut->ta, QDISC_TEST_IF,
                                                i, &kind));
                RING("Tx queue %u has a qdisc of kind '%s'", i, kind);
                if (kind[0] == '\0')
                    TEST_VERDICT("A Tx queue has no qdisc under mqprio");
                free(kind);
                kind = NULL;
            }

            TEST_STEP("Delete it and check that the default root is back");
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted mqprio");
            break;
        }

        case QDISC_CASE_MQPRIO_REPLACE:
        {
            unsigned int i;

            TEST_STEP("Create an mqprio root with 2 TCs");
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));

            TEST_STEP("Replace it with one whose priority map is swapped");
            mq2 = mq;
            for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
                mq2.map[i] = (mq.map[i] + 1) % mq.num_tc;
            CHECK_RC(tapi_cfg_mqprio_set(pco_iut->ta, QDISC_TEST_IF, &mq2));

            TEST_STEP("Check that the new one reads back, with a new "
                      "handle: mqprio cannot be changed in place");
            qdisc_mqprio_check(pco_iut->ta, &mq2,
                               "Read-back of a replaced mqprio differs from "
                               "the new one", NULL);
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle2));
            if (strcmp(handle1, handle2) == 0)
            {
                RING("Both mqprio roots have handle '%s'", handle1);
                TEST_VERDICT("Replaced mqprio has the handle of the "
                             "previous one");
            }

            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            break;
        }

        case QDISC_CASE_MQPRIO_REPLACE_FAIL:
            TEST_STEP("Create an mqprio root with 2 TCs");
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);

            TEST_STEP("Replace it with one whose second TC has as many "
                      "queues as the interface from queue 1, the last of "
                      "which the interface does not have: the kernel "
                      "refuses it with EINVAL");
            mq2 = mq;
            mq2.count[1] = QDISC_TEST_TXQ;
            mq2.offset[1] = 1;
            rc = tapi_cfg_mqprio_set(pco_iut->ta, QDISC_TEST_IF, &mq2);
            if (TE_RC_GET_ERROR(rc) != TE_EINVAL ||
                TE_RC_GET_MODULE(rc) != TE_TA_UNIX)
            {
                TEST_VERDICT("Replace with queues the interface does not "
                             "have returned %r instead of TE_EINVAL from "
                             "the agent", rc);
            }

            TEST_STEP("Check that the previous mqprio is in place");
            qdisc_mqprio_check(pco_iut->ta, &mq,
                               "Refused replace changed the qdisc", NULL);

            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            break;

        case QDISC_CASE_MQPRIO_ERRNO:
        {
            unsigned int i;

            TEST_STEP("Check that the TAPI refuses an mqprio with priority 0 "
                      "mapped to TC 2 of 2 with TE_EINVAL before any "
                      "request");
            qdisc_mqprio_make(2, &mq);
            mq.map[0] = 2;
            rc = tapi_cfg_mqprio_add(pco_iut->ta, QDISC_TEST_IF, &mq);
            if (rc == 0)
                TEST_VERDICT("TAPI accepted a map value not below num_tc");
            if (rc != TE_RC(TE_TAPI, TE_EINVAL))
            {
                TEST_VERDICT("TAPI refused a map value not below num_tc "
                             "with %r instead of TE_EINVAL", rc);
            }
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "mqprio refused by the TAPI");

            TEST_STEP("Check that the agent refuses a replace of an mqprio "
                      "root by such an mqprio before any request");
            TEST_SUBSTEP("The kernel refuses it too, but only after the "
                         "agent has deleted the mqprio in place, which is "
                         "then created again with another handle: the "
                         "handle must stay");
            if (cfg_find_str("/agent/interface/tc/qdisc/mqprio",
                             &handle) != 0)
                TEST_SKIP("mqprio is not supported");
            qdisc_mqprio_make(2, &mq2);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq2);
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle1));
            TEST_SUBSTEP("Set the TC of priority 0 locally and commit the "
                         "root");
            CHECK_RC(cfg_set_instance_local_fmt(CFG_VAL(UINT8, mq.map[0]),
                                                QDISC_MQPRIO_FMT "/map:0",
                                                pco_iut->ta, QDISC_TEST_IF));
            rc = cfg_commit_fmt(TAPI_CFG_QDISC_ROOT_FMT, pco_iut->ta,
                                QDISC_TEST_IF);
            if (rc == 0)
            {
                TEST_VERDICT("Agent accepted a replace with a map value not "
                             "below num_tc");
            }
            if (rc != TE_RC(TE_TA_UNIX, TE_EINVAL))
            {
                TEST_VERDICT("Agent refused a replace with a map value not "
                             "below num_tc with %r instead of TE_EINVAL", rc);
            }
            CHECK_RC(tapi_cfg_qdisc_root_get_handle(pco_iut->ta,
                                                    QDISC_TEST_IF,
                                                    &handle2));
            if (strcmp(handle1, handle2) != 0)
            {
                RING("The handle changed from '%s' to '%s'", handle1,
                     handle2);
                TEST_VERDICT("Agent sent a map value not below num_tc");
            }
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));

            TEST_STEP("Check that the agent refuses such an mqprio at the "
                      "commit of a local addition, and that Configurator "
                      "rolls the addition back: add the root and set its "
                      "leaves locally, as the TAPI does, and commit it");
            CHECK_RC(cfg_add_instance_local_fmt(NULL,
                                                CFG_VAL(STRING, "mqprio"),
                                                TAPI_CFG_QDISC_ROOT_FMT,
                                                pco_iut->ta, QDISC_TEST_IF));
            TEST_SUBSTEP("Find the mqprio node and the TCs, so that their "
                         "leaves are created under the root added locally");
            CHECK_RC(cfg_find_fmt(&handle, QDISC_MQPRIO_FMT,
                                  pco_iut->ta, QDISC_TEST_IF));
            for (i = 0; i < mq.num_tc; i++)
            {
                CHECK_RC(cfg_find_fmt(&handle, QDISC_MQPRIO_FMT "/tc:%u",
                                      pco_iut->ta, QDISC_TEST_IF, i));
            }
            CHECK_RC(cfg_set_instance_local_fmt(CFG_VAL(UINT8, mq.num_tc),
                                                QDISC_MQPRIO_FMT "/num_tc:",
                                                pco_iut->ta, QDISC_TEST_IF));
            CHECK_RC(cfg_set_instance_local_fmt(CFG_VAL(UINT8, mq.map[0]),
                                                QDISC_MQPRIO_FMT "/map:0",
                                                pco_iut->ta, QDISC_TEST_IF));
            for (i = 0; i < mq.num_tc; i++)
            {
                CHECK_RC(cfg_set_instance_local_fmt(
                             CFG_VAL(UINT16, mq.count[i]),
                             QDISC_MQPRIO_FMT "/tc:%u/count:",
                             pco_iut->ta, QDISC_TEST_IF, i));
                CHECK_RC(cfg_set_instance_local_fmt(
                             CFG_VAL(UINT16, mq.offset[i]),
                             QDISC_MQPRIO_FMT "/tc:%u/offset:",
                             pco_iut->ta, QDISC_TEST_IF, i));
            }
            rc = cfg_commit_fmt(TAPI_CFG_QDISC_ROOT_FMT, pco_iut->ta,
                                QDISC_TEST_IF);
            if (rc == 0)
                TEST_VERDICT("Agent accepted a map value not below num_tc");
            if (TE_RC_GET_ERROR(rc) == TE_EOPNOTSUPP)
                TEST_SKIP("mqprio is not supported");
            if (rc != TE_RC(TE_TA_UNIX, TE_EINVAL))
            {
                TEST_VERDICT("Agent refused a map value not below num_tc "
                             "with %r instead of TE_EINVAL", rc);
            }

            TEST_STEP("Check that the refused commit rolled the local "
                      "addition back, and the root is the default one");
            rc = cfg_find_fmt(&handle, TAPI_CFG_QDISC_ROOT_FMT,
                              pco_iut->ta, QDISC_TEST_IF);
            if (rc == 0)
                TEST_VERDICT("Refused add left a root");
            if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
                TEST_FAIL("Failed to look up the root qdisc: %r", rc);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "mqprio refused by the agent");
            break;
        }

        case QDISC_CASE_MQPRIO_CHANNELS:
        {
            tapi_cfg_mqprio got;
            unsigned int i;

            TEST_STEP("Create an mqprio root with 2 TCs at queues 0 and 1");
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);

            TEST_STEP("Reduce the Tx channels to 1 and check that mqprio "
                      "reads back as the kernel changed it: TC 1 has no "
                      "queue, so its priorities are mapped to TC 0");
            qdisc_test_if_txq_set(pco_iut->ta, 1);
            CHECK_RC(tapi_cfg_mqprio_get(pco_iut->ta, QDISC_TEST_IF, &got,
                                         NULL));
            for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
            {
                if (got.map[i] != 0)
                {
                    RING("Priority %u is mapped to TC %u with 1 Tx queue", i,
                         got.map[i]);
                    break;
                }
            }
            if (got.num_tc != mq.num_tc || i < TAPI_CFG_MQPRIO_PRIOS)
            {
                RING("mqprio reads back %u TCs with 1 Tx queue",
                     got.num_tc);
                TEST_VERDICT("Read-back does not follow the netdev");
            }

            TEST_STEP("Give the interface %d Tx channels again, set the "
                      "original mqprio and check that it reads back",
                      QDISC_TEST_TXQ);
            TEST_SUBSTEP("It differs from what is read back, so it is "
                         "created again");
            qdisc_test_if_txq_set(pco_iut->ta, QDISC_TEST_TXQ);
            CHECK_RC(tapi_cfg_mqprio_set(pco_iut->ta, QDISC_TEST_IF, &mq));
            qdisc_mqprio_check(pco_iut->ta, &mq,
                               "Setting the original mqprio again did not "
                               "re-create it", NULL);

            TEST_STEP("Replace it with one whose TC 0 is at the last queue "
                      "and TC 1 at queue 0");
            mq2 = mq;
            mq2.offset[0] = QDISC_TEST_TXQ - 1;
            mq2.offset[1] = 0;
            CHECK_RC(tapi_cfg_mqprio_set(pco_iut->ta, QDISC_TEST_IF, &mq2));
            qdisc_mqprio_check(pco_iut->ta, &mq2,
                               "Read-back of an mqprio with TC 0 at the last "
                               "queue differs from it", NULL);

            TEST_STEP("Reduce the Tx channels to 1 and check that mqprio "
                      "reads back no TCs: the kernel drops them all once "
                      "the queue range of TC 0 no longer fits");
            qdisc_test_if_txq_set(pco_iut->ta, 1);
            CHECK_RC(tapi_cfg_mqprio_get(pco_iut->ta, QDISC_TEST_IF, &got,
                                         NULL));
            if (got.num_tc != 0)
            {
                RING("mqprio reads back %u TCs with 1 Tx queue",
                     got.num_tc);
                TEST_VERDICT("Read-back does not follow the netdev with TC 0 "
                             "at the last queue");
            }

            TEST_STEP("Give the interface %d Tx channels again, set that "
                      "mqprio again and check that it reads back",
                      QDISC_TEST_TXQ);
            TEST_SUBSTEP("The mqprio in place, with no TCs, cannot be "
                         "created again if the new one is refused, which "
                         "does not prevent the new one");
            qdisc_test_if_txq_set(pco_iut->ta, QDISC_TEST_TXQ);
            CHECK_RC(tapi_cfg_mqprio_set(pco_iut->ta, QDISC_TEST_IF, &mq2));
            qdisc_mqprio_check(pco_iut->ta, &mq2,
                               "Setting the original mqprio again did not "
                               "re-create it with TC 0 at the last queue",
                               NULL);

            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            break;
        }

        case QDISC_CASE_MQPRIO_RESTORE:
            qdisc_mqprio_make(2, &mq);

            TEST_STEP("Create a backup, add an mqprio root, restore the "
                      "backup and check that the default root is back");
            qdisc_backup_create(pco_iut->ta, &backup);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);
            CHECK_RC(cfg_restore_backup(backup));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Restored backup without mqprio");
            CHECK_RC(cfg_release_backup(&backup));

            TEST_STEP("Add an mqprio root, create a backup, delete the root, "
                      "restore the backup and check that the mqprio root is "
                      "back as it was");
            CHECK_RC(tapi_cfg_mqprio_add(pco_iut->ta, QDISC_TEST_IF, &mq));
            qdisc_backup_create(pco_iut->ta, &backup);
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            CHECK_RC(cfg_restore_backup(backup));
            qdisc_mqprio_check(pco_iut->ta, &mq,
                               "Restore did not re-create mqprio", NULL);
            CHECK_RC(cfg_release_backup(&backup));
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));

            TEST_STEP("Add an mqprio root, create a backup, switch the root "
                      "to netem by setting its kind, restore the backup and "
                      "check that the mqprio root is back as it was");
            TEST_SUBSTEP("The restore sets the mqprio leaves of the root, "
                         "which are listed whatever its kind");
            CHECK_RC(tapi_cfg_mqprio_add(pco_iut->ta, QDISC_TEST_IF, &mq));
            qdisc_backup_create(pco_iut->ta, &backup);
            CHECK_RC(cfg_set_instance_fmt(CFG_VAL(STRING, "netem"),
                                          TAPI_CFG_QDISC_ROOT_FMT,
                                          pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_NETEM,
                                  "mqprio switched to netem");
            CHECK_RC(cfg_restore_backup(backup));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_MQPRIO,
                                  "Restored mqprio over netem");
            qdisc_mqprio_check(pco_iut->ta, &mq,
                               "Restore did not bring mqprio back over "
                               "netem", NULL);

            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            break;

        case QDISC_CASE_MQPRIO_CLSACT:
            TEST_STEP("Add clsact, then an mqprio root, and check that both "
                      "exist");
            CHECK_RC(tapi_cfg_qdisc_clsact_add(pco_iut->ta, QDISC_TEST_IF));
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_MQPRIO,
                                  "mqprio added next to clsact");
            qdisc_check_clsact(pco_iut->ta, true,
                               "mqprio added next to clsact");

            TEST_STEP("Delete the mqprio root and check that clsact stays");
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, QDISC_TEST_IF));
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_DEFAULT,
                                  "Deleted mqprio next to clsact");
            qdisc_check_clsact(pco_iut->ta, true, "Deleted mqprio");

            CHECK_RC(tapi_cfg_qdisc_clsact_del(pco_iut->ta, QDISC_TEST_IF));
            break;

        case QDISC_CASE_MQPRIO_ROLLBACK:
            TEST_STEP("Add an mqprio root with 2 TCs");
            qdisc_mqprio_make(2, &mq);
            qdisc_mqprio_add_or_skip(pco_iut->ta, &mq);
            qdisc_check_root_kind(pco_iut->ta, TAPI_CFG_QDISC_KIND_MQPRIO,
                                  "Added mqprio");

            TEST_STEP("End the test with the root and the veth pair: Tester "
                      "rolls back the configuration history, which deletes "
                      "both, and the next iteration checks that");
            keep_if = true;
            break;
    }

    TEST_SUCCESS;

cleanup:
    if (if_created && !keep_if)
        CLEANUP_CHECK_RC(tapi_cfg_base_if_del_veth(pco_iut->ta,
                                                   QDISC_TEST_IF));
    if (backup != NULL)
        CLEANUP_CHECK_RC(cfg_release_backup(&backup));

    free(backup);
    free(handle1);
    free(handle2);
    free(kind);

    TEST_END;
}
