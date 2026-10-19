/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief mqprio qdisc configuration
 *
 * @defgroup tapi_conf_mqprio mqprio qdisc configuration
 * @ingroup tapi_conf
 * @{
 *
 * The mqprio qdisc is a root qdisc of an interface
 * (@c /agent/interface/tc/qdisc:root with the value @c mqprio, see
 * @c doc/cm/cm_tc.yml). Every function that changes it does so in one
 * commit. mqprio cannot be changed in place: the agent deletes the
 * current root qdisc and creates the new one, and if the kernel refuses
 * the new one, it creates the previous one again.
 *
 * The functions read mqprio as the kernel reports it, which the kernel
 * builds from the state of the interface: e.g. once the Tx queues are
 * reduced, priorities 1..15 mapped to a TC whose queue range no longer
 * fits read TC 0 (priority 0 is never remapped), and @c num_tc reads 0
 * only when the queue range of TC 0 no longer fits; the map also reads
 * what a driver has changed. Every function synchronizes the qdiscs of
 * the interface first.
 *
 * The packets sent by every Tx queue are counted by tapi_cfg_txq.h.
 *
 * @section tapi_cfg_mqprio_example Example of usage
 *
 * Offload 4 TCs of one queue each, similarly to:
 *
 * @cmd{tc qdisc add dev eth1 root mqprio num_tc 4
 *      map 0 1 2 3 0 1 2 3 0 1 2 3 0 1 2 3
 *      queues 1@0 1@1 1@2 1@3 hw 1}
 * @code
 * #include "tapi_cfg_mqprio.h"
 *
 * const char *ta = "Agt_A";
 * const char *if_name = "eth1";
 * tapi_cfg_mqprio mq = {
 *     .hw = true,
 *     .mode = TAPI_CFG_MQPRIO_MODE_NONE,
 *     .shaper = TAPI_CFG_MQPRIO_SHAPER_NONE,
 *     .num_tc = 4,
 * };
 * bool offload;
 * unsigned int i;
 *
 * for (i = 0; i < TAPI_CFG_MQPRIO_PRIOS; i++)
 *     mq.map[i] = i % mq.num_tc;
 * for (i = 0; i < mq.num_tc; i++)
 * {
 *     mq.count[i] = 1;
 *     mq.offset[i] = i;
 * }
 *
 * CHECK_RC(tapi_cfg_mqprio_add(ta, if_name, &mq));
 * CHECK_RC(tapi_cfg_mqprio_get(ta, if_name, &mq, &offload));
 * ...
 * CHECK_RC(tapi_cfg_mqprio_del(ta, if_name));
 * @endcode
 */

#ifndef __TE_TAPI_CFG_MQPRIO_H__
#define __TE_TAPI_CFG_MQPRIO_H__

#include "te_defs.h"
#include "te_errno.h"
#include "tapi_dcb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Number of priorities in the priority map */
#define TAPI_CFG_MQPRIO_PRIOS   16

/** Maximum number of traffic classes */
#define TAPI_CFG_MQPRIO_MAX_TC  16

/** mqprio mode (TCA_MQPRIO_MODE) */
typedef enum tapi_cfg_mqprio_mode {
    /** Attribute not sent */
    TAPI_CFG_MQPRIO_MODE_NONE,
    /** dcb */
    TAPI_CFG_MQPRIO_MODE_DCB,
    /** channel */
    TAPI_CFG_MQPRIO_MODE_CHANNEL,
} tapi_cfg_mqprio_mode;

/** mqprio shaper (TCA_MQPRIO_SHAPER) */
typedef enum tapi_cfg_mqprio_shaper {
    /** Attribute not sent */
    TAPI_CFG_MQPRIO_SHAPER_NONE,
    /** dcb */
    TAPI_CFG_MQPRIO_SHAPER_DCB,
    /** bw_rlimit */
    TAPI_CFG_MQPRIO_SHAPER_BW_RLIMIT,
} tapi_cfg_mqprio_shaper;

/**
 * mqprio configuration.
 *
 * Fields of TCs from @c num_tc on are not sent and read as 0. The
 * functions that change mqprio refuse with @c TE_EINVAL, before anything
 * is changed, a configuration that the agent would refuse at the commit:
 * @c num_tc not in 1..16, a priority mapped to a TC from @c num_tc on,
 * mode, shaper or rates without @c hw, rates without the @c bw_rlimit
 * shaper (or an unknown mode or shaper).
 */
typedef struct tapi_cfg_mqprio {
    /** Hardware offload: requested, or as the driver left it */
    bool hw;
    /** Mode */
    tapi_cfg_mqprio_mode mode;
    /** Shaper */
    tapi_cfg_mqprio_shaper shaper;
    /** Number of TCs, 1..16 (reads 0 when the kernel reports no TCs) */
    unsigned int num_tc;
    /** TC of a priority */
    uint8_t map[TAPI_CFG_MQPRIO_PRIOS];
    /** Number of Tx queues of a TC */
    uint16_t count[TAPI_CFG_MQPRIO_MAX_TC];
    /** First Tx queue of a TC */
    uint16_t offset[TAPI_CFG_MQPRIO_MAX_TC];
    /** Send min_rate */
    bool min_rate_set;
    /** Send max_rate */
    bool max_rate_set;
    /** Minimum rates of TCs, bytes/s */
    uint64_t min_rate[TAPI_CFG_MQPRIO_MAX_TC];
    /** Maximum rates of TCs, bytes/s */
    uint64_t max_rate[TAPI_CFG_MQPRIO_MAX_TC];
} tapi_cfg_mqprio;

/**
 * Check whether the root qdisc of an interface is mqprio.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] present  Whether the root qdisc is mqprio.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_EBUSY     A qdisc is pending (see tapi_cfg_qdisc.h).
 * @retval Other        Error of the synchronization or of reading the
 *                      kind.
 */
extern te_errno tapi_cfg_mqprio_is_present(const char *ta,
                                           const char *if_name,
                                           bool *present);

/**
 * Create an mqprio root qdisc in one commit.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param cfg       Configuration.
 *
 * @return Status code.
 * @retval 0                Success.
 * @retval TE_EINVAL        An argument is @c NULL, or the configuration
 *                          is one the agent would refuse (see
 *                          tapi_cfg_mqprio): nothing is changed; or the
 *                          kernel refused it (e.g. queues the interface
 *                          does not have).
 * @retval TE_EEXIST        A root qdisc other than the kernel default
 *                          exists.
 * @retval TE_EOPNOTSUPP    The agent is built without libnl mqprio
 *                          support, or the tc configuration model
 *                          (@c doc/cm/cm_tc.yml) is not registered in
 *                          Configurator.
 * @retval TE_ENOENT        The kernel has no @c sch_mqprio (unknown qdisc
 *                          kind).
 * @retval TE_EBUSY         A qdisc is pending (see tapi_cfg_qdisc.h).
 * @retval Other            Kernel or driver errno, or error returned by
 *                          Configurator. There is no root qdisc then.
 */
extern te_errno tapi_cfg_mqprio_add(const char *ta, const char *if_name,
                                    const tapi_cfg_mqprio *cfg);

/**
 * Replace the mqprio root qdisc in one commit.
 *
 * The agent deletes the current mqprio and creates the new one; if the
 * kernel refuses the new one, the previous one is created again. Nothing
 * is sent if the configuration equals the one the kernel reports.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param cfg       Configuration.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    Refused before any request or by the kernel (see
 *                      tapi_cfg_mqprio_add()).
 * @retval TE_ENOENT    The root qdisc is not mqprio.
 * @retval TE_EBUSY     A qdisc is pending (see tapi_cfg_qdisc.h).
 * @retval Other        Kernel or driver errno, or error returned by
 *                      Configurator. The previous mqprio is in place
 *                      then, unless the kernel refused it too or it
 *                      cannot be re-created as read back (e.g. @c num_tc
 *                      @c 0 after a channel shrink): the agent logs it
 *                      with ERROR() and the default root remains.
 */
extern te_errno tapi_cfg_mqprio_set(const char *ta, const char *if_name,
                                    const tapi_cfg_mqprio *cfg);

/**
 * Read the mqprio root qdisc as the kernel reports it.
 *
 * Mode and shaper are @c NONE, and rates are not set, if the kernel does
 * not report them (they were not sent).
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] cfg      Configuration.
 * @param[out] offload  Whether the driver offloads the qdisc: @c hw as
 *                      the driver left it, the only report of an
 *                      offloaded mqprio (the kernel never reports
 *                      @c TCA_HW_OFFLOAD for mqprio); may be @c NULL.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    The root qdisc is not mqprio.
 * @retval TE_EPROTO    An unknown mode or shaper is reported.
 * @retval TE_EBUSY     A qdisc is pending (see tapi_cfg_qdisc.h).
 * @retval Other        Error of the synchronization or of reading.
 */
extern te_errno tapi_cfg_mqprio_get(const char *ta, const char *if_name,
                                    tapi_cfg_mqprio *cfg, bool *offload);

/**
 * Delete the mqprio root qdisc: the kernel default root comes back.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL.
 * @retval TE_ENOENT    The root qdisc is not mqprio.
 * @retval TE_EBUSY     A qdisc is pending (see tapi_cfg_qdisc.h).
 * @retval Other        Kernel or driver errno, or error returned by
 *                      Configurator.
 */
extern te_errno tapi_cfg_mqprio_del(const char *ta, const char *if_name);

/**
 * Build a DCB-mode mqprio configuration from an ETS configuration.
 *
 * The result has hardware offload, @c dcb mode and no shaper. The map
 * follows @c prio_tc of @p ets (priorities 8..15, which ETS does not
 * have, are mapped as priority 0); every TC gets one queue, TC @c i at
 * queue @c i.
 *
 * @param[in]  ets      ETS configuration.
 * @param[in]  num_tc   Number of TCs, 1..16.
 * @param[out] cfg      mqprio configuration.
 *
 * @return Status code.
 * @retval 0            Success.
 * @retval TE_EINVAL    An argument is @c NULL, @p num_tc is not in 1..16,
 *                      or @p ets maps a priority to a TC not below
 *                      @p num_tc.
 */
extern te_errno tapi_cfg_mqprio_from_ets(const tapi_dcb_ets_config *ets,
                                         unsigned int num_tc,
                                         tapi_cfg_mqprio *cfg);

/**
 * Set ETS and then mqprio.
 *
 * A driver may check an offloaded DCB-mode mqprio against the ETS
 * priority map, so ETS goes first. mqprio is created, or replaced if the
 * root qdisc is mqprio already. A configuration that the agent would
 * refuse (see tapi_cfg_mqprio_add()) is refused with @c TE_EINVAL before
 * ETS is changed. If the mqprio step fails, ETS stays as it is set: the
 * caller, or the Configurator restore, undoes it.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param ets       ETS configuration to set.
 * @param mqprio    mqprio configuration to set.
 *
 * @return Status code (see tapi_cfg_ets_set(), tapi_cfg_mqprio_add() and
 *         tapi_cfg_mqprio_set()).
 * @retval TE_EINVAL    An argument is @c NULL, or the agent would refuse
 *                      the mqprio configuration: nothing is changed.
 */
extern te_errno tapi_cfg_dcb_mqprio_apply(const char *ta,
                                          const char *if_name,
                                          const tapi_dcb_ets_config *ets,
                                          const tapi_cfg_mqprio *mqprio);

/**
 * Delete mqprio and then set ETS: the reverse of
 * tapi_cfg_dcb_mqprio_apply().
 *
 * mqprio goes first because whether a driver accepts ETS changes under an
 * active DCB-mode mqprio is not specified. It is not an error if the root
 * qdisc is not mqprio.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 * @param ets       ETS configuration to set.
 *
 * @return Status code (see tapi_cfg_mqprio_del() and tapi_cfg_ets_set()).
 * @retval TE_EINVAL    An argument is @c NULL: nothing is changed.
 */
extern te_errno tapi_cfg_dcb_mqprio_remove(const char *ta,
                                           const char *if_name,
                                           const tapi_dcb_ets_config *ets);

#ifdef __cplusplus
} /* extern "C" */
#endif

/**@} <!-- END tapi_conf_mqprio --> */

#endif /* !__TE_TAPI_CFG_MQPRIO_H__ */
