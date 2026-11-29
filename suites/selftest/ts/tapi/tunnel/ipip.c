/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Test IP-in-IP tunnel configuration TAPI
 *
 * Check that a pair of IP-in-IP tunnels can pass traffic.
 */

/** @page tapi-tunnel-ipip Check IP-in-IP tunnel operation
 *
 * @objective Check that TAPI can configure IP-in-IP tunnels and that
 *            traffic can pass through them in both directions.
 *
 * @param env           Testing environment.
 * @param inner_ipv6    Whether the inner packets are IPv6.
 *
 * @par Scenario:
 */

#define TE_TEST_NAME "ipip"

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

#include "tapi_cfg.h"
#include "tapi_cfg_base.h"
#include "tapi_cfg_tunnel.h"
#include "tapi_env.h"
#include "tapi_rpc_client_server.h"
#include "tapi_rpcsock_macros.h"
#include "tapi_test.h"

#define IUT_TUNNEL_NAME "te_ipip_iut"
#define TST_TUNNEL_NAME "te_ipip_tst"
#define TRAFFIC_TIMEOUT_MS TE_SEC2MS(10)

static bool
names_equal(const char *actual, const char *expected)
{
    if (actual == NULL || expected == NULL)
        return actual == expected;

    return strcmp(actual, expected) == 0;
}

static bool
ip_addrs_equal(const struct sockaddr *actual, const struct sockaddr *expected)
{
    if (actual == NULL || expected == NULL)
        return false;

    return 0 == te_sockaddrcmp_no_ports(actual,
                                        te_sockaddr_get_size(actual),
                                        expected,
                                        te_sockaddr_get_size(expected));
}

static te_errno
check_tunnel_conf(const char *ta, const tapi_cfg_tunnel *expected,
                  bool expected_status)
{
    tapi_cfg_tunnel actual = { 0 };
    te_errno rc;

    rc = tapi_cfg_tunnel_get(ta, expected->tunnel_name, &actual);
    if (rc != 0)
        return rc;

    if (actual.type != TAPI_CFG_TUNNEL_TYPE_IPIP ||
        actual.status != expected_status ||
        actual.ipip.inner_ipv6 != expected->ipip.inner_ipv6 ||
        !names_equal(actual.tunnel_name, expected->tunnel_name) ||
        !names_equal(actual.ipip.if_name, expected->ipip.if_name) ||
        !ip_addrs_equal(actual.ipip.local, expected->ipip.local) ||
        !ip_addrs_equal(actual.ipip.remote, expected->ipip.remote))
    {
        ERROR("Unexpected IP-in-IP tunnel configuration on TA '%s'", ta);
        rc = TE_RC(TE_TAPI, TE_EINVAL);
    }

    tapi_cfg_tunnel_free(&actual);

    return rc;
}

static void
check_udp_transfer(rcf_rpc_server *sender, int sender_socket,
                   const struct sockaddr *destination,
                   rcf_rpc_server *receiver, int receiver_socket,
                   const char *payload)
{
    size_t payload_len = strlen(payload) + 1;
    char rx_buf[payload_len + 1];
    bool readable;
    int rc;

    rc = rpc_sendto(sender, sender_socket, payload, payload_len, 0,
                    destination);
    if (rc != (int)payload_len)
        TEST_FAIL("Failed to send the complete UDP datagram");

    RPC_GET_READABILITY(readable, receiver, receiver_socket,
                        TRAFFIC_TIMEOUT_MS);
    if (!readable)
    {
        TEST_FAIL("No tunneled datagram was received on TA '%s'",
                  receiver->ta);
    }

    rc = rpc_recv(receiver, receiver_socket, rx_buf, sizeof(rx_buf), 0);
    if (rc != (int)payload_len || memcmp(rx_buf, payload, payload_len) != 0)
    {
        TEST_FAIL("Tunneled UDP payload received on TA '%s' is corrupted",
                  receiver->ta);
    }
}

int
main(int argc, char **argv)
{
    rcf_rpc_server *pco_iut = NULL;
    rcf_rpc_server *pco_tst = NULL;
    const struct if_nameindex *iut_if = NULL;
    const struct if_nameindex *tst_if = NULL;
    const struct sockaddr *iut_addr = NULL;
    const struct sockaddr *tst_addr = NULL;
    struct sockaddr *iut_inner = NULL;
    struct sockaddr *tst_inner = NULL;
    tapi_cfg_tunnel iut_tunnel = {
        .tunnel_name = IUT_TUNNEL_NAME,
        .type = TAPI_CFG_TUNNEL_TYPE_IPIP,
    };
    tapi_cfg_tunnel tst_tunnel = {
        .tunnel_name = TST_TUNNEL_NAME,
        .type = TAPI_CFG_TUNNEL_TYPE_IPIP,
    };
    char *inner_net_oid = NULL;
    cfg_handle inner_net_handle = CFG_HANDLE_INVALID;
    cfg_handle iut_inner_handle = CFG_HANDLE_INVALID;
    cfg_handle tst_inner_handle = CFG_HANDLE_INVALID;
    cfg_handle iut_addr_handle = CFG_HANDLE_INVALID;
    cfg_handle tst_addr_handle = CFG_HANDLE_INVALID;
    bool iut_tunnel_added = false;
    bool tst_tunnel_added = false;
    int iut_socket = -1;
    int tst_socket = -1;
    int inner_prefix;
    bool inner_ipv6;

    TEST_START;

    TEST_GET_PCO(pco_iut);
    TEST_GET_PCO(pco_tst);
    TEST_GET_IF(iut_if);
    TEST_GET_IF(tst_if);
    TEST_GET_ADDR(pco_iut, iut_addr);
    TEST_GET_ADDR(pco_tst, tst_addr);
    TEST_GET_BOOL_PARAM(inner_ipv6);

    iut_tunnel.ipip.inner_ipv6 = inner_ipv6;
    tst_tunnel.ipip.inner_ipv6 = inner_ipv6;
    iut_tunnel.ipip.local = (struct sockaddr *)iut_addr;
    iut_tunnel.ipip.remote = (struct sockaddr *)tst_addr;
    iut_tunnel.ipip.if_name = (char *)iut_if->if_name;
    tst_tunnel.ipip.local = (struct sockaddr *)tst_addr;
    tst_tunnel.ipip.remote = (struct sockaddr *)iut_addr;
    tst_tunnel.ipip.if_name = (char *)tst_if->if_name;

    TEST_STEP("Add disabled IP-in-IP tunnels on both hosts");

    CHECK_RC(tapi_cfg_tunnel_add(pco_iut->ta, &iut_tunnel));
    iut_tunnel_added = true;

    CHECK_RC(tapi_cfg_tunnel_add(pco_tst->ta, &tst_tunnel));
    tst_tunnel_added = true;

    TEST_STEP("Read back and verify disabled tunnel configurations");

    CHECK_RC(check_tunnel_conf(pco_iut->ta, &iut_tunnel, false));
    CHECK_RC(check_tunnel_conf(pco_tst->ta, &tst_tunnel, false));

    TEST_STEP("Enable the tunnels and bring their interfaces up");

    CHECK_RC(tapi_cfg_tunnel_enable(pco_iut->ta, &iut_tunnel));
    CHECK_RC(tapi_cfg_tunnel_enable(pco_tst->ta, &tst_tunnel));
    CHECK_RC(tapi_cfg_base_if_up(pco_iut->ta, IUT_TUNNEL_NAME));
    CHECK_RC(tapi_cfg_base_if_up(pco_tst->ta, TST_TUNNEL_NAME));

    CFG_WAIT_CHANGES;

    CHECK_RC(check_tunnel_conf(pco_iut->ta, &iut_tunnel, true));
    CHECK_RC(check_tunnel_conf(pco_tst->ta, &tst_tunnel, true));

    TEST_STEP("Allocate and assign inner IP addresses");

    CHECK_RC(tapi_cfg_alloc_net(inner_ipv6 ? AF_INET6 : AF_INET,
                                &inner_net_handle));
    CHECK_RC(tapi_cfg_alloc_net_addr(inner_net_handle, &iut_inner_handle,
                                     &iut_inner));
    CHECK_RC(tapi_cfg_alloc_net_addr(inner_net_handle, &tst_inner_handle,
                                     &tst_inner));
    CHECK_RC(cfg_get_oid_str(inner_net_handle, &inner_net_oid));
    CHECK_RC(cfg_get_int32(&inner_prefix, "%s/prefix:", inner_net_oid));
    CHECK_RC(tapi_cfg_base_if_add_net_addr(pco_iut->ta, IUT_TUNNEL_NAME,
                                           iut_inner, inner_prefix, false,
                                           &iut_addr_handle));
    CHECK_RC(tapi_cfg_base_if_add_net_addr(pco_tst->ta, TST_TUNNEL_NAME,
                                           tst_inner, inner_prefix, false,
                                           &tst_addr_handle));
    CFG_WAIT_CHANGES;

    TEST_STEP("Create UDP sockets bound to the inner addresses");

    CHECK_RC(tapi_allocate_port_htons(pco_iut,
                                      te_sockaddr_get_port_ptr(iut_inner)));
    CHECK_RC(tapi_allocate_port_htons(pco_tst,
                                      te_sockaddr_get_port_ptr(tst_inner)));

    iut_socket = rpc_create_and_bind_socket(pco_iut, RPC_SOCK_DGRAM,
                                             RPC_IPPROTO_UDP, false, false,
                                             iut_inner);
    if (iut_socket < 0)
        TEST_STOP;

    tst_socket = rpc_create_and_bind_socket(pco_tst, RPC_SOCK_DGRAM,
                                             RPC_IPPROTO_UDP, false, false,
                                             tst_inner);
    if (tst_socket < 0)
        TEST_STOP;

    TEST_STEP("Check UDP traffic through the tunnels in both directions");

    check_udp_transfer(pco_iut, iut_socket, tst_inner, pco_tst, tst_socket,
                       "IUT to Tester through IP-in-IP");
    check_udp_transfer(pco_tst, tst_socket, iut_inner, pco_iut, iut_socket,
                       "Tester to IUT through IP-in-IP");

    CHECK_RC(rpc_close(pco_iut, iut_socket));
    iut_socket = -1;

    CHECK_RC(rpc_close(pco_tst, tst_socket));
    tst_socket = -1;

    TEST_STEP("Remove inner addresses and disable the tunnels");

    CHECK_RC(cfg_del_instance(iut_addr_handle, false));
    iut_addr_handle = CFG_HANDLE_INVALID;

    CHECK_RC(cfg_del_instance(tst_addr_handle, false));
    tst_addr_handle = CFG_HANDLE_INVALID;

    CHECK_RC(tapi_cfg_tunnel_disable(pco_iut->ta, &iut_tunnel));
    CHECK_RC(tapi_cfg_tunnel_disable(pco_tst->ta, &tst_tunnel));

    CFG_WAIT_CHANGES;

    CHECK_RC(check_tunnel_conf(pco_iut->ta, &iut_tunnel, false));
    CHECK_RC(check_tunnel_conf(pco_tst->ta, &tst_tunnel, false));

    TEST_SUCCESS;

cleanup:
    CLEANUP_RPC_CLOSE(pco_iut, iut_socket);
    CLEANUP_RPC_CLOSE(pco_tst, tst_socket);

    if (iut_addr_handle != CFG_HANDLE_INVALID)
        CLEANUP_CHECK_RC(cfg_del_instance(iut_addr_handle, false));

    if (tst_addr_handle != CFG_HANDLE_INVALID)
        CLEANUP_CHECK_RC(cfg_del_instance(tst_addr_handle, false));

    if (iut_tunnel_added)
        CLEANUP_CHECK_RC(tapi_cfg_tunnel_del(pco_iut->ta, IUT_TUNNEL_NAME));

    if (tst_tunnel_added)
        CLEANUP_CHECK_RC(tapi_cfg_tunnel_del(pco_tst->ta, TST_TUNNEL_NAME));

    CLEANUP_CHECK_RC(tapi_cfg_free_entry(&tst_inner_handle));
    CLEANUP_CHECK_RC(tapi_cfg_free_entry(&iut_inner_handle));
    CLEANUP_CHECK_RC(tapi_cfg_free_entry(&inner_net_handle));

    free(inner_net_oid);
    free(iut_inner);
    free(tst_inner);

    TEST_END;
}
