/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Unix TA Traffic Control qdisc parameters
 *
 * Parameters of netem, tbf and clsact qdiscs: reading them from the
 * kernel, setting them in libnl requests, linking clsact BPF programs.
 *
 * Copyright (C) 2018-2022 OKTET Labs Ltd. All rights reserved.
 */

#ifndef __TE_AGENTS_UNIX_CONF_CONF_QDISC_PARAMS_H_
#define __TE_AGENTS_UNIX_CONF_CONF_QDISC_PARAMS_H_

#include "te_defs.h"
#include "te_errno.h"
#include "te_kvpair.h"
#include "rcf_pch_tree.h"

#include <netlink/route/qdisc.h>

/**
 * Get a parameter of a qdisc: the value set in the group, or else the
 * kernel value.
 */
extern ta_conf_get_str_fn conf_qdisc_param_get;

/**
 * Set a parameter of a qdisc. The value is interpreted at the commit of
 * the qdisc instance, when the kind is final.
 */
extern ta_conf_val_str_fn conf_qdisc_param_set;

/** Add a parameter of a qdisc: the same as setting it. */
extern ta_conf_val_str_fn conf_qdisc_param_add;

/**
 * Delete a parameter of a qdisc. A clsact BPF program is unlinked at the
 * commit; netem and tbf parameters go away with the qdisc only, so
 * deleting them does nothing.
 */
extern ta_conf_del_fn conf_qdisc_param_del;

/**
 * List the parameters of a qdisc: every parameter of its kind, nothing if
 * the qdisc does not exist or its kind has no parameters.
 */
extern ta_conf_list_fn conf_qdisc_param_list;

/**
 * Get the values of every parameter of a netem or tbf qdisc dumped by the
 * kernel. Other kinds have no parameters in the libnl object, so nothing
 * is added for them.
 *
 * @param kind          Kind of the qdisc.
 * @param nl            libnl object of the dumped qdisc.
 * @param[out] params   List to add "name -> value" pairs to.
 */
extern void conf_qdisc_params_read(const char *kind, struct rtnl_qdisc *nl,
                                   te_kvpair_h *params);

/**
 * Get the BPF programs linked to the hooks of the clsact qdisc of an
 * interface: the name of the first cls_bpf filter of each hook, which is
 * the program OID if the agent linked it, or "" if the hook has no
 * cls_bpf filter or its filter has no name. Without BPF support in the
 * agent nothing can be linked, and the values are "" without a request.
 * A failed filter dump is logged, and the values are "": the qdiscs of
 * the interface are still read.
 *
 * @param if_index      Interface index.
 * @param[out] params   List to add "bpf_ingress"/"bpf_egress" values to.
 *
 * @return Status code.
 * @retval TE_EAGAIN    A dump was interrupted by a change: read the
 *                      qdiscs again.
 */
extern te_errno conf_qdisc_clsact_read(int if_index, te_kvpair_h *params);

/**
 * Set netem or tbf parameters in a libnl qdisc.
 *
 * @param kind      Kind: "netem" or "tbf".
 * @param params    Parameters to set (name -> value); only the changed
 *                  ones, as the others are in @p nl already.
 * @param nl        libnl qdisc to set the parameters of.
 * @param lenient   Skip every parameter that does not belong to @p kind.
 *                  Otherwise only parameters of another kind are skipped
 *                  (leaves left in Configurator after a kind switch).
 *
 * @return Status code.
 * @retval TE_EINVAL    Parameter no kind has (unless @p lenient),
 *                      unparsable value, or a kind without parameters.
 * @retval TE_EEXIST    Both tbf @c limit and @c latency are set.
 */
extern te_errno conf_qdisc_params_apply(const char *kind,
                                        const te_kvpair_h *params,
                                        struct rtnl_qdisc *nl, bool lenient);

/**
 * Link or unlink BPF programs to the hooks of the clsact qdisc of an
 * interface. Each hook named in @p params is emptied first; a program is
 * then linked to it unless its value is "".
 *
 * @param if_name   Interface name.
 * @param params    Changed parameters (name -> OID of a program or "").
 *
 * @return Status code.
 */
extern te_errno conf_qdisc_clsact_apply(const char *if_name,
                                        const te_kvpair_h *params);

/**
 * Unlink the BPF programs from both hooks of the clsact qdisc of an
 * interface, before the qdisc is deleted. Failures are logged only: the
 * filters go away with the qdisc anyway.
 *
 * @param if_name   Interface name.
 */
extern void conf_qdisc_clsact_unlink_all(const char *if_name);

#endif /* __TE_AGENTS_UNIX_CONF_CONF_QDISC_PARAMS_H_ */
