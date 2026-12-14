/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control mqprio qdisc support
 *
 * mqprio configuration of the root qdisc: reading it from a dump,
 * checking and building the request, and the handlers of its nodes.
 */

#ifndef __TE_AGENTS_UNIX_CONF_CONF_QDISC_MQPRIO_H_
#define __TE_AGENTS_UNIX_CONF_CONF_QDISC_MQPRIO_H_

#include "te_defs.h"
#include "te_errno.h"
#include "te_enum.h"
#include "rcf_pch_tree.h"

#include "conf_qdisc.h"

#include <netlink/attr.h>
#include <netlink/route/qdisc.h>

/**
 * Read the mqprio configuration of a dumped qdisc as the kernel reports
 * it: the kernel builds it from the state of the interface, so it may
 * differ from what was requested: e.g. once the Tx queues are reduced,
 * priorities 1..15 mapped to a TC whose queue range no longer fits are
 * mapped to TC 0 (priority 0 is never remapped), and @c num_tc is 0 only
 * when the queue range of TC 0 no longer fits. The raw options are
 * parsed here, not by libnl, which (checked with 3.7.0) puts every dumped
 * rate at index 0. An agent built with kernel headers older than Linux
 * 4.15 (no @c TCA_MQPRIO_MAX_RATE64) reads mode, shaper and rates as not
 * sent.
 *
 * @param[in]  options  Raw @c TCA_OPTIONS of a qdisc of kind mqprio, or
 *                      @c NULL.
 * @param[out] m        Configuration (zeros if @p options cannot be parsed).
 */
extern void conf_qdisc_mqprio_read(const struct nlattr *options,
                                   conf_mqprio *m);

/**
 * Build the libnl qdisc of a request creating mqprio from a pending
 * state. The mqprio configuration is checked here, at commit, since its
 * leaves are set in any order: @c num_tc in 1..16, every priority mapped
 * to a TC below @c num_tc, mode and shaper only if the agent is built
 * with Linux 4.15 headers, mode, shaper and rates only with @c hw (libnl
 * drops them without it), rates only with the @c bw_rlimit shaper.
 * mqprio is always created from scratch: @p cur and @p lenient are not
 * used.
 *
 * @see conf_qdisc_build_fn
 *
 * @return Status code.
 * @retval TE_EINVAL        The configuration is refused before any
 *                          request, by the checks above or by libnl.
 * @retval TE_EOPNOTSUPP    The agent is built without libnl mqprio
 *                          support.
 */
extern conf_qdisc_build_fn conf_qdisc_build_mqprio;

/**
 * Build the libnl qdisc of a request re-creating an mqprio qdisc read
 * from the kernel, from the configuration parsed by the agent (the libnl
 * object of the dump has wrong rates). Nothing is logged if it cannot be
 * built: the caller reports that the qdisc cannot be put back.
 *
 * @param[in]  cur      mqprio qdisc read from the kernel.
 * @param[in]  if_name  Interface name.
 * @param[out] nl       New libnl qdisc (to be put by the caller).
 *
 * @return Status code.
 * @retval TE_EINVAL        The configuration read does not pass the
 *                          checks of conf_qdisc_build_mqprio().
 * @retval TE_EOPNOTSUPP    The agent is built without libnl mqprio
 *                          support.
 */
extern te_errno conf_qdisc_mqprio_restore_build(const conf_qdisc *cur,
                                                const char *if_name,
                                                struct rtnl_qdisc **nl);

/**
 * Check whether two mqprio configurations make the same request: @c hw,
 * mode, shaper, @c num_tc, which rates are sent and the whole map are
 * compared; queues, and rates that are sent, only for TCs below
 * @c num_tc.
 *
 * @param[in] a     First configuration.
 * @param[in] b     Second configuration.
 *
 * @return @c true if they are the same.
 */
extern bool conf_qdisc_mqprio_equal(const conf_mqprio *a,
                                    const conf_mqprio *b);

/** Names of the mqprio modes, as in tc(8); "" is the mode not sent */
extern const te_enum_map conf_qdisc_mqprio_mode_map[];

/**
 * Names of the mqprio shapers, as in tc(8) (the kernel calls bw_rlimit
 * TC_MQPRIO_SHAPER_BW_RATE); "" is the shaper not sent.
 */
extern const te_enum_map conf_qdisc_mqprio_shaper_map[];

/**
 * @name Handlers of the mqprio subtree of the qdisc node
 *
 * The subtree is in the tree of the qdisc node (see conf_qdisc.c), so
 * that the commit of the qdisc instance covers it. It is listed under
 * the root instance whatever its kind, with every priority of @c map and
 * every TC of @c tc, so that a restore of an mqprio root finds the leaves
 * it sets in the Configurator database even when the root has another
 * kind.
 *
 * A get reports the value as the kernel reports it, or as it is set in
 * the group; when the kind is not mqprio, every leaf reads 0 or "". A
 * set changes only the pending state of the qdisc instance, whatever its
 * kind (the kind may be set later in the group); the framework checks
 * the range of the type, everything else is checked at commit.
 *
 * @{
 */

/** List the mqprio node: one unnamed instance under the root instance. */
extern ta_conf_list_fn       conf_qdisc_mqprio_list;

/** List every priority of @c map or every TC of @c tc: @c 0 to @c 15. */
extern ta_conf_list_fn       conf_qdisc_mqprio_index_list;

extern ta_conf_get_bool_fn   conf_qdisc_mqprio_hw_get;
extern ta_conf_val_bool_fn   conf_qdisc_mqprio_hw_set;
extern ta_conf_get_enum_fn   conf_qdisc_mqprio_mode_get;
extern ta_conf_val_enum_fn   conf_qdisc_mqprio_mode_set;
extern ta_conf_get_enum_fn   conf_qdisc_mqprio_shaper_get;
extern ta_conf_val_enum_fn   conf_qdisc_mqprio_shaper_set;
extern ta_conf_get_uint8_fn  conf_qdisc_mqprio_num_tc_get;
extern ta_conf_val_uint8_fn  conf_qdisc_mqprio_num_tc_set;
extern ta_conf_get_bool_fn   conf_qdisc_mqprio_send_min_rate_get;
extern ta_conf_val_bool_fn   conf_qdisc_mqprio_send_min_rate_set;
extern ta_conf_get_bool_fn   conf_qdisc_mqprio_send_max_rate_get;
extern ta_conf_val_bool_fn   conf_qdisc_mqprio_send_max_rate_set;
extern ta_conf_get_uint8_fn  conf_qdisc_mqprio_map_get;
extern ta_conf_val_uint8_fn  conf_qdisc_mqprio_map_set;
extern ta_conf_get_uint16_fn conf_qdisc_mqprio_tc_count_get;
extern ta_conf_val_uint16_fn conf_qdisc_mqprio_tc_count_set;
extern ta_conf_get_uint16_fn conf_qdisc_mqprio_tc_offset_get;
extern ta_conf_val_uint16_fn conf_qdisc_mqprio_tc_offset_set;
extern ta_conf_get_uint64_fn conf_qdisc_mqprio_tc_min_rate_get;
extern ta_conf_val_uint64_fn conf_qdisc_mqprio_tc_min_rate_set;
extern ta_conf_get_uint64_fn conf_qdisc_mqprio_tc_max_rate_get;
extern ta_conf_val_uint64_fn conf_qdisc_mqprio_tc_max_rate_set;
/** @} */

#endif /* __TE_AGENTS_UNIX_CONF_CONF_QDISC_MQPRIO_H_ */
