/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Test Environment
 *
 * Check setting ETS and mqprio together
 */

/** @page dcb_mqprio Check setting ETS and mqprio together
 *
 * @objective Check that tapi_cfg_dcb_mqprio_apply() sets ETS and then a
 *            DCB-mode mqprio built from it, which the driver offloads,
 *            that a backup restore brings both back, and that
 *            tapi_cfg_dcb_mqprio_remove() undoes them.
 *
 * The test maps priorities 0-3 to Traffic Class 0 and 4-7 to TC 1, and
 * gives each TC one Tx queue: TC @c i at queue @c i. It is skipped if the
 * interface has no ETS, fewer than 2 Traffic Classes or Tx queues, or
 * does not support mqprio.
 *
 * @par Scenario:
 */

#define TE_TEST_NAME    "cs/dcb_mqprio"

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

#include "conf_api.h"
#include "tapi_cfg_ets.h"
#include "tapi_cfg_mqprio.h"
#include "tapi_cfg_txq.h"
#include "tapi_test.h"
#include "tapi_env.h"

/** Number of Traffic Classes the test configures */
#define DCB_MQPRIO_NUM_TC 2

/** First priority mapped to the second Traffic Class */
#define DCB_MQPRIO_TC1_PRIO 4

/** Bandwidth of TC 0, percent: half of it */
#define DCB_MQPRIO_TC0_BW 50

/** Bandwidth of TC 0, percent, if the halves are the original ETS */
#define DCB_MQPRIO_TC0_BW_ALT 60

/** Bandwidth of TC 0, percent, in the configuration with swapped TCs */
#define DCB_MQPRIO_TC0_BW_SWAPPED 70

/** Bandwidth of the two Traffic Classes together, percent */
#define DCB_MQPRIO_BW_ALL 100

/**
 * Make an ETS configuration with two Traffic Classes, both scheduled by
 * ETS. Other Traffic Classes are strict priority with no bandwidth; the
 * fields the test does not change are taken from @p origin, and willing
 * is turned off.
 *
 * @param origin    Original ETS configuration.
 * @param swap      If @c false, priorities 0-3 go to TC 0 and 4-7 to TC 1;
 *                  if @c true, the other way round.
 * @param bw0       Bandwidth of TC 0, percent; TC 1 gets the rest.
 * @param ets       Where to store the configuration.
 */
static void
dcb_mqprio_ets_make(const tapi_dcb_ets_config *origin, bool swap,
                    uint8_t bw0, tapi_dcb_ets_config *ets)
{
    unsigned int i;

    *ets = *origin;
    ets->willing = false;

    memset(ets->tc_bw, 0, sizeof(ets->tc_bw));
    memset(ets->tc_tsa, TAPI_DCB_TSA_STRICT, sizeof(ets->tc_tsa));
    for (i = 0; i < TAPI_DCB_NUM_PRIORITIES; i++)
        ets->prio_tc[i] = (i >= DCB_MQPRIO_TC1_PRIO) != swap;

    ets->tc_tsa[0] = TAPI_DCB_TSA_ETS;
    ets->tc_tsa[1] = TAPI_DCB_TSA_ETS;
    ets->tc_bw[0] = bw0;
    ets->tc_bw[1] = DCB_MQPRIO_BW_ALL - bw0;
}

/**
 * Compare the fields the test changes, and willing, of an ETS
 * configuration read back with the expected one. Every difference is
 * logged.
 *
 * @param got       Configuration read back.
 * @param expected  Expected configuration.
 *
 * @return @c true if they are equal.
 */
static bool
dcb_mqprio_ets_equal(const tapi_dcb_ets_config *got,
                     const tapi_dcb_ets_config *expected)
{
    bool equal = true;
    unsigned int i;

    if (got->willing != expected->willing)
    {
        RING("ETS willing is %u instead of %u", got->willing,
             expected->willing);
        equal = false;
    }
    for (i = 0; i < TAPI_DCB_NUM_TCS_MAX; i++)
    {
        if (got->tc_bw[i] != expected->tc_bw[i] ||
            got->tc_tsa[i] != expected->tc_tsa[i])
        {
            RING("ETS TC %u has %u%% %s instead of %u%% %s", i,
                 got->tc_bw[i], tapi_dcb_tsa2str(got->tc_tsa[i]),
                 expected->tc_bw[i], tapi_dcb_tsa2str(expected->tc_tsa[i]));
            equal = false;
        }
    }
    for (i = 0; i < TAPI_DCB_NUM_PRIORITIES; i++)
    {
        if (got->prio_tc[i] != expected->prio_tc[i])
        {
            RING("ETS maps priority %u to TC %u instead of %u", i,
                 got->prio_tc[i], expected->prio_tc[i]);
            equal = false;
        }
    }

    return equal;
}

/**
 * Check that ETS of an interface is as expected.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param expected  Expected configuration.
 * @param verdict   Verdict if it differs.
 */
static void
dcb_mqprio_ets_check(const char *ta, const char *if_name,
                     const tapi_dcb_ets_config *expected,
                     const char *verdict)
{
    tapi_dcb_ets_state got;

    CHECK_RC(tapi_cfg_ets_get(ta, if_name, &got));
    if (!dcb_mqprio_ets_equal(&got.config, expected))
        TEST_VERDICT("%s", verdict);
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
dcb_mqprio_equal(const tapi_cfg_mqprio *got, const tapi_cfg_mqprio *expected)
{
    bool equal = true;
    unsigned int i;

#define DCB_MQPRIO_CMP(field_, fmt_, ...) \
    do {                                                            \
        if (got->field_ != expected->field_)                        \
        {                                                           \
            RING("mqprio " fmt_ " is %" PRIu64 " instead of %"      \
                 PRIu64, ##__VA_ARGS__, (uint64_t)got->field_,      \
                 (uint64_t)expected->field_);                       \
            equal = false;                                          \
        }                                                           \
    } while (0)

    DCB_MQPRIO_CMP(hw, "hw");
    DCB_MQPRIO_CMP(mode, "mode");
    DCB_MQPRIO_CMP(shaper, "shaper");
    DCB_MQPRIO_CMP(num_tc, "num_tc");
    DCB_MQPRIO_CMP(min_rate_set, "send_min_rate");
    DCB_MQPRIO_CMP(max_rate_set, "send_max_rate");
    for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
        DCB_MQPRIO_CMP(map[i], "TC of priority %u", i);
    for (i = 0; i < expected->num_tc && i < TAPI_CFG_MQPRIO_MAX_TC; i++)
    {
        DCB_MQPRIO_CMP(count[i], "count of TC %u", i);
        DCB_MQPRIO_CMP(offset[i], "offset of TC %u", i);
        if (expected->min_rate_set)
            DCB_MQPRIO_CMP(min_rate[i], "min_rate of TC %u", i);
        if (expected->max_rate_set)
            DCB_MQPRIO_CMP(max_rate[i], "max_rate of TC %u", i);
    }

#undef DCB_MQPRIO_CMP

    return equal;
}

/**
 * Check that the root qdisc is an offloaded mqprio with the expected
 * configuration.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param expected  Expected configuration.
 * @param verdict   Verdict if the root is not mqprio or differs.
 */
static void
dcb_mqprio_check(const char *ta, const char *if_name,
                 const tapi_cfg_mqprio *expected, const char *verdict)
{
    tapi_cfg_mqprio got;
    bool offload;
    te_errno rc;

    rc = tapi_cfg_mqprio_get(ta, if_name, &got, &offload);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        RING("The root qdisc is not mqprio");
        TEST_VERDICT("%s", verdict);
    }
    CHECK_RC(rc);

    if (!offload)
        TEST_VERDICT("mqprio is not offloaded in DCB mode");

    if (!dcb_mqprio_equal(&got, expected))
        TEST_VERDICT("%s", verdict);
}

int
main(int argc, char *argv[])
{
    rcf_rpc_server *pco_iut = NULL;
    const struct if_nameindex *iut_if = NULL;
    tapi_dcb_ets_state origin;
    tapi_dcb_ets_config ets;
    tapi_dcb_ets_config ets_swapped;
    tapi_cfg_mqprio mq;
    tapi_cfg_mqprio mq_swapped;
    char *backup = NULL;
    bool applied = false;
    bool present;
    unsigned int txq_num;
    unsigned int i;
    int tc;

    TEST_START;

    TEST_PARAM_DOC(env, "IUT host and its interface");
    TEST_GET_PCO(pco_iut);
    TEST_GET_IF(iut_if);

    TEST_STEP("Check that the interface provides ETS");
    CHECK_RC(tapi_cfg_ets_is_present(pco_iut->ta, iut_if->if_name,
                                     &present));
    if (!present)
        TEST_SKIP("ETS is not supported by the interface");

    TEST_STEP("Read the original ETS configuration, and check that it "
              "has at least 2 Traffic Classes");
    CHECK_RC(tapi_cfg_ets_get(pco_iut->ta, iut_if->if_name, &origin));
    if (origin.ets_cap < DCB_MQPRIO_NUM_TC)
        TEST_SKIP("ETS reports fewer than 2 Traffic Classes");

    TEST_STEP("Check that the interface has at least 2 Tx queues: one for "
              "each Traffic Class");
    CHECK_RC(tapi_cfg_txq_count(pco_iut->ta, iut_if->if_name, &txq_num));
    if (txq_num < DCB_MQPRIO_NUM_TC)
    {
        RING("The interface has %u Tx queues", txq_num);
        TEST_SKIP("The interface has fewer than 2 Tx queues");
    }

    TEST_STEP("Map priorities 0-3 to TC 0 and 4-7 to TC 1, both scheduled "
              "by ETS with half of the bandwidth each (60 and 40 percent if "
              "that is the original ETS), and build a DCB-mode mqprio with "
              "2 TCs from it");
    dcb_mqprio_ets_make(&origin.config, false, DCB_MQPRIO_TC0_BW, &ets);
    if (tapi_dcb_ets_config_equal(&origin.config, &ets))
    {
        dcb_mqprio_ets_make(&origin.config, false, DCB_MQPRIO_TC0_BW_ALT,
                            &ets);
    }
    CHECK_RC(tapi_cfg_mqprio_from_ets(&ets, DCB_MQPRIO_NUM_TC, &mq));

    TEST_SUBSTEP("Also make the configuration with the TCs of the "
                 "priorities swapped and 70 and 30 percent of the "
                 "bandwidth, and its mqprio");
    dcb_mqprio_ets_make(&origin.config, true, DCB_MQPRIO_TC0_BW_SWAPPED,
                        &ets_swapped);
    CHECK_RC(tapi_cfg_mqprio_from_ets(&ets_swapped, DCB_MQPRIO_NUM_TC,
                                      &mq_swapped));

    TEST_STEP("Apply ETS and mqprio with tapi_cfg_dcb_mqprio_apply(), or "
              "skip the test if mqprio is not supported");
    applied = true;
    rc = tapi_cfg_dcb_mqprio_apply(pco_iut->ta, iut_if->if_name, &ets, &mq);
    if (TE_RC_GET_ERROR(rc) == TE_EOPNOTSUPP)
    {
        RING("mqprio is refused with %r", rc);
        TEST_SKIP("mqprio is not supported");
    }
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
    {
        RING("mqprio is refused with %r", rc);
        TEST_SKIP("mqprio is not supported by the kernel");
    }
    if (rc != 0)
        TEST_VERDICT("Failed to apply ETS and mqprio: %r", rc);

    TEST_STEP("Check that ETS reads back as set");
    dcb_mqprio_ets_check(pco_iut->ta, iut_if->if_name, &ets,
                         "ETS set before mqprio differs from the requested "
                         "one");

    TEST_STEP("Check that mqprio reads back as set, and that the driver "
              "offloads it");
    dcb_mqprio_check(pco_iut->ta, iut_if->if_name, &mq,
                     "mqprio differs from the requested one");

    TEST_STEP("Check that Tx queue i is in TC i");
    for (i = 0; i < mq.num_tc; i++)
    {
        CHECK_RC(tapi_cfg_txq_traffic_class_get(pco_iut->ta,
                                                iut_if->if_name,
                                                mq.offset[i], &tc));
        if (tc != (int)i)
        {
            RING("Tx queue %u is in TC %d instead of %u", mq.offset[i], tc,
                 i);
            TEST_VERDICT("Tx queue traffic class does not follow mqprio");
        }
    }

    TEST_STEP("Check that a backup restore brings ETS and mqprio back");
    TEST_SUBSTEP("Create a backup");
    CHECK_RC(cfg_create_backup(&backup));

    TEST_SUBSTEP("Apply the configuration with the swapped TCs and its "
                 "mqprio, and check that both read back as set");
    rc = tapi_cfg_dcb_mqprio_apply(pco_iut->ta, iut_if->if_name,
                                   &ets_swapped, &mq_swapped);
    if (rc != 0)
        TEST_VERDICT("Failed to apply the changed ETS and mqprio: %r", rc);
    dcb_mqprio_ets_check(pco_iut->ta, iut_if->if_name, &ets_swapped,
                         "Changed ETS set before mqprio differs from the "
                         "requested one");
    dcb_mqprio_check(pco_iut->ta, iut_if->if_name, &mq_swapped,
                     "Changed mqprio differs from the requested one");

    TEST_SUBSTEP("Restore the backup and check that ETS and mqprio are as "
                 "before it");
    rc = cfg_restore_backup(backup);
    if (rc != 0)
        TEST_VERDICT("Failed to restore the backup: %r", rc);
    dcb_mqprio_ets_check(pco_iut->ta, iut_if->if_name, &ets,
                         "Restore did not bring ETS and mqprio back");
    dcb_mqprio_check(pco_iut->ta, iut_if->if_name, &mq,
                     "Restore did not bring ETS and mqprio back");
    CHECK_RC(cfg_release_backup(&backup));

    TEST_STEP("Remove mqprio and restore the original ETS with "
              "tapi_cfg_dcb_mqprio_remove()");
    applied = false;
    rc = tapi_cfg_dcb_mqprio_remove(pco_iut->ta, iut_if->if_name,
                                    &origin.config);
    if (rc != 0)
        TEST_VERDICT("Failed to remove mqprio and restore ETS: %r", rc);

    TEST_STEP("Check that mqprio is gone and ETS is the original one");
    CHECK_RC(tapi_cfg_mqprio_is_present(pco_iut->ta, iut_if->if_name,
                                        &present));
    if (present)
        TEST_VERDICT("mqprio is still present after its removal");
    dcb_mqprio_ets_check(pco_iut->ta, iut_if->if_name, &origin.config,
                         "Original ETS is not restored after mqprio "
                         "removal");

    TEST_SUCCESS;

cleanup:
    if (applied)
    {
        CLEANUP_CHECK_RC(tapi_cfg_dcb_mqprio_remove(pco_iut->ta,
                                                    iut_if->if_name,
                                                    &origin.config));
    }
    if (backup != NULL)
        CLEANUP_CHECK_RC(cfg_release_backup(&backup));
    free(backup);

    TEST_END;
}
