/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control netlink requests
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"
#include "te_defs.h"
#include "logger_api.h"

#include "conf_tc_nl.h"

#include <sys/socket.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <netlink/msg.h>
#include <netlink/attr.h>

/** Netlink socket, opened on first use */
static struct nl_sock *tc_nl_sock = NULL;

/** Request state */
typedef struct tc_nl_req {
    /** The reply is complete: ACK, error or end of the dump */
    bool done;
    /** errno of the error reply or of the end of a dump (0: none) */
    int kernel_errno;
    /** Qdisc dump: a message of the interface cannot be parsed */
    bool parse_failed;
    /** Dump: interface to report */
    int if_index;
    /** Qdisc dump: callback */
    conf_tc_nl_qdisc_cb cb;
    /** Filter dump: callback */
    conf_tc_nl_msg_cb msg_cb;
    /** Dump: callback argument */
    void *arg;
} tc_nl_req;

/* See the description in conf_tc_nl.h */
te_errno
conf_tc_nl_error2te_errno(int nl_error)
{
    if (nl_error < 0)
        nl_error = -nl_error;

    switch (nl_error)
    {
        case NLE_SUCCESS:       return 0;
        case NLE_EXIST:         return TE_RC(TE_TA_UNIX, TE_EEXIST);
        case NLE_NOMEM:         return TE_RC(TE_TA_UNIX, TE_ENOMEM);
        case NLE_INVAL:         return TE_RC(TE_TA_UNIX, TE_EINVAL);
        case NLE_RANGE:         return TE_RC(TE_TA_UNIX, TE_EINVAL);
        case NLE_OPNOTSUPP:     return TE_RC(TE_TA_UNIX, TE_EOPNOTSUPP);
        case NLE_OBJ_NOTFOUND:  return TE_RC(TE_TA_UNIX, TE_ENOENT);
        case NLE_MISSING_ATTR:  return TE_RC(TE_TA_UNIX, TE_EINVAL);
        case NLE_DUMP_INTR:     return TE_RC(TE_TA_UNIX, TE_EAGAIN);

        default:
            ERROR("Cannot convert libnl error to TE error: %s",
                  nl_geterror(nl_error));
            return TE_RC(TE_TA_UNIX, TE_EFAIL);
    }
}

static void
tc_nl_sock_close(void)
{
    if (tc_nl_sock == NULL)
        return;

    nl_close(tc_nl_sock);
    nl_socket_free(tc_nl_sock);
    tc_nl_sock = NULL;
}

static struct nl_sock *
tc_nl_sock_get(void)
{
#ifdef HAVE_NETLINK_EXT_ACK
    int one = 1;
#endif
    int rc;

    if (tc_nl_sock != NULL)
        return tc_nl_sock;

    tc_nl_sock = nl_socket_alloc();
    if (tc_nl_sock == NULL)
        return NULL;

    rc = nl_connect(tc_nl_sock, NETLINK_ROUTE);
    if (rc < 0)
    {
        ERROR("Failed to connect TC netlink socket: %s", nl_geterror(rc));
        nl_socket_free(tc_nl_sock);
        tc_nl_sock = NULL;
        return NULL;
    }

#ifdef HAVE_NETLINK_EXT_ACK
    if (setsockopt(nl_socket_get_fd(tc_nl_sock), SOL_NETLINK,
                   NETLINK_EXT_ACK, &one, sizeof(one)) != 0)
        VERB("Extended ACK is not supported, kernel messages are not logged");
#endif

    return tc_nl_sock;
}

/* See the description in conf_tc_nl.h */
void
conf_tc_nl_fini(void)
{
    tc_nl_sock_close();
}

/**
 * Log the message of an extended ACK of an error, if the kernel sent one.
 * Without NETLINK_EXT_ACK in the headers (before Linux 4.12) the kernel
 * is not asked for it, and nothing is logged.
 *
 * @param nlerr     Error message.
 */
static void
tc_nl_log_extack(struct nlmsgerr *nlerr)
{
#ifdef HAVE_NETLINK_EXT_ACK
    struct nlmsghdr *nlh = (struct nlmsghdr *)((char *)nlerr - NLMSG_HDRLEN);
    struct nlattr *tb[NLMSGERR_ATTR_MAX + 1];
    size_t ack_len = sizeof(*nlerr);
    struct nlattr *attrs;
    int len;

    if (!(nlh->nlmsg_flags & NLM_F_ACK_TLVS))
        return;

    if (!(nlh->nlmsg_flags & NLM_F_CAPPED))
        ack_len += nlerr->msg.nlmsg_len - NLMSG_HDRLEN;

    len = (int)nlh->nlmsg_len - NLMSG_HDRLEN - (int)ack_len;
    if (len <= 0)
        return;

    attrs = (struct nlattr *)((char *)nlerr + ack_len);
    if (nla_parse(tb, NLMSGERR_ATTR_MAX, attrs, len, NULL) < 0)
        return;

    if (tb[NLMSGERR_ATTR_MSG] != NULL)
        RING("Kernel message: %s", nla_get_string(tb[NLMSGERR_ATTR_MSG]));
#else
    UNUSED(nlerr);
#endif
}

static int
tc_nl_err_cb(struct sockaddr_nl *nla, struct nlmsgerr *nlerr, void *arg)
{
    tc_nl_req *req = arg;

    UNUSED(nla);

    req->kernel_errno = -nlerr->error;
    req->done = true;
    if (req->kernel_errno != 0)
        tc_nl_log_extack(nlerr);

    return NL_STOP;
}

static int
tc_nl_ack_cb(struct nl_msg *msg, void *arg)
{
    tc_nl_req *req = arg;

    UNUSED(msg);
    req->done = true;

    return NL_STOP;
}

/*
 * NLMSG_DONE ends a dump with its status: a negative errno if the dump
 * failed in the kernel. libnl does not check it.
 */
static int
tc_nl_finish_cb(struct nl_msg *msg, void *arg)
{
    tc_nl_req *req = arg;
    struct nlmsghdr *nlh = nlmsg_hdr(msg);
    int status;

    if (nlmsg_datalen(nlh) >= (int)sizeof(status))
    {
        memcpy(&status, nlmsg_data(nlh), sizeof(status));
        if (status < 0)
            req->kernel_errno = -status;
    }
    req->done = true;

    return NL_STOP;
}

static void
tc_nl_parse_obj_cb(struct nl_object *obj, void *arg)
{
    struct rtnl_qdisc **qdisc = arg;

    nl_object_get(obj);
    *qdisc = (struct rtnl_qdisc *)obj;
}

static int
tc_nl_dump_valid_cb(struct nl_msg *msg, void *arg)
{
    tc_nl_req *req = arg;
    struct nlmsghdr *nlh = nlmsg_hdr(msg);
    struct tcmsg *tcm = nlmsg_data(nlh);
    struct nlattr *tb[TCA_MAX + 1];
    struct rtnl_qdisc *qdisc = NULL;

    if (tcm->tcm_ifindex != req->if_index)
        return NL_SKIP;

    if (req->msg_cb != NULL)
    {
        req->msg_cb(nlh, req->arg);
        return NL_OK;
    }

    if (nlmsg_parse(nlh, sizeof(*tcm), tb, TCA_MAX, NULL) < 0 ||
        nl_msg_parse(msg, tc_nl_parse_obj_cb, &qdisc) < 0 || qdisc == NULL)
    {
        /* The dump fails, once it is read to the end */
        ERROR("Failed to parse a qdisc of interface %d", req->if_index);
        req->parse_failed = true;
        return NL_SKIP;
    }

    req->cb(qdisc, tb[TCA_OPTIONS], req->arg);
    rtnl_qdisc_put(qdisc);

    return NL_OK;
}

/**
 * Send a message and receive replies up to ACK, error or end of dump.
 *
 * @param msg       Message.
 * @param req       Request state (callbacks are set from it).
 * @param dump      Whether the request is a dump.
 *
 * @return Status code.
 */
static te_errno
tc_nl_exchange(struct nl_msg *msg, tc_nl_req *req, bool dump)
{
    struct nl_sock *sock = tc_nl_sock_get();
    struct nl_cb *cb;
    te_errno rc = 0;
    int nl_rc;

    if (sock == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOTCONN);

    cb = nl_cb_alloc(NL_CB_DEFAULT);
    if (cb == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);

    nl_rc = nl_cb_err(cb, NL_CB_CUSTOM, tc_nl_err_cb, req);
    if (nl_rc >= 0)
        nl_rc = nl_cb_set(cb, NL_CB_ACK, NL_CB_CUSTOM, tc_nl_ack_cb, req);
    if (nl_rc >= 0)
        nl_rc = nl_cb_set(cb, NL_CB_FINISH, NL_CB_CUSTOM, tc_nl_finish_cb,
                          req);
    if (nl_rc >= 0 && dump)
        nl_rc = nl_cb_set(cb, NL_CB_VALID, NL_CB_CUSTOM,
                          tc_nl_dump_valid_cb, req);
    if (nl_rc < 0)
    {
        rc = conf_tc_nl_error2te_errno(nl_rc);
        goto out;
    }

    nl_rc = nl_send_auto(sock, msg);
    if (nl_rc < 0)
    {
        ERROR("Failed to send TC netlink request: %s", nl_geterror(nl_rc));
        rc = conf_tc_nl_error2te_errno(nl_rc);
        /* As on a receive failure: the next request opens a new socket */
        tc_nl_sock_close();
        goto out;
    }

    while (!req->done)
    {
        nl_rc = nl_recvmsgs(sock, cb);
        if (req->kernel_errno != 0)
            break;
        if (nl_rc == -NLE_DUMP_INTR)
        {
            /* The dump is complete, but changed while it was read */
            VERB("TC netlink dump was interrupted");
            rc = TE_RC(TE_TA_UNIX, TE_EAGAIN);
            goto out;
        }
        if (nl_rc < 0)
        {
            ERROR("Failed to receive TC netlink reply: %s",
                  nl_geterror(nl_rc));
            rc = conf_tc_nl_error2te_errno(nl_rc);
            tc_nl_sock_close();
            goto out;
        }
    }

    if (req->kernel_errno != 0)
        rc = TE_OS_RC(TE_TA_UNIX, req->kernel_errno);
    else if (req->parse_failed)
        rc = TE_RC(TE_TA_UNIX, TE_EPROTO);

out:
    nl_cb_put(cb);
    return rc;
}

/* See the description in conf_tc_nl.h */
te_errno
conf_tc_nl_request(struct nl_msg *msg)
{
    tc_nl_req req = { .done = false };

    return tc_nl_exchange(msg, &req, false);
}

/**
 * Send a dump request about an interface and receive the dump.
 *
 * @param type      Request type.
 * @param parent    @c tcm_parent of the request.
 * @param req       Request state with the interface and the callback.
 *
 * @return Status code.
 */
static te_errno
tc_nl_dump(int type, uint32_t parent, tc_nl_req *req)
{
    struct tcmsg tchdr = { .tcm_family = AF_UNSPEC,
                           .tcm_ifindex = req->if_index,
                           .tcm_parent = parent };
    struct nl_msg *msg;
    te_errno rc;

    msg = nlmsg_alloc_simple(type, NLM_F_DUMP);
    if (msg == NULL)
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);

    if (nlmsg_append(msg, &tchdr, sizeof(tchdr), NLMSG_ALIGNTO) < 0)
    {
        nlmsg_free(msg);
        return TE_RC(TE_TA_UNIX, TE_ENOMEM);
    }

    rc = tc_nl_exchange(msg, req, true);
    nlmsg_free(msg);

    return rc;
}

/* See the description in conf_tc_nl.h */
te_errno
conf_tc_nl_qdisc_dump(int if_index, conf_tc_nl_qdisc_cb cb, void *arg)
{
    tc_nl_req req = { .done = false, .if_index = if_index,
                      .cb = cb, .arg = arg };

    return tc_nl_dump(RTM_GETQDISC, 0, &req);
}

/* See the description in conf_tc_nl.h */
te_errno
conf_tc_nl_filter_dump(int if_index, uint32_t parent, conf_tc_nl_msg_cb cb,
                       void *arg)
{
    tc_nl_req req = { .done = false, .if_index = if_index,
                      .msg_cb = cb, .arg = arg };

    return tc_nl_dump(RTM_GETTFILTER, parent, &req);
}
