/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Tunnel configuration TAPI Test Suite
 *
 * Test Suite prologue.
 */

#define TE_TEST_NAME "tunnel_prologue"

#include "tapi_cfg_net.h"
#include "tapi_test.h"
#include "tapi_cfg.h"

int
main(int argc, char **argv)
{
    TEST_START;

    CHECK_RC(tapi_cfg_net_all_up(false));
    CHECK_RC(tapi_cfg_net_all_assign_ip(AF_INET));
    CHECK_RC(tapi_cfg_net_all_assign_ip(AF_INET6));

    TEST_SUCCESS;

cleanup:

    TEST_END;
}
