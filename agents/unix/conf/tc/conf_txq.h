/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control Tx queues
 *
 * Tx queues of an interface with the counters of their qdiscs, their
 * traffic classes and watchdog timeouts.
 */

#ifndef __TE_AGENTS_UNIX_CONF_CONF_TXQ_H_
#define __TE_AGENTS_UNIX_CONF_CONF_TXQ_H_

#include "te_errno.h"

/**
 * Register the Tx queues of interfaces in their Traffic Control subtree.
 * The subtree must be registered first (conf_qdisc_init()).
 *
 * @return Status code.
 */
extern te_errno conf_txq_init(void);

#endif /* __TE_AGENTS_UNIX_CONF_CONF_TXQ_H_ */
