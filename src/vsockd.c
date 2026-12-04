/*
 * vsockd - virtio-vsock driver and resource manager for QNX 8.0.
 *
 * One process, one thread. The device interrupt and a housekeeping timer
 * arrive as pulses on the resource manager's own channel, so packet
 * processing and client requests never run at the same time and need no
 * locks. Blocking reads, writes, connects and accepts are handled with
 * deferred replies: the client stays reply-blocked until data, credit or a
 * peer answer arrives, and is then answered with MsgReply()/MsgError().
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/uio.h>

struct vs_ocb;
#define IOFUNC_OCB_T  struct vs_ocb
#define RESMGR_OCB_T  struct vs_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>

#include "virtio.h"
#include "vsock_proto.h"
#include "log.h"
#include "../include/vsock.h"

int g_verbose = 0;

#define CONN_RXBUF        (256u * 1024u)
#define MAX_BACKLOG       128
#define QUEUE_MAX         128
#define CONNECT_TIMEOUT   (2ull * 1000000000ull)
#define CLOSE_TIMEOUT     (2ull * 1000000000ull)
#define ADOPT_TIMEOUT     (5ull * 1000000000ull)

#define PULSE_IRQ   (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_TICK  (_PULSE_CODE_MINAVAIL + 2)

enum { ST_FREE = VSOCK_ST_FREE, ST_CONNECTING = VSOCK_ST_CONNECTING,
       ST_CONNECTED = VSOCK_ST_CONNECTED, ST_LISTEN = VSOCK_ST_LISTEN,
       ST_CLOSED = VSOCK_ST_CLOSED };

struct conn {
    struct conn     *next;
    struct vs_ocb   *ocb;          /* NULL while in a backlog or closing */
    struct conn     *listener;     /* set while waiting in a backlog */
    int              state;
    int              closing;      /* fd closed, waiting for the peer's RST */
    int              reset;
    uint32_t         peer_shut;
    uint32_t         local_shut;

    uint32_t         lport, rport;
    uint64_t         rcid;

    uint8_t         *rbuf;
    uint32_t         rcap, rhead, rlen;
    uint32_t         fwd_cnt, last_fwd_sent;

    uint32_t         peer_buf_alloc, peer_fwd_cnt, tx_cnt;
    uint64_t         rx_total, tx_total;

    rcvid_t          rd_rcvid;  size_t rd_nbytes;
    rcvid_t          wr_rcvid;  size_t wr_total, wr_done;
    rcvid_t          cn_rcvid;
    rcvid_t          ac_rcvid;

    struct conn     *backlog[MAX_BACKLOG];
    int              nbacklog, maxbacklog;
    uint32_t         token;
    uint64_t         deadline;

    iofunc_notify_t  notify[3];
};

struct vs_ocb {
    iofunc_ocb_t     hdr;
    struct conn     *c;
};

static struct virtio_dev  g_dev;
static struct vq          g_rxq, g_txq, g_evq;
static uint64_t           g_cid;
static struct conn       *g_conns;
static uint32_t           g_next_port = 49152;
static uint32_t           g_next_token = 1;
static int                g_iid = -1;
static int                g_poll_mode;

static iofunc_attr_t      g_attr;

/* ------------------------------------------------------------------ */

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static struct conn *conn_new(void)
{
    struct conn *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    c->rbuf = malloc(CONN_RXBUF);
    if (c->rbuf == NULL) {
        free(c);
        return NULL;
    }
    c->rcap = CONN_RXBUF;
    IOFUNC_NOTIFY_INIT(c->notify);
    c->next = g_conns;
    g_conns = c;
    return c;
}

static void conn_free(struct conn *c)
{
    for (struct conn **pp = &g_conns; *pp; pp = &(*pp)->next) {
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    }
    free(c->rbuf);
    free(c);
}

static uint32_t peer_credit(const struct conn *c)
{
    uint32_t in_flight = c->tx_cnt - c->peer_fwd_cnt;
    if (in_flight >= c->peer_buf_alloc) {
        return 0;
    }
    return c->peer_buf_alloc - in_flight;
}

static int is_eof(const struct conn *c)
{
    return c->reset || (c->peer_shut & VIRTIO_VSOCK_SHUTDOWN_SEND) || c->state == ST_CLOSED;
}

static int readable(const struct conn *c)
{
    if (c->state == ST_LISTEN) {
        return c->nbacklog > 0;
    }
    return c->rlen > 0 || (c->state != ST_FREE && c->state != ST_CONNECTING && is_eof(c));
}

static int writable(const struct conn *c)
{
    if (c->state != ST_CONNECTED) {
        return 0;
    }
    if (c->reset || (c->peer_shut & VIRTIO_VSOCK_SHUTDOWN_RCV)) {
        return 1; /* a write returns EPIPE at once */
    }
    return peer_credit(c) > 0;
}

static void notify_clients(struct conn *c)
{
    if (readable(c)) {
        iofunc_notify_trigger(c->notify, 1, IOFUNC_NOTIFY_INPUT);
    }
    if (writable(c)) {
        iofunc_notify_trigger(c->notify, 1, IOFUNC_NOTIFY_OUTPUT);
    }
}

/* ------------------------------------------------------------------ */
/* transmit side                                                       */

static void tx_reclaim(void)
{
    uint16_t id;
    uint32_t len;
    while (vq_pop_used(&g_txq, &id, &len)) {
        vq_put_desc(&g_txq, id);
    }
}

static int tx_desc(void)
{
    int id = vq_get_desc(&g_txq);
    if (id < 0) {
        tx_reclaim();
        id = vq_get_desc(&g_txq);
    }
    return id;
}

static void fill_hdr(struct vsock_hdr *h, struct conn *c, uint64_t dcid,
                     uint32_t sport, uint32_t dport, uint16_t op,
                     uint32_t flags, uint32_t len)
{
    memset(h, 0, sizeof(*h));
    h->src_cid  = g_cid;
    h->dst_cid  = dcid;
    h->src_port = sport;
    h->dst_port = dport;
    h->len      = len;
    h->type     = VIRTIO_VSOCK_TYPE_STREAM;
    h->op       = op;
    h->flags    = flags;
    if (c != NULL) {
        h->buf_alloc = c->rcap;
        h->fwd_cnt   = c->fwd_cnt;
        c->last_fwd_sent = c->fwd_cnt;
    }
}

/* Control packet (no payload). */
static int send_ctl(struct conn *c, uint64_t dcid, uint32_t sport, uint32_t dport,
                    uint16_t op, uint32_t flags)
{
    int id = tx_desc();
    if (id < 0) {
        LOG_ERR("tx queue full, dropping op %u", op);
        return EAGAIN;
    }
    fill_hdr(vq_buf(&g_txq, (uint16_t)id), c, dcid, sport, dport, op, flags, 0);
    vq_submit(&g_txq, (uint16_t)id, sizeof(struct vsock_hdr), 0);
    vq_kick(&g_txq);
    return EOK;
}

static int conn_send(struct conn *c, uint16_t op, uint32_t flags)
{
    return send_ctl(c, c->rcid, c->lport, c->rport, op, flags);
}

static void maybe_credit_update(struct conn *c)
{
    if (c->state != ST_CONNECTED || c->reset) {
        return;
    }
    if (c->fwd_cnt - c->last_fwd_sent >= c->rcap / 4) {
        conn_send(c, VIRTIO_VSOCK_OP_CREDIT_UPDATE, 0);
    }
}

/* Move as much of a pending write as the peer's credit and the tx queue allow. */
static void try_write(struct conn *c)
{
    if (c->wr_rcvid == 0) {
        return;
    }
    if (c->reset || (c->peer_shut & VIRTIO_VSOCK_SHUTDOWN_RCV) || c->state != ST_CONNECTED) {
        if (c->wr_done > 0) {
            MsgReply(c->wr_rcvid, (long)c->wr_done, NULL, 0);
        } else {
            MsgError(c->wr_rcvid, EPIPE);
        }
        c->wr_rcvid = 0;
        return;
    }

    int sent = 0;
    while (c->wr_done < c->wr_total) {
        uint32_t credit = peer_credit(c);
        if (credit == 0) {
            break;
        }
        size_t chunk = c->wr_total - c->wr_done;
        if (chunk > VSOCK_MAX_PAYLOAD) chunk = VSOCK_MAX_PAYLOAD;
        if (chunk > credit) chunk = credit;

        int id = tx_desc();
        if (id < 0) {
            break;
        }
        uint8_t *buf = vq_buf(&g_txq, (uint16_t)id);
        long got = MsgRead(c->wr_rcvid, buf + sizeof(struct vsock_hdr), chunk,
                           sizeof(io_write_t) + c->wr_done);
        if (got <= 0) {
            vq_put_desc(&g_txq, (uint16_t)id);
            MsgError(c->wr_rcvid, got < 0 ? errno : EFAULT);
            c->wr_rcvid = 0;
            return;
        }
        fill_hdr((struct vsock_hdr *)buf, c, c->rcid, c->lport, c->rport,
                 VIRTIO_VSOCK_OP_RW, 0, (uint32_t)got);
        vq_submit(&g_txq, (uint16_t)id, (uint32_t)(sizeof(struct vsock_hdr) + got), 0);
        c->tx_cnt   += (uint32_t)got;
        c->tx_total += (uint64_t)got;
        c->wr_done  += (size_t)got;
        sent = 1;
    }
    if (sent) {
        vq_kick(&g_txq);
    }

    if (c->wr_done == c->wr_total) {
        MsgReply(c->wr_rcvid, (long)c->wr_done, NULL, 0);
        c->wr_rcvid = 0;
    } else if (peer_credit(c) == 0) {
        conn_send(c, VIRTIO_VSOCK_OP_CREDIT_REQUEST, 0);
    }
}

/* ------------------------------------------------------------------ */
/* receive side                                                        */

static void reply_read(struct conn *c, rcvid_t rcvid, size_t nbytes)
{
    size_t n = c->rlen < nbytes ? c->rlen : nbytes;
    iov_t iov[2];
    int parts = 0;
    if (n > 0) {
        size_t first = c->rcap - c->rhead;
        if (first > n) first = n;
        SETIOV(&iov[parts], c->rbuf + c->rhead, first);
        parts++;
        if (n > first) {
            SETIOV(&iov[parts], c->rbuf, n - first);
            parts++;
        }
    }
    MsgReplyv(rcvid, (long)n, iov, parts);
    c->rhead = (uint32_t)((c->rhead + n) % c->rcap);
    c->rlen -= (uint32_t)n;
    c->fwd_cnt += (uint32_t)n;
    maybe_credit_update(c);
}

static void wake_reader(struct conn *c)
{
    if (c->rd_rcvid != 0 && (c->rlen > 0 || is_eof(c))) {
        reply_read(c, c->rd_rcvid, c->rd_nbytes);
        c->rd_rcvid = 0;
    }
}

static void wake_all(struct conn *c)
{
    wake_reader(c);
    try_write(c);
    notify_clients(c);
}

static struct conn *find_conn(const struct vsock_hdr *h)
{
    for (struct conn *c = g_conns; c; c = c->next) {
        if (c->state != ST_LISTEN && c->state != ST_FREE &&
            c->lport == h->dst_port && c->rport == h->src_port && c->rcid == h->src_cid) {
            return c;
        }
    }
    return NULL;
}

static struct conn *find_listener(uint32_t port)
{
    for (struct conn *c = g_conns; c; c = c->next) {
        if (c->state == ST_LISTEN && c->lport == port) {
            return c;
        }
    }
    return NULL;
}

static void reply_accept(struct conn *l, rcvid_t rcvid)
{
    struct conn *c = l->backlog[0];
    memmove(&l->backlog[0], &l->backlog[1], sizeof(l->backlog[0]) * (size_t)(l->nbacklog - 1));
    l->nbacklog--;
    c->listener = NULL;
    c->deadline = now_ns() + ADOPT_TIMEOUT; /* must be adopted soon */

    struct {
        struct _io_devctl_reply       o;
        struct vsock_accept_res r;
    } rep;
    memset(&rep, 0, sizeof(rep));
    rep.o.nbytes    = sizeof(rep.r);
    rep.r.token     = c->token;
    rep.r.peer.cid  = (uint32_t)c->rcid;
    rep.r.peer.port = c->rport;
    MsgReply(rcvid, EOK, &rep, sizeof(rep));
}

static void handle_request(const struct vsock_hdr *h)
{
    struct conn *l = find_listener(h->dst_port);
    if (l == NULL || l->nbacklog >= l->maxbacklog) {
        send_ctl(NULL, h->src_cid, h->dst_port, h->src_port, VIRTIO_VSOCK_OP_RST, 0);
        return;
    }
    struct conn *c = conn_new();
    if (c == NULL) {
        send_ctl(NULL, h->src_cid, h->dst_port, h->src_port, VIRTIO_VSOCK_OP_RST, 0);
        return;
    }
    c->state          = ST_CONNECTED;
    c->lport          = h->dst_port;
    c->rport          = h->src_port;
    c->rcid           = h->src_cid;
    c->peer_buf_alloc = h->buf_alloc;
    c->peer_fwd_cnt   = h->fwd_cnt;
    c->listener       = l;
    c->token          = g_next_token++;
    l->backlog[l->nbacklog++] = c;
    conn_send(c, VIRTIO_VSOCK_OP_RESPONSE, 0);
    LOG_INFO("accepted request from %llu:%u on port %u",
             (unsigned long long)c->rcid, c->rport, c->lport);

    if (l->ac_rcvid != 0) {
        rcvid_t r = l->ac_rcvid;
        l->ac_rcvid = 0;
        reply_accept(l, r);
    }
    notify_clients(l);
}

static void handle_pkt(const struct vsock_hdr *h, const uint8_t *payload)
{
    if (h->type != VIRTIO_VSOCK_TYPE_STREAM || h->dst_cid != g_cid) {
        return;
    }
    struct conn *c = find_conn(h);
    if (c == NULL) {
        if (h->op == VIRTIO_VSOCK_OP_REQUEST) {
            handle_request(h);
        } else if (h->op != VIRTIO_VSOCK_OP_RST) {
            send_ctl(NULL, h->src_cid, h->dst_port, h->src_port, VIRTIO_VSOCK_OP_RST, 0);
        }
        return;
    }

    c->peer_buf_alloc = h->buf_alloc;
    c->peer_fwd_cnt   = h->fwd_cnt;

    switch (h->op) {
    case VIRTIO_VSOCK_OP_RESPONSE:
        if (c->state == ST_CONNECTING) {
            c->state = ST_CONNECTED;
            if (c->cn_rcvid != 0) {
                struct {
                    struct _io_devctl_reply o;
                    struct vsock_addr a;
                } rep;
                memset(&rep, 0, sizeof(rep));
                rep.o.nbytes = sizeof(rep.a);
                rep.a.cid  = (uint32_t)g_cid;
                rep.a.port = c->lport;
                MsgReply(c->cn_rcvid, EOK, &rep, sizeof(rep));
                c->cn_rcvid = 0;
            }
        }
        break;

    case VIRTIO_VSOCK_OP_RW: {
        uint32_t len = h->len;
        uint32_t space = c->rcap - c->rlen;
        if (len > space) {
            LOG_ERR("peer ignored credit (%u > %u), dropping", len, space);
            len = space;
        }
        uint32_t tail = (c->rhead + c->rlen) % c->rcap;
        uint32_t first = c->rcap - tail;
        if (first > len) first = len;
        memcpy(c->rbuf + tail, payload, first);
        memcpy(c->rbuf, payload + first, len - first);
        c->rlen += len;
        c->rx_total += len;
        break;
    }

    case VIRTIO_VSOCK_OP_CREDIT_REQUEST:
        conn_send(c, VIRTIO_VSOCK_OP_CREDIT_UPDATE, 0);
        break;

    case VIRTIO_VSOCK_OP_CREDIT_UPDATE:
        break; /* credit fields already taken above */

    case VIRTIO_VSOCK_OP_SHUTDOWN:
        c->peer_shut |= h->flags & 3u;
        if (c->closing || c->peer_shut == 3u) {
            /* both directions are done: answer with RST, like Linux does */
            conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
            c->reset = 1;
        }
        break;

    case VIRTIO_VSOCK_OP_RST:
        if (c->state == ST_CONNECTING) {
            if (c->cn_rcvid != 0) {
                MsgError(c->cn_rcvid, ECONNREFUSED);
                c->cn_rcvid = 0;
            }
            c->state = ST_FREE;
            return;
        }
        c->reset = 1;
        break;

    default:
        break;
    }

    if (c->closing && c->reset) {
        conn_free(c);
        return;
    }
    wake_all(c);
}

static void rx_process(void)
{
    uint16_t id;
    uint32_t len;
    int got = 0;
    while (vq_pop_used(&g_rxq, &id, &len)) {
        if (len >= sizeof(struct vsock_hdr)) {
            const uint8_t *buf = vq_buf(&g_rxq, id);
            struct vsock_hdr h;
            memcpy(&h, buf, sizeof(h));
            if (h.len <= len - sizeof(h)) {
                handle_pkt(&h, buf + sizeof(h));
            }
        }
        vq_submit(&g_rxq, id, VSOCK_PKT_SIZE, 1);
        got = 1;
    }
    if (got) {
        vq_kick(&g_rxq);
    }
}

static void reset_all(void)
{
    /* the device lost every connection (for example after live migration) */
    for (struct conn *c = g_conns; c; c = c->next) {
        if (c->state == ST_CONNECTED || c->state == ST_CONNECTING) {
            c->reset = 1;
            if (c->state == ST_CONNECTING && c->cn_rcvid) {
                MsgError(c->cn_rcvid, ECONNRESET);
                c->cn_rcvid = 0;
                c->state = ST_FREE;
            }
            wake_all(c);
        }
    }
}

static void read_cid(void)
{
    uint32_t lo = *(volatile uint32_t *)(g_dev.devcfg + 0);
    uint32_t hi = *(volatile uint32_t *)(g_dev.devcfg + 4);
    g_cid = ((uint64_t)hi << 32) | lo;
}

static void ev_process(void)
{
    uint16_t id;
    uint32_t len;
    int got = 0;
    while (vq_pop_used(&g_evq, &id, &len)) {
        uint32_t ev = *(uint32_t *)vq_buf(&g_evq, id);
        if (ev == VIRTIO_VSOCK_EVENT_TRANSPORT_RESET) {
            LOG_INFO("transport reset event");
            read_cid();
            reset_all();
        }
        vq_submit(&g_evq, id, 8, 1);
        got = 1;
    }
    if (got) {
        vq_kick(&g_evq);
    }
}

static void service_device(void)
{
    rx_process();
    tx_reclaim();
    ev_process();
    /* tx descriptors may have come back: let blocked writers continue */
    for (struct conn *c = g_conns; c; c = c->next) {
        if (c->wr_rcvid != 0) {
            try_write(c);
        }
    }
}

/* ------------------------------------------------------------------ */
/* pulses                                                              */

static int on_irq(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    virtio_isr_ack(&g_dev);
    service_device();
    if (g_iid >= 0) {
        InterruptUnmask(g_dev.irq, g_iid);
    }
    return 0;
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    if (g_poll_mode) {
        service_device();
    }
    uint64_t t = now_ns();
    struct conn *c = g_conns;
    while (c != NULL) {
        struct conn *next = c->next;
        if (c->state == ST_CONNECTING && c->deadline && t > c->deadline) {
            if (c->cn_rcvid) {
                MsgError(c->cn_rcvid, ETIMEDOUT);
                c->cn_rcvid = 0;
            }
            conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
            c->state = ST_FREE;
            c->deadline = 0;
        } else if (c->closing && t > c->deadline) {
            conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
            conn_free(c);
        } else if (c->ocb == NULL && !c->closing && c->listener == NULL &&
                   c->deadline && t > c->deadline) {
            /* accepted but never adopted */
            conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
            conn_free(c);
        }
        c = next;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* resource manager                                                    */

static struct vs_ocb *vs_ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    (void)ctp; (void)attr;
    struct vs_ocb *o = calloc(1, sizeof(*o));
    if (o == NULL) {
        return NULL;
    }
    o->c = conn_new();
    if (o->c == NULL) {
        free(o);
        return NULL;
    }
    o->c->ocb = o;
    return o;
}

static void release_conn(struct conn *c)
{
    switch (c->state) {
    case ST_LISTEN:
        for (int i = 0; i < c->nbacklog; i++) {
            conn_send(c->backlog[i], VIRTIO_VSOCK_OP_RST, 0);
            conn_free(c->backlog[i]);
        }
        conn_free(c);
        break;
    case ST_CONNECTING:
        conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
        conn_free(c);
        break;
    case ST_CONNECTED:
        if (c->reset) {
            conn_free(c);
        } else {
            c->ocb = NULL;
            c->closing = 1;
            c->deadline = now_ns() + CLOSE_TIMEOUT;
            conn_send(c, VIRTIO_VSOCK_OP_SHUTDOWN,
                      VIRTIO_VSOCK_SHUTDOWN_RCV | VIRTIO_VSOCK_SHUTDOWN_SEND);
        }
        break;
    default:
        conn_free(c);
        break;
    }
}

static void vs_ocb_free(struct vs_ocb *o)
{
    if (o->c != NULL) {
        release_conn(o->c);
    }
    free(o);
}

static int vs_close_ocb(resmgr_context_t *ctp, void *reserved, struct vs_ocb *o)
{
    if (o->c != NULL) {
        iofunc_notify_remove(ctp, o->c->notify);
    }
    return iofunc_close_ocb_default(ctp, reserved, &o->hdr);
}

static int vs_read(resmgr_context_t *ctp, io_read_t *msg, struct vs_ocb *o)
{
    int st = iofunc_read_verify(ctp, msg, &o->hdr, NULL);
    if (st != EOK) {
        return st;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    struct conn *c = o->c;
    if (c->state != ST_CONNECTED) {
        return ENOTCONN;
    }
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes == 0 || c->rlen > 0 || is_eof(c) || (c->local_shut & 1u)) {
        reply_read(c, ctp->rcvid, (c->local_shut & 1u) && c->rlen == 0 ? 0 : nbytes);
        return _RESMGR_NOREPLY;
    }
    if (o->hdr.ioflag & O_NONBLOCK) {
        return EAGAIN;
    }
    if (c->rd_rcvid != 0) {
        return EBUSY;
    }
    c->rd_rcvid  = ctp->rcvid;
    c->rd_nbytes = nbytes;
    return _RESMGR_NOREPLY;
}

static int vs_write(resmgr_context_t *ctp, io_write_t *msg, struct vs_ocb *o)
{
    int st = iofunc_write_verify(ctp, msg, &o->hdr, NULL);
    if (st != EOK) {
        return st;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    struct conn *c = o->c;
    if (c->state != ST_CONNECTED) {
        return ENOTCONN;
    }
    if (c->reset || (c->peer_shut & VIRTIO_VSOCK_SHUTDOWN_RCV) || (c->local_shut & 2u)) {
        return EPIPE;
    }
    if (c->wr_rcvid != 0) {
        return EBUSY;
    }
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes == 0) {
        MsgReply(ctp->rcvid, 0, NULL, 0);
        return _RESMGR_NOREPLY;
    }
    c->wr_rcvid = ctp->rcvid;
    c->wr_total = nbytes;
    c->wr_done  = 0;
    try_write(c);

    if (c->wr_rcvid != 0 && (o->hdr.ioflag & O_NONBLOCK)) {
        if (c->wr_done > 0) {
            MsgReply(c->wr_rcvid, (long)c->wr_done, NULL, 0);
        } else {
            MsgError(c->wr_rcvid, EAGAIN);
        }
        c->wr_rcvid = 0;
    }
    return _RESMGR_NOREPLY;
}

static int vs_notify(resmgr_context_t *ctp, io_notify_t *msg, struct vs_ocb *o)
{
    int trig = 0;
    if (readable(o->c)) trig |= _NOTIFY_COND_INPUT;
    if (writable(o->c)) trig |= _NOTIFY_COND_OUTPUT;
    return iofunc_notify(ctp, msg, o->c->notify, trig, NULL, NULL);
}

static int vs_unblock(resmgr_context_t *ctp, io_pulse_t *msg, struct vs_ocb *o)
{
    (void)msg;
    struct conn *c = o->c;
    rcvid_t r = ctp->rcvid;
    if (c == NULL) {
        return _RESMGR_NOREPLY;
    }
    if (c->rd_rcvid == r) {
        c->rd_rcvid = 0;
        MsgError(r, EINTR);
    } else if (c->wr_rcvid == r) {
        if (c->wr_done > 0) {
            MsgReply(r, (long)c->wr_done, NULL, 0);
        } else {
            MsgError(r, EINTR);
        }
        c->wr_rcvid = 0;
    } else if (c->cn_rcvid == r) {
        c->cn_rcvid = 0;
        conn_send(c, VIRTIO_VSOCK_OP_RST, 0);
        c->state = ST_FREE;
        MsgError(r, EINTR);
    } else if (c->ac_rcvid == r) {
        c->ac_rcvid = 0;
        MsgError(r, EINTR);
    }
    return _RESMGR_NOREPLY;
}

static int port_in_use(uint32_t port)
{
    for (struct conn *c = g_conns; c; c = c->next) {
        if (c->state != ST_FREE && c->lport == port) {
            return 1;
        }
    }
    return 0;
}

static uint32_t ephemeral_port(void)
{
    for (int tries = 0; tries < 16384; tries++) {
        uint32_t p = g_next_port++;
        if (g_next_port > 65535) {
            g_next_port = 49152;
        }
        if (!port_in_use(p)) {
            return p;
        }
    }
    return 0;
}

static int devctl_out(resmgr_context_t *ctp, io_devctl_t *msg, const void *data, size_t n)
{
    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = (uint32_t)n;
    if (n) {
        memcpy(_DEVCTL_DATA(msg->o), data, n);
    }
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + n);
}

static int vs_devctl(resmgr_context_t *ctp, io_devctl_t *msg, struct vs_ocb *o)
{
    int st = iofunc_devctl_default(ctp, msg, &o->hdr);
    if (st != _RESMGR_DEFAULT) {
        return st;
    }
    struct conn *c = o->c;
    void *data = _DEVCTL_DATA(msg->i);

    switch (msg->i.dcmd) {
    case DCMD_VSOCK_CONNECT: {
        struct vsock_addr a;
        memcpy(&a, data, sizeof(a));
        if (c->state != ST_FREE) {
            return c->state == ST_CONNECTED ? EISCONN : EINVAL;
        }
        uint32_t lp = ephemeral_port();
        if (lp == 0) {
            return EADDRINUSE;
        }
        c->lport    = lp;
        c->rport    = a.port;
        c->rcid     = a.cid;
        c->state    = ST_CONNECTING;
        c->reset    = 0;
        c->deadline = now_ns() + CONNECT_TIMEOUT;
        c->cn_rcvid = ctp->rcvid;
        conn_send(c, VIRTIO_VSOCK_OP_REQUEST, 0);
        return _RESMGR_NOREPLY;
    }

    case DCMD_VSOCK_LISTEN: {
        struct vsock_listen_req req;
        memcpy(&req, data, sizeof(req));
        if (c->state != ST_FREE) {
            return EINVAL;
        }
        if (req.port == VMADDR_PORT_ANY) {
            req.port = ephemeral_port();
        }
        if (port_in_use(req.port)) {
            return EADDRINUSE;
        }
        c->lport = req.port;
        c->maxbacklog = (req.backlog == 0 || req.backlog > MAX_BACKLOG) ? MAX_BACKLOG : (int)req.backlog;
        c->state = ST_LISTEN;
        LOG_INFO("listening on port %u", c->lport);
        return devctl_out(ctp, msg, NULL, 0);
    }

    case DCMD_VSOCK_ACCEPT:
        if (c->state != ST_LISTEN) {
            return EINVAL;
        }
        if (c->nbacklog > 0) {
            reply_accept(c, ctp->rcvid);
            return _RESMGR_NOREPLY;
        }
        if (o->hdr.ioflag & O_NONBLOCK) {
            return EAGAIN;
        }
        if (c->ac_rcvid != 0) {
            return EBUSY;
        }
        c->ac_rcvid = ctp->rcvid;
        return _RESMGR_NOREPLY;

    case DCMD_VSOCK_ADOPT: {
        uint32_t token;
        memcpy(&token, data, sizeof(token));
        if (c->state != ST_FREE) {
            return EINVAL;
        }
        for (struct conn *p = g_conns; p; p = p->next) {
            if (p->token == token && p->ocb == NULL && p->listener == NULL && !p->closing) {
                /* swap: the fresh conn of this ocb goes away, the accepted one takes its place */
                conn_free(c);
                o->c = p;
                p->ocb = o;
                p->deadline = 0;
                return devctl_out(ctp, msg, NULL, 0);
            }
        }
        return ENOENT;
    }

    case DCMD_VSOCK_INFO: {
        struct vsock_info info;
        memset(&info, 0, sizeof(info));
        info.local_cid  = (uint32_t)g_cid;
        info.state      = (uint32_t)c->state;
        info.local.cid  = (uint32_t)g_cid;
        info.local.port = c->lport;
        info.peer.cid   = (uint32_t)c->rcid;
        info.peer.port  = c->rport;
        info.rx_bytes   = c->rx_total;
        info.tx_bytes   = c->tx_total;
        return devctl_out(ctp, msg, &info, sizeof(info));
    }

    case DCMD_VSOCK_SHUTDOWN: {
        uint32_t how;
        memcpy(&how, data, sizeof(how));
        if (c->state != ST_CONNECTED) {
            return ENOTCONN;
        }
        uint32_t flags = 0;
        if (how & 1u) flags |= VIRTIO_VSOCK_SHUTDOWN_RCV;
        if (how & 2u) flags |= VIRTIO_VSOCK_SHUTDOWN_SEND;
        c->local_shut |= how & 3u;
        conn_send(c, VIRTIO_VSOCK_OP_SHUTDOWN, flags);
        wake_reader(c);
        return devctl_out(ctp, msg, NULL, 0);
    }

    default:
        return ENOTTY;
    }
}

/* ------------------------------------------------------------------ */

static int device_init(void)
{
    int rc = virtio_pci_open(&g_dev, VIRTIO_VENDOR, VIRTIO_ID_VSOCK_PCI, 0);
    if (rc != EOK) {
        return rc;
    }
    rc = virtio_negotiate(&g_dev, 1ULL << VIRTIO_F_VERSION_1);
    if (rc != EOK) {
        return rc;
    }
    if ((rc = virtio_vq_setup(&g_dev, &g_rxq, VSOCK_RXQ, QUEUE_MAX, VSOCK_PKT_SIZE)) != EOK ||
        (rc = virtio_vq_setup(&g_dev, &g_txq, VSOCK_TXQ, QUEUE_MAX, VSOCK_PKT_SIZE)) != EOK ||
        (rc = virtio_vq_setup(&g_dev, &g_evq, VSOCK_EVQ, 8, 8)) != EOK) {
        LOG_ERR("virtqueue setup failed: %s", strerror(rc));
        return rc;
    }
    virtio_driver_ok(&g_dev);
    read_cid();

    /* give the device every rx and event buffer */
    for (uint16_t i = 0; i < g_rxq.size; i++) {
        int id = vq_get_desc(&g_rxq);
        vq_submit(&g_rxq, (uint16_t)id, VSOCK_PKT_SIZE, 1);
    }
    vq_kick(&g_rxq);
    for (uint16_t i = 0; i < g_evq.size; i++) {
        int id = vq_get_desc(&g_evq);
        vq_submit(&g_evq, (uint16_t)id, 8, 1);
    }
    vq_kick(&g_evq);
    return EOK;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: vsockd [-v] [-p] [-d]\n"
            "  -v  more log output (repeat for debug)\n"
            "  -p  poll the device every millisecond instead of using its interrupt\n"
            "  -d  run in the background\n");
}

int main(int argc, char **argv)
{
    int daemonize = 0;
    int opt;
    while ((opt = getopt(argc, argv, "vpdh")) != -1) {
        switch (opt) {
        case 'v': g_verbose++; break;
        case 'p': g_poll_mode = 1; break;
        case 'd': daemonize = 1; break;
        default:  usage(); return 1;
        }
    }

    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        LOG_ERR("ThreadCtl(_NTO_TCTL_IO): %s (run as root)", strerror(errno));
        return 1;
    }

    int rc = device_init();
    if (rc != EOK) {
        LOG_ERR("device init failed: %s", strerror(rc));
        return 1;
    }

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        LOG_ERR("dispatch_create: %s", strerror(errno));
        return 1;
    }

    static resmgr_connect_funcs_t cfuncs;
    static resmgr_io_funcs_t      iofuncs;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &iofuncs);
    iofuncs.read      = vs_read;
    iofuncs.write     = vs_write;
    iofuncs.devctl    = vs_devctl;
    iofuncs.notify    = vs_notify;
    iofuncs.unblock   = vs_unblock;
    iofuncs.close_ocb = vs_close_ocb;

    static iofunc_funcs_t  ocb_funcs = { .nfuncs = _IOFUNC_NFUNCS, .ocb_calloc = vs_ocb_calloc, .ocb_free = vs_ocb_free };
    static iofunc_mount_t  mount;
    memset(&mount, 0, sizeof(mount));
    mount.funcs = &ocb_funcs;

    iofunc_attr_init(&g_attr, S_IFCHR | 0666, NULL, NULL);
    g_attr.mount = &mount;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max   = 4;
    rattr.msg_max_size = 2048;

    if (resmgr_attach(dpp, &rattr, VSOCK_PATH, _FTYPE_ANY, 0,
                      &cfuncs, &iofuncs, &g_attr) == -1) {
        LOG_ERR("resmgr_attach %s: %s", VSOCK_PATH, strerror(errno));
        return 1;
    }

    if (pulse_attach(dpp, 0, PULSE_IRQ, on_irq, NULL) == -1 ||
        pulse_attach(dpp, 0, PULSE_TICK, on_tick, NULL) == -1) {
        LOG_ERR("pulse_attach: %s", strerror(errno));
        return 1;
    }
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (coid == -1) {
        LOG_ERR("message_connect: %s", strerror(errno));
        return 1;
    }

    /* interrupt -> pulse on our own channel */
    if (!g_poll_mode && g_dev.irq >= 0) {
        struct sigevent ev;
        SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_IRQ, 0);
        g_iid = InterruptAttachEvent(g_dev.irq, &ev, _NTO_INTR_FLAGS_TRK_MSK);
        if (g_iid == -1) {
            LOG_ERR("InterruptAttachEvent(irq %d): %s - falling back to polling",
                    g_dev.irq, strerror(errno));
            g_poll_mode = 1;
        }
    } else {
        g_poll_mode = 1;
    }

    /* housekeeping timer: timeouts, and the device itself in poll mode */
    struct sigevent tev;
    SIGEV_PULSE_INIT(&tev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &tev, &tid) == -1) {
        LOG_ERR("timer_create: %s", strerror(errno));
        return 1;
    }
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    long period_ns = g_poll_mode ? 1000000L : 100000000L;
    its.it_value.tv_nsec    = period_ns;
    its.it_interval.tv_nsec = period_ns;
    timer_settime(tid, 0, &its, NULL);

    fprintf(stderr, "vsockd: %s ready, guest CID %llu, %s\n", VSOCK_PATH,
            (unsigned long long)g_cid, g_poll_mode ? "polling" : "interrupt driven");

    if (daemonize) {
        procmgr_daemon(EXIT_SUCCESS, PROCMGR_DAEMON_NOCLOSE | PROCMGR_DAEMON_NODEVNULL);
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        dispatch_context_t *n = dispatch_block(ctp);
        if (n == NULL) {
            if (errno == EINTR) {
                continue;
            }
            LOG_ERR("dispatch_block: %s", strerror(errno));
            return 1;
        }
        ctp = n;
        dispatch_handler(ctp);
    }
}
