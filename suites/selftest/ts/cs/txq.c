/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Test Environment
 *
 * Check Tx queue statistics in Configurator
 */

/** @page txq Check Tx queue statistics
 *
 * @objective Check that the Tx queues of an interface are listed with
 *            the qdiscs the root qdisc attaches to them, their counters,
 *            traffic classes, watchdog timeouts and XPS CPU masks, and
 *            that the carrier changes of an interface are counted.
 *
 * The test works on one end of a veth pair it creates, not on the IUT
 * interface, and deletes the pair at the end. A veth has as many Tx
 * channels at most as the host has possible CPUs: the test uses @c 4 Tx
 * queues, or the maximum if it is smaller, and skips if the veth cannot
 * have @c 2.
 *
 * @par Scenario:
 */

#define TE_TEST_NAME    "cs/txq"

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

#include "te_vector.h"
#include "te_sockaddr.h"
#include "tapi_cfg.h"
#include "tapi_cfg_base.h"
#include "tapi_cfg_if_chan.h"
#include "tapi_cfg_txq.h"
#include "tapi_rpc_stdio.h"
#include "tapi_test.h"
#include "tapi_env.h"

/** Name of the test interface: one end of a veth pair */
#define TXQ_TEST_IF "te_qd0"

/** Name of the other end of the veth pair */
#define TXQ_TEST_PEER "te_qd1"

/** Number of Tx queues the test wants */
#define TXQ_NUM 4

/** Scenarios */
typedef enum txq_case {
    TXQ_CASE_NOQUEUE,
    TXQ_CASE_MQ,
    TXQ_CASE_TBF,
    TXQ_CASE_CARRIER,
    TXQ_CASE_XPS,
} txq_case;

#define TXQ_CASE_MAPPING_LIST \
    { "noqueue", TXQ_CASE_NOQUEUE },    \
    { "mq", TXQ_CASE_MQ },              \
    { "tbf", TXQ_CASE_TBF },            \
    { "carrier", TXQ_CASE_CARRIER },    \
    { "xps", TXQ_CASE_XPS }

/** XPS CPU mask the xps scenario sets: CPU 0 */
#define TXQ_XPS_MASK "1"

/**
 * Check whether an XPS CPU mask maps CPU 0 only, as @ref TXQ_XPS_MASK
 * does.
 *
 * @param mask      Mask as sysfs prints it: groups of hexadecimal digits
 *                  separated by commas, zero-padded per group, the most
 *                  significant first.
 *
 * @return @c true if @p mask is zeros and commas but its last digit,
 *         which is @c 1.
 */
static bool
txq_xps_mask_is_cpu0(const char *mask)
{
    size_t len = strlen(mask);

    return len > 0 && mask[len - 1] == '1' && strspn(mask, "0,") == len - 1;
}

/**
 * Get the XPS CPU mask of a Tx queue of the test interface and check that
 * the kernel provides it.
 *
 * @param ta        Test Agent.
 * @param txq       Queue number.
 *
 * @return Mask, to be freed by the caller.
 */
static char *
txq_xps_get(const char *ta, unsigned int txq)
{
    char *mask = NULL;

    CHECK_RC(tapi_cfg_txq_xps_cpus_get(ta, TXQ_TEST_IF, txq, &mask));
    if (mask[0] == '\0')
    {
        free(mask);
        RING("The kernel provides no XPS CPU mask for Tx queue %u", txq);
        TEST_SKIP("The kernel provides no XPS CPU mask");
    }

    return mask;
}

/**
 * Run a shell command on the IUT and skip the test if it fails.
 *
 * @param rpcs  RPC server.
 * @param cmd   Command.
 * @param what  What the command does, for the skip message.
 */
static void
txq_run_or_skip(rcf_rpc_server *rpcs, const char *cmd, const char *what)
{
    rpc_wait_status st;

    RPC_AWAIT_ERROR(rpcs);
    st = rpc_system(rpcs, cmd);
    if (st.flag != RPC_WAIT_STATUS_EXITED || st.value != 0)
        TEST_SKIP("Cannot %s", what);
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
txq_test_if_create(const char *ta, bool *created)
{
    cfg_handle handle;
    te_errno rc;

    /* A leftover of another test is deleted at cleanup */
    if (cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta, TXQ_TEST_IF) == 0)
    {
        *created = true;
        TEST_VERDICT("The test interface exists before the test");
    }

    rc = tapi_cfg_base_if_add_veth(ta, TXQ_TEST_IF, TXQ_TEST_PEER);
    if (rc != 0 &&
        cfg_find_fmt(&handle, "/agent:%s/veth:%s", ta, TXQ_TEST_IF) != 0)
    {
        RING("The veth pair cannot be created: %r", rc);
        TEST_SKIP("Cannot create a veth pair");
    }
    *created = true;
    CHECK_RC(rc);
}

/**
 * Give the test interface TXQ_NUM Tx channels, or as many as it can have
 * if that is fewer, and check that it lists one Tx queue per channel.
 *
 * @param ta        Test Agent.
 *
 * @return Number of Tx queues.
 */
static unsigned int
txq_channels_set(const char *ta)
{
    unsigned int count;
    int max;
    int num;

    CHECK_RC(tapi_cfg_if_chan_max_get(ta, TXQ_TEST_IF, TAPI_CFG_IF_CHAN_TX,
                                      &max));
    if (max < 2)
        TEST_SKIP("The veth pair cannot have several Tx queues");

    num = MIN(max, TXQ_NUM);
    CHECK_RC(tapi_cfg_if_chan_cur_set(ta, TXQ_TEST_IF, TAPI_CFG_IF_CHAN_TX,
                                      num));

    CHECK_RC(tapi_cfg_txq_count(ta, TXQ_TEST_IF, &count));
    if (count != (unsigned int)num)
    {
        RING("%u Tx queues are listed with %d Tx channels", count, num);
        TEST_VERDICT("The number of Tx queues is not the number of Tx "
                     "channels");
    }
    RING("The test interface has %u Tx queues", count);

    return count;
}

/**
 * Get the sum of the elements of a vector of @c uint64_t.
 *
 * @param vec   Vector.
 *
 * @return Sum.
 */
static uint64_t
txq_vec_sum(const te_vec *vec)
{
    uint64_t sum = 0;
    size_t i;

    for (i = 0; i < te_vec_size(vec); i++)
        sum += TE_VEC_GET(uint64_t, vec, i);

    return sum;
}

int
main(int argc, char *argv[])
{
    rcf_rpc_server *pco_iut = NULL;
    txq_case test_case;
    bool if_created = false;
    te_vec packets_before = TE_VEC_INIT(uint64_t);
    te_vec packets_after = TE_VEC_INIT(uint64_t);
    te_vec bytes_before = TE_VEC_INIT(uint64_t);
    te_vec bytes_after = TE_VEC_INIT(uint64_t);
    te_vec timeouts = TE_VEC_INIT(uint64_t);
    struct sockaddr *addr = NULL;
    struct sockaddr *dst_addr = NULL;
    char *kind = NULL;
    char cmd[RCF_MAX_PATH];

    TEST_START;

    TEST_PARAM_DOC(env, "IUT host");
    TEST_GET_PCO(pco_iut);
    TEST_PARAM_DOC(test_case,
        "Scenario to run:",
        "- noqueue: a veth with several Tx queues lists every queue, "
        "with no qdisc of its own, counters 0, traffic class 0 and no "
        "watchdog timeouts",
        "- mq: under an mq root qdisc every queue has the qdisc of its "
        "class, and the packets and bytes sent from the interface are "
        "counted",
        "- tbf: a qdisc at the class 1:1 of a tbf root is not the qdisc of "
        "Tx queue 0: only mq and mqprio have a class per queue",
        "- carrier: the carrier changes of the interface grow when it goes "
        "down and up",
        "- xps: the XPS CPU mask of a Tx queue reads back as set, 0 clears "
        "it, and clearing every queue leaves every mask empty");
    TEST_GET_ENUM_PARAM(test_case, TXQ_CASE_MAPPING_LIST);

    TEST_STEP("Create a veth pair, one end of which is tested");
    txq_test_if_create(pco_iut->ta, &if_created);

    switch (test_case)
    {
        case TXQ_CASE_NOQUEUE:
        {
            unsigned int count;
            unsigned int i;
            int tc;

            TEST_STEP("Set 4 Tx channels (or the maximum if it is smaller) "
                      "and check that one Tx queue per channel is listed");
            count = txq_channels_set(pco_iut->ta);

            TEST_STEP("Check that no queue has a qdisc, since the root "
                      "qdisc of a veth is @c noqueue, and that the traffic "
                      "class of every queue is @c 0");
            for (i = 0; i < count; i++)
            {
                CHECK_RC(tapi_cfg_txq_qdisc_get(pco_iut->ta, TXQ_TEST_IF, i,
                                                &kind));
                if (kind[0] != '\0')
                {
                    RING("Tx queue %u has a %s qdisc", i, kind);
                    TEST_VERDICT("A Tx queue of a veth has a qdisc");
                }
                free(kind);
                kind = NULL;

                CHECK_RC(tapi_cfg_txq_traffic_class_get(pco_iut->ta,
                                                        TXQ_TEST_IF, i, &tc));
                if (tc != 0)
                {
                    RING("The traffic class of Tx queue %u is %d", i, tc);
                    TEST_VERDICT("A Tx queue of a device without traffic "
                                 "classes has a traffic class other "
                                 "than 0");
                }
            }

            TEST_STEP("Check that the counters and the watchdog timeouts of "
                      "every queue are @c 0, read queue by queue and for "
                      "all queues at once");
            for (i = 0; i < count; i++)
            {
                uint64_t packets;
                uint64_t bytes;
                uint64_t timeout;

                CHECK_RC(tapi_cfg_txq_stats_get(pco_iut->ta, TXQ_TEST_IF, i,
                                                &packets, &bytes));
                CHECK_RC(tapi_cfg_txq_tx_timeout_get(pco_iut->ta,
                                                     TXQ_TEST_IF, i,
                                                     &timeout));
                if (packets != 0 || bytes != 0 || timeout != 0)
                {
                    RING("Tx queue %u: %" PRIu64 " packets, %" PRIu64
                         " bytes, %" PRIu64 " watchdog timeouts", i, packets,
                         bytes, timeout);
                    TEST_VERDICT("A Tx queue without a qdisc has non-zero "
                                 "counters or watchdog timeouts");
                }
            }
            CHECK_RC(tapi_cfg_txq_stats_get_all(pco_iut->ta, TXQ_TEST_IF,
                                                &packets_after, &bytes_after));
            CHECK_RC(tapi_cfg_txq_tx_timeout_get_all(pco_iut->ta,
                                                     TXQ_TEST_IF,
                                                     &timeouts));
            if (te_vec_size(&packets_after) != count ||
                te_vec_size(&bytes_after) != count ||
                te_vec_size(&timeouts) != count)
            {
                RING("%zu packet counters, %zu byte counters and %zu "
                     "timeouts for %u queues", te_vec_size(&packets_after),
                     te_vec_size(&bytes_after), te_vec_size(&timeouts),
                     count);
                TEST_VERDICT("Not one value per Tx queue is read");
            }
            if (txq_vec_sum(&packets_after) != 0 ||
                txq_vec_sum(&bytes_after) != 0)
                TEST_VERDICT("Tx queues without a qdisc count packets or "
                             "bytes");
            if (txq_vec_sum(&timeouts) != 0)
                TEST_VERDICT("Tx queues of a veth have watchdog timeouts");

            TEST_STEP("Check that the queue after the last one is not found");
            rc = tapi_cfg_txq_qdisc_get(pco_iut->ta, TXQ_TEST_IF, count,
                                        &kind);
            if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
                TEST_VERDICT("Reading the qdisc of a Tx queue the interface "
                             "does not have returned %r instead of "
                             "TE_ENOENT", rc);
            break;
        }

        case TXQ_CASE_MQ:
        {
            uint64_t before;
            uint64_t after;
            unsigned int count;
            unsigned int i;
            int prefix;
            rpc_wait_status st;

            TEST_STEP("Set 4 Tx channels (or the maximum if it is "
                      "smaller)");
            count = txq_channels_set(pco_iut->ta);

            TEST_STEP("Create an mq root qdisc outside TE");
            TE_SPRINTF(cmd, "tc qdisc add dev %s root handle 1: mq",
                       TXQ_TEST_IF);
            txq_run_or_skip(pco_iut, cmd, "create an mq root qdisc");

            TEST_STEP("Check that every queue has a qdisc");
            for (i = 0; i < count; i++)
            {
                CHECK_RC(tapi_cfg_txq_qdisc_get(pco_iut->ta, TXQ_TEST_IF, i,
                                                &kind));
                if (kind[0] == '\0')
                {
                    RING("Tx queue %u has no qdisc", i);
                    TEST_VERDICT("A Tx queue has no qdisc under mq");
                }
                RING("Tx queue %u has a %s qdisc", i, kind);
                free(kind);
                kind = NULL;
            }

            TEST_STEP("Replace the qdisc of the class 1:2 of mq with a "
                      "@c bfifo outside TE and check that Tx queue 1, and "
                      "only it, reports it");
            TE_SPRINTF(cmd, "tc qdisc replace dev %s parent 1:2 bfifo",
                       TXQ_TEST_IF);
            txq_run_or_skip(pco_iut, cmd,
                            "replace the qdisc of a class of mq");
            for (i = 0; i < count; i++)
            {
                CHECK_RC(tapi_cfg_txq_qdisc_get(pco_iut->ta, TXQ_TEST_IF, i,
                                                &kind));
                if ((strcmp(kind, "bfifo") == 0) != (i == 1))
                {
                    RING("Tx queue %u has a %s qdisc", i, kind);
                    TEST_VERDICT("The qdisc of a class of mq is not reported "
                                 "for its Tx queue only");
                }
                free(kind);
                kind = NULL;
            }

            TEST_STEP("Allocate two addresses of one network and assign "
                      "the first one to the test interface only");
            CHECK_RC(tapi_cfg_alloc_net_addr_pair(&addr, &dst_addr,
                                                  &prefix));
            CHECK_RC(tapi_cfg_base_if_add_net_addr(pco_iut->ta, TXQ_TEST_IF,
                                                   addr, prefix, false,
                                                   NULL));

            TEST_STEP("Read the counters of every queue, ping the second "
                      "address from the test interface and read the "
                      "counters again");
            TEST_SUBSTEP("Nobody has the second address, and it is in the "
                         "network of the test interface: the kernel "
                         "resolves it with ARP requests, which must leave "
                         "by the test interface, and nobody answers, so "
                         "ping exits with @c 1");
            /*
             * An address assigned to the peer would not do: it is local to
             * the host, so a packet to it may be routed via lo, and the
             * peer drops ARP requests from a source address local to the
             * host.
             */
            CHECK_RC(tapi_cfg_txq_stats_get_all(pco_iut->ta, TXQ_TEST_IF,
                                                &packets_before,
                                                &bytes_before));
            RPC_AWAIT_ERROR(pco_iut);
            st = rpc_system_ex(pco_iut, "ping -c 3 -W 1 -I %s %s",
                               TXQ_TEST_IF, te_sockaddr_get_ipstr(dst_addr));
            /* The shell exits with 127 when it does not find a command */
            if (st.flag == RPC_WAIT_STATUS_EXITED && st.value == 127)
                TEST_SKIP("There is no ping on the IUT");
            if (st.flag != RPC_WAIT_STATUS_EXITED || st.value > 1)
            {
                RING("ping ended with status %u", st.value);
                TEST_FAIL("Cannot run ping");
            }
            CHECK_RC(tapi_cfg_txq_stats_get_all(pco_iut->ta, TXQ_TEST_IF,
                                                &packets_after, &bytes_after));

            TEST_STEP("Check that the sums of the packet and byte counters "
                      "grew");
            if (te_vec_size(&packets_before) != count ||
                te_vec_size(&packets_after) != count ||
                te_vec_size(&bytes_before) != count ||
                te_vec_size(&bytes_after) != count)
                TEST_VERDICT("Not one counter per Tx queue is read");
            before = txq_vec_sum(&packets_before);
            after = txq_vec_sum(&packets_after);
            RING("The Tx queues sent %" PRIu64 " packets before the ping and "
                 "%" PRIu64 " after it", before, after);
            if (after <= before)
                TEST_VERDICT("The packets sent are not counted");
            before = txq_vec_sum(&bytes_before);
            after = txq_vec_sum(&bytes_after);
            RING("The Tx queues sent %" PRIu64 " bytes before the ping and "
                 "%" PRIu64 " after it", before, after);
            if (after <= before)
                TEST_VERDICT("The bytes sent are not counted");
            break;
        }

        case TXQ_CASE_TBF:
            TEST_STEP("Create a tbf root qdisc with a pfifo qdisc at its "
                      "class 1:1 outside TE");
            TE_SPRINTF(cmd, "tc qdisc add dev %s root handle 1: tbf "
                       "rate 1mbit burst 1500 limit 10000", TXQ_TEST_IF);
            txq_run_or_skip(pco_iut, cmd, "create a tbf root qdisc");
            TE_SPRINTF(cmd, "tc qdisc add dev %s parent 1:1 handle 10: pfifo",
                       TXQ_TEST_IF);
            txq_run_or_skip(pco_iut, cmd, "add a pfifo qdisc below tbf");

            TEST_STEP("Check that Tx queue 0 has no qdisc: the classes of "
                      "tbf are not Tx queues");
            CHECK_RC(tapi_cfg_txq_qdisc_get(pco_iut->ta, TXQ_TEST_IF, 0,
                                            &kind));
            if (kind[0] != '\0')
            {
                RING("Tx queue 0 has a %s qdisc", kind);
                TEST_VERDICT("The qdisc at a class of a tbf root is "
                             "reported as the qdisc of a Tx queue");
            }
            break;

        case TXQ_CASE_CARRIER:
        {
            uint64_t before;
            uint64_t after;

            TEST_STEP("Read the carrier changes of the test interface");
            CHECK_RC(tapi_cfg_base_if_get_carrier_changes(pco_iut->ta,
                                                          TXQ_TEST_IF,
                                                          &before));

            TEST_STEP("Bring the interface down and up, and check that the "
                      "carrier changes grew");
            CHECK_RC(tapi_cfg_base_if_down(pco_iut->ta, TXQ_TEST_IF));
            CHECK_RC(tapi_cfg_base_if_up(pco_iut->ta, TXQ_TEST_IF));
            CHECK_RC(tapi_cfg_base_if_get_carrier_changes(pco_iut->ta,
                                                          TXQ_TEST_IF,
                                                          &after));
            RING("Carrier changes: %" PRIu64 " before, %" PRIu64 " after",
                 before, after);
            if (after <= before)
                TEST_VERDICT("The carrier changes did not grow");
            break;
        }

        case TXQ_CASE_XPS:
        {
            unsigned int count;
            unsigned int i;
            char *mask;

            TEST_STEP("Set 4 Tx channels (or the maximum if it is "
                      "smaller)");
            count = txq_channels_set(pco_iut->ta);

            TEST_STEP("Read the XPS CPU mask of Tx queue 0 and skip the "
                      "test if the kernel provides none");
            mask = txq_xps_get(pco_iut->ta, 0);
            RING("Tx queue 0 has the XPS CPU mask '%s'", mask);
            free(mask);

            TEST_STEP("Map CPU 0 to Tx queue 0 and check that the mask "
                      "reads back as set");
            CHECK_RC(tapi_cfg_txq_xps_cpus_set(pco_iut->ta, TXQ_TEST_IF, 0,
                                               TXQ_XPS_MASK));
            mask = txq_xps_get(pco_iut->ta, 0);
            if (!txq_xps_mask_is_cpu0(mask))
            {
                RING("Tx queue 0 reads the XPS CPU mask '%s' after '%s' was "
                     "set", mask, TXQ_XPS_MASK);
                free(mask);
                TEST_VERDICT("The XPS mask set on a Tx queue does not read "
                             "back");
            }
            free(mask);

            TEST_STEP("Clear the mask of Tx queue 0 and check that it reads "
                      "back empty");
            CHECK_RC(tapi_cfg_txq_xps_cpus_set(pco_iut->ta, TXQ_TEST_IF, 0,
                                               "0"));
            mask = txq_xps_get(pco_iut->ta, 0);
            if (!tapi_cfg_txq_xps_cpus_is_empty(mask))
            {
                RING("Tx queue 0 reads the XPS CPU mask '%s' after it was "
                     "cleared", mask);
                free(mask);
                TEST_VERDICT("Clearing the XPS mask of a Tx queue does not "
                             "read back empty");
            }
            free(mask);

            TEST_STEP("Map CPU 0 to every Tx queue, clear the masks of all "
                      "queues at once and check that every mask is empty");
            for (i = 0; i < count; i++)
            {
                CHECK_RC(tapi_cfg_txq_xps_cpus_set(pco_iut->ta, TXQ_TEST_IF,
                                                   i, TXQ_XPS_MASK));
            }
            CHECK_RC(tapi_cfg_txq_xps_clear_all(pco_iut->ta, TXQ_TEST_IF));
            for (i = 0; i < count; i++)
            {
                mask = txq_xps_get(pco_iut->ta, i);
                if (!tapi_cfg_txq_xps_cpus_is_empty(mask))
                {
                    RING("Tx queue %u keeps the XPS CPU mask '%s'", i, mask);
                    free(mask);
                    TEST_VERDICT("A Tx queue keeps its XPS mask after "
                                 "clearing all");
                }
                free(mask);
            }
            break;
        }
    }

    TEST_SUCCESS;

cleanup:
    if (if_created)
        CLEANUP_CHECK_RC(tapi_cfg_base_if_del_veth(pco_iut->ta, TXQ_TEST_IF));

    te_vec_free(&packets_before);
    te_vec_free(&packets_after);
    te_vec_free(&bytes_before);
    te_vec_free(&bytes_after);
    te_vec_free(&timeouts);
    free(addr);
    free(dst_addr);
    free(kind);

    TEST_END;
}
