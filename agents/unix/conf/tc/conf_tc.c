/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Unix TA Traffic Control configuration support
 *
 * Implementation of configuration nodes traffic control support
 *
 * Copyright (C) 2018-2022 OKTET Labs Ltd. All rights reserved.
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"
#if HAVE_CONFIG_H
#include "config.h"
#endif

#include "te_defs.h"

#include "conf_tc.h"
#include "conf_qdisc.h"
#include "conf_txq.h"
#include "conf_tc_nl.h"

/* See the description in conf_tc.h */
te_errno
ta_unix_conf_tc_init(void)
{
    te_errno rc;

    rc = conf_qdisc_init();
    if (rc != 0)
        return rc;

    return conf_txq_init();
}

/* See the description in conf_tc.h */
void
ta_unix_conf_tc_fini(void)
{
    conf_tc_nl_fini();
}
