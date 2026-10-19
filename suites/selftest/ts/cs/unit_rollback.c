/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Test Environment
 *
 * Check the rollback of a unit in Configurator
 */

/** @page unit_rollback Check the rollback of a unit
 *
 * @objective Check that restoring a backup from the configuration history
 *            rolls the changes of a unit (an mqprio root qdisc, ETS) made
 *            after the backup back in one commit.
 *
 * The test restores its backups with cfg_restore_backup_history(), which
 * fails instead of falling back to the backup file as cfg_restore_backup()
 * does, so a failed rollback fails the test. A change of a unit is a
 * sequence of sets of its leaves; the history rollback reverts them as one
 * commit of the unit, so the agent applies the previous configuration
 * once.
 *
 * The mqprio scenarios work on one end of a veth pair the test creates,
 * not on the IUT interface, and delete the pair at the end. They give it
 * @c UNIT_ROLLBACK_TXQ Tx queues and create software mqprio qdiscs (no
 * hardware offload) with 2 traffic classes of one queue each; they are
 * skipped if the veth cannot have that many Tx queues.
 *
 * The @c mqprio scenario counts the re-creations of the qdisc by its
 * handle. The agent creates every mqprio with a handle chosen by the
 * kernel, which takes it from one counter for all interfaces: the major
 * grows by one per creation attempt, and comes back to @c 8000: after
 * @c fffe:. So, if nothing else creates a qdisc on the host meanwhile, a
 * rollback which re-creates the previous mqprio once gives it the major
 * of the replaced one plus one; a rollback which applies the leaves one
 * by one goes through many more creations.
 *
 * The @c mqprio_add scenario checks the end state: the history rollback
 * does not commit the sets of the leaves of the added mqprio (they go
 * back to the defaults they had before the addition, which the agent
 * would refuse) and deletes the qdisc.
 *
 * The @c ets scenario runs on the IUT interface and is skipped if it has
 * no ETS. It checks the end state only: no ETS driver reports the number
 * of its configuration requests.
 *
 * @par Scenario:
 */

#define TE_TEST_NAME    "cs/unit_rollback"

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

#include "tapi_cfg_base.h"
#include "tapi_cfg_ets.h"
#include "tapi_cfg_if_chan.h"
#include "tapi_cfg_mqprio.h"
#include "tapi_cfg_qdisc.h"
#include "tapi_test.h"
#include "tapi_env.h"

/** Name of the test interface of the mqprio scenarios: a veth end */
#define UNIT_ROLLBACK_IF "te_qd0"

/** Name of the other end of the veth pair */
#define UNIT_ROLLBACK_PEER "te_qd1"

/** Number of Tx queues the mqprio scenarios give the test interface */
#define UNIT_ROLLBACK_TXQ 2

/** First priority mapped to Traffic Class 1 by the ets scenario */
#define UNIT_ROLLBACK_TC1_PRIO 4

/** Bandwidth of each of the two TCs of the ets scenario, percent */
#define UNIT_ROLLBACK_TC_BW_EQUAL 50

/** Bandwidth of TC 0 if the equal split is the original configuration */
#define UNIT_ROLLBACK_TC0_BW_ALT 60

/** Bandwidth of TC 1 if the equal split is the original configuration */
#define UNIT_ROLLBACK_TC1_BW_ALT 40

/** Bandwidth of the only Traffic Class, percent */
#define UNIT_ROLLBACK_TC_BW_ALL 100

/** Scenarios */
typedef enum unit_rollback_case {
    UNIT_ROLLBACK_CASE_MQPRIO,
    UNIT_ROLLBACK_CASE_MQPRIO_ADD,
    UNIT_ROLLBACK_CASE_ETS,
} unit_rollback_case;

#define UNIT_ROLLBACK_CASE_MAPPING_LIST \
    { "mqprio", UNIT_ROLLBACK_CASE_MQPRIO },            \
    { "mqprio_add", UNIT_ROLLBACK_CASE_MQPRIO_ADD },    \
    { "ets", UNIT_ROLLBACK_CASE_ETS }

/**
 * Create the veth pair whose first end is the test interface, and give it
 * @c UNIT_ROLLBACK_TXQ Tx queues, or skip the test if it cannot have
 * them.
 *
 * @param ta        Test Agent.
 * @param created   Set to @c true as soon as the pair exists, so that
 *                  cleanup deletes it even if a later step fails.
 */
static void
unit_rollback_if_create(const char *ta, bool *created)
{
    cfg_handle handle;
    te_errno rc;
    int max;

    if (cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta,
                     UNIT_ROLLBACK_IF) == 0)
    {
        *created = true;
        TEST_VERDICT("The test interface exists before the test");
    }

    rc = tapi_cfg_base_if_add_veth(ta, UNIT_ROLLBACK_IF, UNIT_ROLLBACK_PEER);
    if (rc != 0 &&
        cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta,
                     UNIT_ROLLBACK_IF) != 0)
    {
        RING("The veth pair cannot be created: %r", rc);
        TEST_SKIP("Cannot create a veth pair");
    }
    *created = true;
    CHECK_RC(rc);

    CHECK_RC(tapi_cfg_if_chan_max_get(ta, UNIT_ROLLBACK_IF,
                                      TAPI_CFG_IF_CHAN_TX, &max));
    if (max < UNIT_ROLLBACK_TXQ)
    {
        RING("The veth pair can have %d Tx queues", max);
        TEST_SKIP("The veth pair cannot have enough Tx queues");
    }
    CHECK_RC(tapi_cfg_if_chan_cur_set(ta, UNIT_ROLLBACK_IF,
                                      TAPI_CFG_IF_CHAN_TX,
                                      UNIT_ROLLBACK_TXQ));
}

/**
 * Create a backup with the test interfaces synchronized first: their IPv6
 * link-local addresses appear after Configurator read them, and a backup
 * without them would differ from the configuration after the rollback,
 * which would fail the restore from the history.
 *
 * @param ta        Test Agent.
 * @param backup    Where to store the backup name; release the backup
 *                  with cfg_release_backup().
 */
static void
unit_rollback_backup_create(const char *ta, char **backup)
{
    CHECK_RC(cfg_synchronize_fmt(true, "/agent:%s/interface:%s",
                                 ta, UNIT_ROLLBACK_IF));
    CHECK_RC(cfg_synchronize_fmt(true, "/agent:%s/interface:%s",
                                 ta, UNIT_ROLLBACK_PEER));
    CHECK_RC(cfg_create_backup(backup));
}

/**
 * Restore a backup from the history only and check that it succeeds. If
 * it fails, restore the backup file, so that the test leaves the
 * configuration as it was.
 *
 * @param backup    Backup name.
 */
static void
unit_rollback_restore(const char *backup)
{
    te_errno rc = cfg_restore_backup_history(backup);

    if (rc != 0)
    {
        ERROR("Restoring the backup from the history failed: %r", rc);
        rc = cfg_restore_backup_nohistory(backup);
        if (rc != 0)
            ERROR("Restoring the backup file failed: %r", rc);
        TEST_VERDICT("Rollback from the history failed");
    }
}

/**
 * Make a software mqprio with 2 TCs of one queue each, TC @c i at queue
 * @c i, and priorities spread round-robin over the TCs.
 *
 * @param cfg   Configuration to fill in.
 */
static void
unit_rollback_mqprio_make(tapi_cfg_mqprio *cfg)
{
    unsigned int i;

    memset(cfg, 0, sizeof(*cfg));
    cfg->hw = false;
    cfg->mode = TAPI_CFG_MQPRIO_MODE_NONE;
    cfg->shaper = TAPI_CFG_MQPRIO_SHAPER_NONE;
    cfg->num_tc = 2;
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
        cfg->map[i] = i % cfg->num_tc;
    for (i = 0; i < cfg->num_tc; i++)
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
unit_rollback_mqprio_add_or_skip(const char *ta, const tapi_cfg_mqprio *cfg)
{
    te_errno rc = tapi_cfg_mqprio_add(ta, UNIT_ROLLBACK_IF, cfg);

    if (TE_RC_GET_ERROR(rc) == TE_EOPNOTSUPP)
        TEST_SKIP("mqprio is not supported");
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        TEST_SKIP("mqprio is not supported by the kernel");
    CHECK_RC(rc);
}

/**
 * Check that the root qdisc is mqprio with the expected configuration of
 * a software mqprio: the queues of the TCs below @c num_tc and all the
 * priorities. Every difference is logged.
 *
 * @param ta        Test Agent.
 * @param expected  Expected configuration.
 * @param verdict   Verdict if the root is not mqprio or differs.
 */
static void
unit_rollback_mqprio_check(const char *ta, const tapi_cfg_mqprio *expected,
                           const char *verdict)
{
    tapi_cfg_mqprio got;
    bool equal = true;
    unsigned int i;
    te_errno rc;

    rc = tapi_cfg_mqprio_get(ta, UNIT_ROLLBACK_IF, &got, NULL);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        RING("The root qdisc is not mqprio");
        TEST_VERDICT("%s", verdict);
    }
    CHECK_RC(rc);

#define UNIT_ROLLBACK_CMP(field_, fmt_, ...) \
    do {                                                            \
        if (got.field_ != expected->field_)                         \
        {                                                           \
            RING("mqprio " fmt_ " is %u instead of %u",             \
                 ##__VA_ARGS__, (unsigned int)got.field_,           \
                 (unsigned int)expected->field_);                   \
            equal = false;                                          \
        }                                                           \
    } while (0)

    UNIT_ROLLBACK_CMP(hw, "hw");
    UNIT_ROLLBACK_CMP(num_tc, "num_tc");
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
        UNIT_ROLLBACK_CMP(map[i], "TC of priority %u", i);
    for (i = 0; i < expected->num_tc; i++)
    {
        UNIT_ROLLBACK_CMP(count[i], "count of TC %u", i);
        UNIT_ROLLBACK_CMP(offset[i], "offset of TC %u", i);
    }

#undef UNIT_ROLLBACK_CMP

    if (!equal)
        TEST_VERDICT("%s", verdict);
}

/**
 * Get the major number of the handle of the root qdisc.
 *
 * @param ta    Test Agent.
 *
 * @return Major number.
 */
static unsigned long
unit_rollback_root_major(const char *ta)
{
    char *handle = NULL;
    char *end = NULL;
    unsigned long major;

    CHECK_RC(tapi_cfg_qdisc_root_get_handle(ta, UNIT_ROLLBACK_IF, &handle));
    major = strtoul(handle, &end, 16);
    if (end == handle || *end != ':')
    {
        RING("The handle of the root qdisc is '%s'", handle);
        free(handle);
        TEST_FAIL("Unexpected handle of the root qdisc");
    }
    RING("The handle of the root qdisc is '%s'", handle);
    free(handle);

    return major;
}

/**
 * Make an ETS configuration which differs from the original one in the
 * Traffic Class bandwidths and TSAs and the Priority to Traffic Class
 * mapping.
 *
 * With at least two Traffic Classes, priorities 0-3 go to TC 0 and 4-7 to
 * TC 1, both scheduled by ETS with 50% each (60% and 40% if that is the
 * original configuration). With one Traffic Class, all priorities go to
 * TC 0, and its TSA switches between ETS (100%) and strict priority.
 * Other Traffic Classes are strict priority with no bandwidth.
 *
 * @param origin    Original ETS state.
 * @param target    Where to store the new configuration.
 */
static void
unit_rollback_ets_make(const tapi_dcb_ets_state *origin,
                       tapi_dcb_ets_config *target)
{
    unsigned int i;

    *target = origin->config;

    memset(target->tc_bw, 0, sizeof(target->tc_bw));
    memset(target->tc_tsa, TAPI_DCB_TSA_STRICT, sizeof(target->tc_tsa));
    memset(target->prio_tc, 0, sizeof(target->prio_tc));

    if (origin->ets_cap >= 2)
    {
        for (i = UNIT_ROLLBACK_TC1_PRIO; i < TAPI_DCB_NUM_PRIORITIES; i++)
            target->prio_tc[i] = 1;

        target->tc_tsa[0] = TAPI_DCB_TSA_ETS;
        target->tc_tsa[1] = TAPI_DCB_TSA_ETS;
        target->tc_bw[0] = UNIT_ROLLBACK_TC_BW_EQUAL;
        target->tc_bw[1] = UNIT_ROLLBACK_TC_BW_EQUAL;

        if (tapi_dcb_ets_config_equal(target, &origin->config))
        {
            target->tc_bw[0] = UNIT_ROLLBACK_TC0_BW_ALT;
            target->tc_bw[1] = UNIT_ROLLBACK_TC1_BW_ALT;
        }
    }
    else if (origin->config.tc_tsa[0] != TAPI_DCB_TSA_ETS)
    {
        target->tc_tsa[0] = TAPI_DCB_TSA_ETS;
        target->tc_bw[0] = UNIT_ROLLBACK_TC_BW_ALL;
    }
}

int
main(int argc, char *argv[])
{
    rcf_rpc_server *pco_iut = NULL;
    const struct if_nameindex *iut_if = NULL;
    unit_rollback_case test_case;
    bool if_created = false;
    bool restore_ets = false;
    tapi_cfg_mqprio mq;
    tapi_cfg_mqprio mq2;
    tapi_dcb_ets_state origin_ets;
    tapi_dcb_ets_state ets;
    tapi_dcb_ets_config target_ets;
    tapi_cfg_qdisc_kind_t kind;
    char *backup = NULL;
    unsigned long major_b;
    unsigned long major_next;
    unsigned long major;
    unsigned int i;
    bool present;

    TEST_START;

    TEST_PARAM_DOC(env, "IUT host and its interface");
    TEST_GET_PCO(pco_iut);
    TEST_GET_IF(iut_if);
    TEST_PARAM_DOC(test_case,
        "Scenario to run:",
        "- mqprio: replace an mqprio root of a veth after a backup, "
        "restore the backup: the previous mqprio is back, re-created once",
        "- mqprio_add: add an mqprio root to a veth after a backup, "
        "restore the backup: the root is the kernel default again",
        "- ets: change the ETS bandwidths, TSAs and priority mapping of the "
        "IUT interface after a backup, restore the backup: ETS is back");
    TEST_GET_ENUM_PARAM(test_case, UNIT_ROLLBACK_CASE_MAPPING_LIST);

    switch (test_case)
    {
        case UNIT_ROLLBACK_CASE_MQPRIO:
            TEST_STEP("Create a veth pair with %d Tx queues on the tested "
                      "end", UNIT_ROLLBACK_TXQ);
            unit_rollback_if_create(pco_iut->ta, &if_created);

            TEST_STEP("Add an mqprio root A with 2 TCs and create a "
                      "backup");
            unit_rollback_mqprio_make(&mq);
            unit_rollback_mqprio_add_or_skip(pco_iut->ta, &mq);
            unit_rollback_backup_create(pco_iut->ta, &backup);

            TEST_STEP("Replace it with B, whose priority map is swapped, and "
                      "read the handle of B");
            mq2 = mq;
            for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
                mq2.map[i] = (mq.map[i] + 1) % mq.num_tc;
            CHECK_RC(tapi_cfg_mqprio_set(pco_iut->ta, UNIT_ROLLBACK_IF,
                                         &mq2));
            major_b = unit_rollback_root_major(pco_iut->ta);

            TEST_STEP("Restore the backup from the history only: "
                      "Configurator rolls the change back");
            unit_rollback_restore(backup);

            TEST_STEP("Check that the root is A again");
            unit_rollback_mqprio_check(pco_iut->ta, &mq,
                                       "Rollback did not bring the "
                                       "previous mqprio back");

            TEST_STEP("Check that A was re-created once: its handle major "
                      "follows that of B");
            major = unit_rollback_root_major(pco_iut->ta);
            /*
             * The kernel gives a qdisc created without a handle the next
             * major of one counter for all interfaces, 8000: after fffe:.
             * Nothing else on the host is expected to create qdiscs while
             * the test runs.
             */
            major_next = (major_b == 0xfffe) ? 0x8000 : major_b + 1;
            if (major != major_next)
            {
                RING("The handle major is %lx: B had %lx, a single "
                     "re-creation gives %lx", major, major_b, major_next);
                TEST_VERDICT("Rollback re-created mqprio more than once");
            }

            TEST_STEP("Delete the mqprio root");
            CHECK_RC(tapi_cfg_mqprio_del(pco_iut->ta, UNIT_ROLLBACK_IF));
            break;

        case UNIT_ROLLBACK_CASE_MQPRIO_ADD:
            TEST_STEP("Create a veth pair with %d Tx queues on the tested "
                      "end and create a backup", UNIT_ROLLBACK_TXQ);
            unit_rollback_if_create(pco_iut->ta, &if_created);
            unit_rollback_backup_create(pco_iut->ta, &backup);

            TEST_STEP("Add an mqprio root");
            unit_rollback_mqprio_make(&mq);
            unit_rollback_mqprio_add_or_skip(pco_iut->ta, &mq);

            TEST_STEP("Restore the backup from the history only and check "
                      "that the root is the kernel default");
            unit_rollback_restore(backup);
            CHECK_RC(tapi_cfg_qdisc_root_get_kind(pco_iut->ta,
                                                  UNIT_ROLLBACK_IF, &kind));
            if (kind != TAPI_CFG_QDISC_KIND_DEFAULT)
                TEST_VERDICT("Rollback left a root");
            break;

        case UNIT_ROLLBACK_CASE_ETS:
            TEST_STEP("Check that the interface provides ETS and read it");
            CHECK_RC(tapi_cfg_ets_is_present(pco_iut->ta, iut_if->if_name,
                                             &present));
            if (!present)
                TEST_SKIP("ETS is not supported by the interface");
            CHECK_RC(tapi_cfg_ets_get(pco_iut->ta, iut_if->if_name,
                                      &origin_ets));
            if (origin_ets.ets_cap == 0)
                TEST_SKIP("ETS reports no supported Traffic Classes");

            TEST_STEP("Create a backup and change the ETS bandwidths, TSAs "
                      "and priority mapping");
            CHECK_RC(cfg_create_backup(&backup));
            unit_rollback_ets_make(&origin_ets, &target_ets);
            restore_ets = true;
            CHECK_RC(tapi_cfg_ets_set(pco_iut->ta, iut_if->if_name,
                                      &target_ets));
            CHECK_RC(tapi_cfg_ets_get(pco_iut->ta, iut_if->if_name, &ets));
            if (!tapi_dcb_ets_config_equal(&ets.config, &target_ets))
                TEST_VERDICT("ETS was not changed");

            TEST_STEP("Restore the backup from the history only and check "
                      "that ETS is back");
            unit_rollback_restore(backup);
            CHECK_RC(tapi_cfg_ets_get(pco_iut->ta, iut_if->if_name, &ets));
            if (!tapi_dcb_ets_config_equal(&ets.config, &origin_ets.config))
                TEST_VERDICT("Rollback did not bring ETS back");
            restore_ets = false;
            break;
    }

    TEST_SUCCESS;

cleanup:
    if (restore_ets)
        CLEANUP_CHECK_RC(tapi_cfg_ets_set(pco_iut->ta, iut_if->if_name,
                                          &origin_ets.config));
    if (if_created)
        CLEANUP_CHECK_RC(tapi_cfg_base_if_del_veth(pco_iut->ta,
                                                   UNIT_ROLLBACK_IF));
    if (backup != NULL)
        CLEANUP_CHECK_RC(cfg_release_backup(&backup));

    free(backup);

    TEST_END;
}
