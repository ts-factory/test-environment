/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control netlink requests
 */
#ifndef __TE_AGENTS_UNIX_CONF_TC_CONF_TC_NL_H_
#define __TE_AGENTS_UNIX_CONF_TC_CONF_TC_NL_H_

#include "te_errno.h"

#include <netlink/netlink.h>
#include <netlink/route/qdisc.h>

/**
 * Callback for a qdisc found by conf_tc_nl_qdisc_dump().
 *
 * @param qdisc     Qdisc (owned by the caller of the callback).
 * @param options   Raw TCA_OPTIONS of the qdisc (valid during the call
 *                  only), or @c NULL. For the parts libnl does not parse
 *                  correctly.
 * @param arg       Callback argument.
 */
typedef void (*conf_tc_nl_qdisc_cb)(struct rtnl_qdisc *qdisc,
                                    const struct nlattr *options,
                                    void *arg);

/**
 * Callback for a message of a dump by conf_tc_nl_filter_dump().
 *
 * @param nlh       Message (valid during the call only).
 * @param arg       Callback argument.
 */
typedef void (*conf_tc_nl_msg_cb)(struct nlmsghdr *nlh, void *arg);

/**
 * Send a request expecting only an ACK.
 *
 * The kernel errno is returned as is; an extack message, if any, is logged.
 *
 * @param msg   Request (not freed).
 *
 * @return Status code.
 */
extern te_errno conf_tc_nl_request(struct nl_msg *msg);

/**
 * Dump the qdiscs of an interface.
 *
 * @param if_index  Interface index.
 * @param cb        Callback for every qdisc of the interface.
 * @param arg       Callback argument.
 *
 * @return Status code.
 * @retval TE_EPROTO    A qdisc of the interface cannot be parsed (the
 *                      callback is called for the others).
 */
extern te_errno conf_tc_nl_qdisc_dump(int if_index, conf_tc_nl_qdisc_cb cb,
                                      void *arg);

/**
 * Dump the filters of a parent (a qdisc or a clsact hook) of an interface.
 *
 * @param if_index  Interface index.
 * @param parent    Parent, as in @c tcm_parent.
 * @param cb        Callback for every message of the dump; a parent
 *                  with no filters gives none.
 * @param arg       Callback argument.
 *
 * @return Status code.
 */
extern te_errno conf_tc_nl_filter_dump(int if_index, uint32_t parent,
                                       conf_tc_nl_msg_cb cb, void *arg);

/**
 * Convert a libnl error code (not a kernel errno) to TE error.
 *
 * @param nl_error  libnl error, negative or positive.
 *
 * @return Status code.
 */
extern te_errno conf_tc_nl_error2te_errno(int nl_error);

/** Close the netlink socket. */
extern void conf_tc_nl_fini(void);

#endif /* __TE_AGENTS_UNIX_CONF_TC_CONF_TC_NL_H_ */
