/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Queuing Discipline configuration
 *
 * @defgroup tapi_conf_qdisc Queuing disciplines
 * @ingroup tapi_conf_link
 * @{
 *
 * Copyright (C) 2004-2022 OKTET Labs Ltd. All rights reserved.
 *
 * TE manages two qdiscs of an interface, independent of each other
 * (see @c doc/cm/cm_tc.yml):
 * - the root qdisc, @c /agent/interface/tc/qdisc:root, whose value is its
 *   kind; without the instance the root qdisc is the kernel default;
 * - the clsact qdisc, @c /agent/interface/tc/qdisc:clsact, which holds the
 *   BPF programs linked to the TC hooks.
 *
 * The @c tapi_cfg_qdisc_root_*() and @c tapi_cfg_qdisc_clsact_*()
 * functions work on one of them each, and every call that changes a
 * qdisc applies the change at once, in one commit. The functions that
 * read the qdiscs synchronize the tc subtree of the interface first: the
 * driver, a foreign @c tc and a refused commit all leave the Configurator
 * database behind the kernel. @c lib/tapi_bpf links its programs with the
 * clsact functions.
 *
 * The functions of the earlier TAPI (tapi_cfg_qdisc_set_kind(),
 * tapi_cfg_qdisc_set_param(), tapi_cfg_qdisc_enable() and the rest, used
 * by tapi_cfg_netem.h and tapi_cfg_tbf.h) are kept. They work on one
 * qdisc: the pending one (see @ref tapi_cfg_qdisc_pending); otherwise
 * clsact if it exists and the root qdisc does not; otherwise the root
 * qdisc. So they cannot serve a BPF user on an interface that has a root
 * qdisc: tapi_cfg_qdisc_get_kind() reports the kind of the root, and
 * tapi_cfg_qdisc_disable() deletes the root. Use the clsact functions for
 * BPF programs.
 *
 * @section tapi_cfg_qdisc_pending Pending qdisc
 *
 * tapi_cfg_qdisc_set_kind() on an interface without the qdisc adds it to
 * the Configurator database only: the qdisc is pending until
 * tapi_cfg_qdisc_enable() commits it, and tapi_cfg_qdisc_set_param()
 * queues the parameters for that commit. While a qdisc is pending,
 * tapi_cfg_qdisc_get_enabled() reports @c false, and the other functions
 * of this TAPI fail with @c TE_EBUSY: nothing of the qdisc is in the
 * kernel, and a synchronization would drop it.
 *
 * @section tapi_cfg_qdisc_changes Behaviour changes
 *
 * Compared to the TAPI on the earlier tree (one qdisc per interface with
 * @c enabled and @c kind leaves):
 * - tapi_cfg_qdisc_set_kind() on an existing qdisc switches it to the
 *   new kind at once; it used to record the kind for enabling.
 * - While a qdisc is pending, Configurator refuses every
 *   @c cfg_get_instance*() and every non-local operation on any OID. The
 *   call order is tapi_cfg_qdisc_set_kind(), tapi_cfg_qdisc_set_param()...,
 *   tapi_cfg_qdisc_enable(), with nothing in between.
 * - tbf needs @c rate, @c bucket and @c limit (or @c latency), so
 *   tapi_cfg_qdisc_set_kind() with @c TAPI_CFG_QDISC_KIND_TBF on an
 *   interface with a root qdisc fails with @c TE_EINVAL: libnl in the
 *   agent refuses to build the request, nothing is sent, and the root
 *   qdisc is left as it is. Call tapi_cfg_qdisc_disable() first, or use
 *   tapi_cfg_qdisc_root_add().
 * - The kernel keeps the @c limit of tbf computed from @c latency, not
 *   @c latency, so tapi_cfg_tbf_get_latency() returns 0.
 * - A kind switch with a parameter of the new kind whose name and value
 *   equal those of the old kind (e.g. @c limit) is done by
 *   tapi_cfg_qdisc_root_del() and then tapi_cfg_qdisc_root_add(): in a
 *   commit that switches the kind the agent cannot tell such a parameter
 *   from a leftover of the old kind and does not send it, and Configurator
 *   refuses a local delete and add of the qdisc in one commit.
 * - tapi_cfg_qdisc_get_kind() fails with @c TE_ENOENT when there is no
 *   qdisc, and the kernel chooses the handle of a root qdisc TE creates
 *   (see tapi_cfg_qdisc_root_get_handle()).
 *
 * @section tapi_cfg_qdisc_example Example of usage
 *
 * At first include cm_tc.yml in the Configurator configuration.
 *
 * Setup Agent Agt_A analog of command line:
 *
 * @cmd{tc qdisc add dev eth1 root netem delay 200ms}
 * @code
 * #include "tapi_cfg_netem.h"
 * #include "tapi_cfg_qdisc.h"
 * ...
 * const char *agent = "Agt_A";
 * const char *ifname = "eth1";
 * te_kvpair_h params;
 *
 * te_kvpair_init(&params);
 * CHECK_RC(te_kvpair_add(&params, "delay", "%d", TE_MS2US(200)));
 * CHECK_RC(tapi_cfg_qdisc_root_add(agent, ifname,
 *                                  TAPI_CFG_QDISC_KIND_NETEM, &params));
 * te_kvpair_fini(&params);
 * @endcode
 *
 * The same with the earlier TAPI, on an interface without a root qdisc:
 * @code
 * CHECK_RC(tapi_cfg_qdisc_set_kind(agent, ifname, TAPI_CFG_QDISC_KIND_NETEM));
 * CHECK_RC(tapi_cfg_netem_set_delay(agent, ifname, TE_MS2US(200)));
 * CHECK_RC(tapi_cfg_qdisc_enable(agent, ifname));
 * @endcode
 *
 * @cmd{tc qdisc change dev eth1 root netem delay 100ms 10ms 25%}
 *
 * Each call changes the netem root qdisc in place at once:
 * @code
 * CHECK_RC(tapi_cfg_netem_set_delay(agent, ifname, TE_MS2US(100)));
 * CHECK_RC(tapi_cfg_netem_set_jitter(agent, ifname, TE_MS2US(10)));
 * CHECK_RC(tapi_cfg_netem_set_delay_correlation(agent, ifname, 25.0));
 * @endcode
 *
 * @cmd{tc qdisc replace dev eth1 root netem loss 10%}
 * @code
 * CHECK_RC(tapi_cfg_qdisc_root_del(agent, ifname));
 * CHECK_RC(tapi_cfg_qdisc_set_kind(agent, ifname, TAPI_CFG_QDISC_KIND_NETEM));
 * CHECK_RC(tapi_cfg_netem_set_loss(agent, ifname, 10.0));
 * CHECK_RC(tapi_cfg_qdisc_enable(agent, ifname));
 * @endcode
 *
 * @cmd{tc qdisc add dev eth1 clsact}
 * @code
 * CHECK_RC(tapi_cfg_qdisc_clsact_add(agent, ifname));
 * @endcode
 */

#ifndef __TE_TAPI_CFG_QDISC_H__
#define __TE_TAPI_CFG_QDISC_H__

#include "te_defs.h"
#include "te_errno.h"
#include "te_kvpair.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Qdisc kind support */
typedef enum tapi_cfg_qdisc_kind_t {
    /** Unknown qdisc kind */
    TAPI_CFG_QDISC_KIND_UNKNOWN,
    /** NetEm qdisc kind */
    TAPI_CFG_QDISC_KIND_NETEM,
    /** TBF qdisc kind */
    TAPI_CFG_QDISC_KIND_TBF,
    /** clsact qdisc */
    TAPI_CFG_QDISC_KIND_CLSACT,
    /** mqprio qdisc */
    TAPI_CFG_QDISC_KIND_MQPRIO,
    /** Kernel default root qdisc: there is no root qdisc instance */
    TAPI_CFG_QDISC_KIND_DEFAULT,
    /** Qdisc of a kind TE cannot create (e.g. created outside TE) */
    TAPI_CFG_QDISC_KIND_OTHER,
} tapi_cfg_qdisc_kind_t;

/**
 * OID format of a qdisc instance: arguments are the Test Agent, the
 * interface and the instance name (@c root or @c clsact).
 */
#define TAPI_CFG_QDISC_FMT "/agent:%s/interface:%s/tc:/qdisc:%s"

/** OID format of the root qdisc instance */
#define TAPI_CFG_QDISC_ROOT_FMT "/agent:%s/interface:%s/tc:/qdisc:root"

/** OID format of the clsact qdisc instance */
#define TAPI_CFG_QDISC_CLSACT_FMT "/agent:%s/interface:%s/tc:/qdisc:clsact"

/**
 * OID format of a parameter of the root qdisc: arguments are the Test
 * Agent, the interface and the parameter name.
 */
#define TAPI_CFG_QDISC_PARAM_FMT TAPI_CFG_QDISC_ROOT_FMT "/param:%s"

/**
 * Synchronize the qdiscs of an interface with the agent.
 *
 * The functions of this TAPI that read the qdiscs call it; call it before
 * reading them with other functions.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending (see @ref tapi_cfg_qdisc_pending):
 *                      a synchronization would drop it.
 * @retval Other        Error of the synchronization.
 */
extern te_errno tapi_cfg_qdisc_sync(const char *ta, const char *if_name);

/**
 * Get the kind of the root qdisc. The qdiscs are synchronized first.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] kind     Kind: @c TAPI_CFG_QDISC_KIND_DEFAULT if there is no
 *                      root qdisc instance, @c TAPI_CFG_QDISC_KIND_OTHER
 *                      for a kind this TAPI does not know.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization or of reading the
 *                      kind.
 */
extern te_errno tapi_cfg_qdisc_root_get_kind(const char *ta,
                                             const char *if_name,
                                             tapi_cfg_qdisc_kind_t *kind);

/**
 * Get the kernel handle of the root qdisc. The kernel chooses the handle
 * of a root qdisc TE creates. The qdiscs are synchronized first.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] handle   Handle as "<major in hex>:"; free() it.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no root qdisc instance: the root qdisc is
 *                      the kernel default.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization or of reading the
 *                      handle.
 */
extern te_errno tapi_cfg_qdisc_root_get_handle(const char *ta,
                                               const char *if_name,
                                               char **handle);

/**
 * Create the root qdisc with its parameters in one commit: the agent
 * sends one request. The qdiscs are synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param kind      Kind: @c TAPI_CFG_QDISC_KIND_NETEM or
 *                  @c TAPI_CFG_QDISC_KIND_TBF.
 * @param params    Parameters as names and values (the parameters of
 *                  @c /agent/interface/tc/qdisc/param in
 *                  @c doc/cm/cm_tc.yml), or @c NULL for none. A name must
 *                  not repeat.
 *
 * @return Status code.
 * @retval 0            The kernel created the qdisc.
 * @retval TE_EINVAL    An argument is @c NULL, or @p kind is not a kind of
 *                      a root qdisc.
 * @retval TE_EOPNOTSUPP @p kind is @c TAPI_CFG_QDISC_KIND_MQPRIO: mqprio
 *                      needs its configuration, which this TAPI does not
 *                      set.
 * @retval TE_EEXIST    A root qdisc exists (delete it with
 *                      tapi_cfg_qdisc_root_del() first).
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval TE_EPERM     Another local command sequence is open in
 *                      Configurator: nothing is sent, and the qdisc is
 *                      left added to that sequence.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel (e.g. @c TE_EINVAL from the agent for tbf
 *                      without @c rate, @c bucket and @c limit or
 *                      @c latency);
 *                      Configurator rolls back the local changes, and
 *                      there is no root qdisc.
 */
extern te_errno tapi_cfg_qdisc_root_add(const char *ta, const char *if_name,
                                        tapi_cfg_qdisc_kind_t kind,
                                        const te_kvpair_h *params);

/**
 * Delete the root qdisc: the kernel default comes back. The qdiscs are
 * synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 * @retval 0            Success, also when there is no root qdisc or the
 *                      interface is gone.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization, or returned by
 *                      Configurator, the agent or the kernel.
 */
extern te_errno tapi_cfg_qdisc_root_del(const char *ta, const char *if_name);

/**
 * Get a parameter of the root qdisc. The qdiscs are synchronized first.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  param    Parameter name.
 * @param[out] value    Parameter value as the kernel reports it; free()
 *                      it.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no root qdisc, or its kind has no such
 *                      parameter.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization or of reading the
 *                      parameter.
 */
extern te_errno tapi_cfg_qdisc_root_get_param(const char *ta,
                                              const char *if_name,
                                              const char *param,
                                              char **value);

/**
 * Set a parameter of the root qdisc and apply it at once: netem and tbf
 * are changed in place. The qdiscs are synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param param     Parameter name.
 * @param value     Parameter value.
 *
 * @return Status code.
 * @retval 0            The kernel accepted the change.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no root qdisc.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval TE_EACCES    Another local command sequence is open in
 *                      Configurator: nothing is changed.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel; the root qdisc is left as it was.
 */
extern te_errno tapi_cfg_qdisc_root_set_param(const char *ta,
                                              const char *if_name,
                                              const char *param,
                                              const char *value);

/**
 * Create the clsact qdisc. It is independent of the root qdisc. A legacy
 * ingress qdisc is replaced by clsact. The qdiscs are synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 * @retval 0            Success, also when clsact exists.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization, or returned by
 *                      Configurator, the agent or the kernel.
 */
extern te_errno tapi_cfg_qdisc_clsact_add(const char *ta,
                                          const char *if_name);

/**
 * Delete the clsact qdisc; its BPF programs are unlinked first. The
 * qdiscs are synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 * @retval 0            Success, also when there is no clsact or the
 *                      interface is gone.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization, or returned by
 *                      Configurator, the agent or the kernel.
 */
extern te_errno tapi_cfg_qdisc_clsact_del(const char *ta,
                                          const char *if_name);

/**
 * Check whether the clsact qdisc exists. A legacy ingress qdisc is listed
 * as the clsact instance too. The qdiscs are synchronized first.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] present  Whether the clsact instance exists.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization.
 */
extern te_errno tapi_cfg_qdisc_clsact_is_present(const char *ta,
                                                 const char *if_name,
                                                 bool *present);

/**
 * Set a parameter of the clsact qdisc (@c bpf_ingress or @c bpf_egress)
 * and apply it at once. An empty value unlinks the program of the hook.
 * Setting the program that is linked changes nothing. The qdiscs are
 * synchronized first.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param param     Parameter name.
 * @param value     OID of a BPF program, or empty string.
 *
 * @return Status code.
 * @retval 0            Success, also for an empty @p value when there is
 *                      no clsact qdisc or the interface is gone.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no clsact qdisc to link a program to.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval TE_EACCES    Another local command sequence is open in
 *                      Configurator: nothing is changed.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel (e.g. for an OID that names no program); the
 *                      hook is left as it was.
 */
extern te_errno tapi_cfg_qdisc_clsact_set_param(const char *ta,
                                                const char *if_name,
                                                const char *param,
                                                const char *value);

/**
 * Get status of qdisc
 *
 * The qdisc is the one the earlier TAPI works on (see @ref tapi_conf_qdisc).
 * The qdiscs are synchronized first unless a qdisc is pending.
 *
 * @param[in]   ta          Test Agent
 * @param[in]   if_name     Interface Name
 * @param[out]  enabled     Whether the qdisc exists in the kernel:
 *                          @c false while it is pending (see
 *                          @ref tapi_cfg_qdisc_pending) or when there is
 *                          none
 *
 * @return Status Code
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval Other        Error of the synchronization.
 */
extern te_errno tapi_cfg_qdisc_get_enabled(const char *ta,
                                           const char *if_name,
                                           bool *enabled);

/**
 * Set status: activated or deactivated
 *
 * The qdisc is the one the earlier TAPI works on (see @ref tapi_conf_qdisc).
 *
 * Enabling a pending qdisc (see @ref tapi_cfg_qdisc_pending) commits it
 * with the parameters queued for it: the agent sends one request, and
 * the result is returned. Enabling commits only that qdisc: if other
 * local changes are open in Configurator, it fails with @c TE_EPERM.
 * Enabling an existing qdisc changes nothing.
 *
 * Disabling deletes the qdisc: the root qdisc, or clsact if it exists and
 * the root qdisc does not; for the root qdisc the kernel default comes
 * back.
 *
 * Unless a qdisc is pending, the qdiscs are synchronized first.
 *
 * @param ta          Test Agent
 * @param if_name     Interface Name
 * @param enabled     Activate or deactivate
 *
 * @return Status Code
 * @retval 0            Success, also when disabling without a qdisc.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    Enabling without a qdisc: set its kind first.
 * @retval TE_EBUSY     Disabling a pending qdisc.
 * @retval TE_EPERM     Enabling while other local changes are open in
 *                      Configurator: nothing is sent.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel. A refused enabling leaves no qdisc:
 *                      Configurator rolls back the local changes.
 */
extern te_errno tapi_cfg_qdisc_set_enabled(const char *ta,
                                           const char *if_name,
                                           bool enabled);

/**
 * Activate qdisc for interface (see tapi_cfg_qdisc_set_enabled())
 *
 * @param ta        Test Agent
 * @param if_name   Interface Name
 *
 * @return Status Code
 */
static inline te_errno
tapi_cfg_qdisc_enable(const char *ta, const char *if_name)
{
    return tapi_cfg_qdisc_set_enabled(ta, if_name, true);
}

/**
 * Deactivate qdisc for interface (see tapi_cfg_qdisc_set_enabled())
 *
 * @param ta        Test Agent
 * @param if_name   Interface Name
 *
 * @return Status Code
 */
static inline te_errno
tapi_cfg_qdisc_disable(const char *ta, const char *if_name)
{
    return tapi_cfg_qdisc_set_enabled(ta, if_name, false);
}

/**
 * Set the kind of a qdisc
 *
 * @c TAPI_CFG_QDISC_KIND_CLSACT works on the clsact qdisc, other kinds on
 * the root qdisc. Without that qdisc, this adds it to the Configurator
 * database only: the qdisc is pending until it is enabled, and the
 * parameters set meanwhile are queued for it (see
 * @ref tapi_cfg_qdisc_pending). On an existing qdisc, the same kind
 * changes nothing, and another kind replaces the qdisc at once with one
 * of that kind with default parameters (see @ref tapi_cfg_qdisc_changes).
 * The qdiscs are synchronized first.
 *
 * @param ta        Test Agent
 * @param if_name   Interface Name
 * @param kind      Qdisc kind
 *
 * @return Status Code
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL or @p kind is not a qdisc
 *                      kind, or the new kind is refused (e.g. tbf without
 *                      its parameters, which libnl in the agent refuses
 *                      before any request): the qdisc is left as it was.
 * @retval TE_EOPNOTSUPP @p kind is @c TAPI_CFG_QDISC_KIND_MQPRIO: mqprio
 *                      needs its configuration, which this TAPI does not
 *                      set.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval TE_EACCES    The qdisc exists, and a local command sequence is
 *                      open in Configurator: nothing is changed.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel.
 */
extern te_errno tapi_cfg_qdisc_set_kind(const char *ta,
                                        const char *if_name,
                                        tapi_cfg_qdisc_kind_t kind);

/**
 * Get the kind of the qdisc
 *
 * The qdisc is the root qdisc, or clsact if it exists and the root qdisc
 * does not. The qdiscs are synchronized first.
 *
 * @param ta        Test Agent
 * @param if_name   Interface Name
 * @param kind      Qdisc kind
 *
 * @return Status Code
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL, or the qdisc has a kind this
 *                      TAPI does not know (e.g. pfifo, a legacy ingress):
 *                      @p kind is not changed.
 * @retval TE_ENOENT    There is no qdisc.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization or of reading the
 *                      kind.
 */
extern te_errno tapi_cfg_qdisc_get_kind(const char *ta,
                                        const char *if_name,
                                        tapi_cfg_qdisc_kind_t *kind);

/**
 * Convert qdisc kind enum to string
 *
 * @param kind      Qdisc kind
 *
 * @return kind string, or @c NULL for @c TAPI_CFG_QDISC_KIND_UNKNOWN,
 *         @c TAPI_CFG_QDISC_KIND_DEFAULT and @c TAPI_CFG_QDISC_KIND_OTHER
 */
extern const char *tapi_cfg_qdisc_kind2str(tapi_cfg_qdisc_kind_t kind);

/**
 * Convert qdisc kind string to kind enum
 *
 * @param string    Qdisc kind
 *
 * @return kind enum, @c TAPI_CFG_QDISC_KIND_UNKNOWN for an unknown string
 */
extern tapi_cfg_qdisc_kind_t tapi_cfg_qdisc_str2kind(const char *string);

/**
 * Get value of qdisc parameter as string
 *
 * The parameter is one of the root qdisc, or of clsact if it exists and
 * the root qdisc does not. The qdiscs are synchronized first.
 *
 * @note value should be free() after use
 *
 * @param[in]  ta       Test Agent
 * @param[in]  if_name  Interface name
 * @param[in]  param    qdisc parameter name
 * @param[out] value    Parameter value
 *
 * @return Status code
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no qdisc, or its kind has no such
 *                      parameter.
 * @retval TE_EBUSY     A qdisc is pending.
 * @retval Other        Error of the synchronization or of reading the
 *                      parameter.
 */
extern te_errno tapi_cfg_qdisc_get_param(
    const char *ta, const char *if_name, const char *param, char **value);

/**
 * Set value of qdisc parameter as string
 *
 * The parameter is one of the pending qdisc; otherwise of the root qdisc,
 * or of clsact if it exists and the root qdisc does not. The value is
 * queued for enabling while the qdisc is pending (see
 * @ref tapi_cfg_qdisc_pending). Otherwise the qdiscs are synchronized,
 * and the value is applied at once.
 *
 * @param ta        Test Agent
 * @param if_name   Interface name
 * @param param     qdisc parameter name
 * @param value     Parameter value
 *
 * @return Status code
 * @retval 0            The value is queued, or the kernel accepted it.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    There is no qdisc: set its kind first.
 * @retval TE_EACCES    The qdisc exists, and a local command sequence is
 *                      open in Configurator: nothing is changed.
 * @retval Other        Error returned by Configurator, the agent or the
 *                      kernel; an existing qdisc is left as it was.
 */
extern te_errno tapi_cfg_qdisc_set_param(
    const char *ta, const char *if_name, const char *param,
    const char *value);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* !__TE_TAPI_CFG_QDISC_H__ */

/**@} <!-- END tapi_conf_qdisc --> */
