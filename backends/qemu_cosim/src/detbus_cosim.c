/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Lockstep deterministic Co-Sim engine for QEMU / Renode / external emulators.
 */

#define _POSIX_C_SOURCE 200809L

#include "detbus_cosim.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define DETBUS_COSIM_FLAG_REPLY 1U
#define DETBUS_COSIM_FLAG_HAS_FD 2U

/* ---------- Little-endian wire serialization ---------- */

static void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static uint16_t get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const uint8_t *p) {
    return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static void encode_hdr(const detbus_cosim_hdr_t *h, uint8_t out[DETBUS_COSIM_HDR_BYTES]) {
    put_u32_le(out + 0,  h->magic);
    put_u16_le(out + 4,  h->version);
    put_u16_le(out + 6,  h->op);
    put_u32_le(out + 8,  h->flags);
    put_u32_le(out + 12, h->agent_id);
    put_u64_le(out + 16, h->seq);
    put_u64_le(out + 24, h->time_ns);
    put_u64_le(out + 32, h->aux_ns);
    put_u64_le(out + 40, h->addr);
    put_u64_le(out + 48, h->value);
    put_u32_le(out + 56, h->payload_len);
    put_u32_le(out + 60, (uint32_t)h->status);
    put_u32_le(out + 64, h->irq_count);
    put_u32_le(out + 68, h->reserved);
}

static void decode_hdr(const uint8_t in[DETBUS_COSIM_HDR_BYTES], detbus_cosim_hdr_t *h) {
    h->magic       = get_u32_le(in + 0);
    h->version     = get_u16_le(in + 4);
    h->op          = get_u16_le(in + 6);
    h->flags       = get_u32_le(in + 8);
    h->agent_id    = get_u32_le(in + 12);
    h->seq         = get_u64_le(in + 16);
    h->time_ns     = get_u64_le(in + 24);
    h->aux_ns      = get_u64_le(in + 32);
    h->addr        = get_u64_le(in + 40);
    h->value       = get_u64_le(in + 48);
    h->payload_len = get_u32_le(in + 56);
    h->status      = (int32_t)get_u32_le(in + 60);
    h->irq_count   = get_u32_le(in + 64);
    h->reserved    = get_u32_le(in + 68);
}

static int write_full(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return DETBUS_ERR_IO;
        }
        if (n == 0) {
            return DETBUS_ERR_IO;
        }
        off += (size_t)n;
    }
    return DETBUS_OK;
}

static int read_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0U;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return DETBUS_ERR_IO;
        }
        if (n == 0) {
            return DETBUS_ERR_IO;
        }
        off += (size_t)n;
    }
    return DETBUS_OK;
}

static int send_fd_over_unix(int sock_fd, int pass_fd) {
    char dummy = 'F';
    struct iovec iov;
    iov.iov_base = &dummy;
    iov.iov_len = 1U;

    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } ctrl;
    memset(&ctrl, 0, sizeof(ctrl));

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1U;
    msg.msg_control = ctrl.buf;
    msg.msg_controllen = sizeof(ctrl.buf);

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &pass_fd, sizeof(int));

    for (;;) {
        ssize_t n = sendmsg(sock_fd, &msg, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return DETBUS_ERR_IO;
        }
        return (n == 1) ? DETBUS_OK : DETBUS_ERR_IO;
    }
}

static int recv_fd_over_unix(int sock_fd, int *out_fd) {
    char dummy = 0;
    struct iovec iov;
    iov.iov_base = &dummy;
    iov.iov_len = 1U;

    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } ctrl;
    memset(&ctrl, 0, sizeof(ctrl));

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1U;
    msg.msg_control = ctrl.buf;
    msg.msg_controllen = sizeof(ctrl.buf);

    for (;;) {
        ssize_t n = recvmsg(sock_fd, &msg, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return DETBUS_ERR_IO;
        }
        if (n != 1) {
            return DETBUS_ERR_IO;
        }
        break;
    }

    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    if (!cmsg || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS ||
        cmsg->cmsg_len < CMSG_LEN(sizeof(int))) {
        return DETBUS_ERR_IO;
    }
    int fd = -1;
    memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
    if (fd < 0) {
        return DETBUS_ERR_IO;
    }
    *out_fd = fd;
    return DETBUS_OK;
}

/* ---------- Zero-Copy mmap Shared-Memory Arena ---------- */

int detbus_cosim_shm_create(detbus_cosim_shm_t *shm, uint64_t base_addr, size_t size) {
    if (!shm || size == 0U) {
        return DETBUS_ERR_INVALID_ARG;
    }
    memset(shm, 0, sizeof(*shm));
    shm->fd = -1;

    char tmpl[] = "/tmp/detbus_cosim_shm_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) {
        return DETBUS_ERR_IO;
    }
    (void)unlink(tmpl);

    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return DETBUS_ERR_IO;
    }
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        return DETBUS_ERR_NO_MEM;
    }
    memset(ptr, 0, size);
    shm->fd = fd;
    shm->ptr = ptr;
    shm->size = size;
    shm->base_addr = base_addr;
    shm->owns_fd = true;
    return DETBUS_OK;
}

int detbus_cosim_shm_create_file(detbus_cosim_shm_t *shm, const char *path,
                                 uint64_t base_addr, size_t size) {
    if (!shm || !path || !path[0] || size == 0U || strlen(path) >= sizeof(shm->backing_path)) {
        return DETBUS_ERR_INVALID_ARG;
    }
    memset(shm, 0, sizeof(*shm));
    shm->fd = -1;

    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return DETBUS_ERR_IO;
    }
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        (void)unlink(path);
        return DETBUS_ERR_IO;
    }
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        (void)unlink(path);
        return DETBUS_ERR_NO_MEM;
    }
    memset(ptr, 0, size);
    shm->fd = fd;
    shm->ptr = ptr;
    shm->size = size;
    shm->base_addr = base_addr;
    shm->owns_fd = true;
    snprintf(shm->backing_path, sizeof(shm->backing_path), "%s", path);
    return DETBUS_OK;
}

void detbus_cosim_shm_close(detbus_cosim_shm_t *shm) {
    if (!shm) {
        return;
    }
    if (shm->ptr && shm->ptr != MAP_FAILED && shm->size > 0U) {
        (void)munmap(shm->ptr, shm->size);
    }
    if (shm->owns_fd && shm->fd >= 0) {
        close(shm->fd);
    }
    if (shm->backing_path[0] != '\0') {
        (void)unlink(shm->backing_path);
    }
    memset(shm, 0, sizeof(*shm));
    shm->fd = -1;
}

/* ---------- Server Implementation ---------- */

static void cosim_server_irq_sink(detbus_sim_t *sim, uint32_t vector, void *ctx) {
    (void)sim;
    detbus_cosim_server_t *srv = (detbus_cosim_server_t *)ctx;
    if (!srv) {
        return;
    }
    if (srv->pending_irq_count < DETBUS_COSIM_MAX_IRQS) {
        srv->pending_irqs[srv->pending_irq_count++] = vector;
    }
}

int detbus_cosim_server_init(detbus_cosim_server_t *srv, detbus_sim_t *sim,
                             int conn_fd, bool owns_fd) {
    if (!srv || !sim || conn_fd < 0) {
        return DETBUS_ERR_INVALID_ARG;
    }
    memset(srv, 0, sizeof(*srv));
    srv->sim = sim;
    srv->fd = conn_fd;
    srv->owns_fd = owns_fd;
    detbus_virq_set_external_sink(detbus_sim_virq(sim), cosim_server_irq_sink, srv);
    return DETBUS_OK;
}

int detbus_cosim_server_attach_shm(detbus_cosim_server_t *srv, detbus_cosim_shm_t *shm) {
    if (!srv || !shm || shm->fd < 0 || !shm->ptr || shm->size == 0U) {
        return DETBUS_ERR_INVALID_ARG;
    }
    srv->shm = shm;
    return DETBUS_OK;
}

int detbus_cosim_server_listen_unix(detbus_cosim_server_t *srv, detbus_sim_t *sim,
                                    const char *sock_path) {
    if (!srv || !sim || !sock_path || sock_path[0] == '\0') {
        return DETBUS_ERR_INVALID_ARG;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        return DETBUS_ERR_INVALID_ARG;
    }

    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) {
        return DETBUS_ERR_IO;
    }
    (void)unlink(sock_path);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1U);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(lfd, 1) < 0) {
        close(lfd);
        return DETBUS_ERR_IO;
    }

    int cfd = accept(lfd, NULL, NULL);
    close(lfd);
    (void)unlink(sock_path);
    if (cfd < 0) {
        return DETBUS_ERR_IO;
    }
    return detbus_cosim_server_init(srv, sim, cfd, true);
}

void detbus_cosim_server_close(detbus_cosim_server_t *srv) {
    if (!srv) {
        return;
    }
    if (srv->owns_fd && srv->fd >= 0) {
        close(srv->fd);
    }
    srv->fd = -1;
    srv->owns_fd = false;
}

static int send_server_reply(detbus_cosim_server_t *srv, const detbus_cosim_hdr_t *req,
                             uint64_t addr, uint64_t value,
                             const void *payload, uint32_t payload_len, int pass_fd) {
    detbus_cosim_hdr_t rep;
    memset(&rep, 0, sizeof(rep));
    rep.magic       = DETBUS_COSIM_MAGIC;
    rep.version     = DETBUS_COSIM_VERSION;
    rep.op          = req->op;
    rep.flags       = DETBUS_COSIM_FLAG_REPLY | ((pass_fd >= 0) ? DETBUS_COSIM_FLAG_HAS_FD : 0U);
    rep.agent_id    = req->agent_id;
    rep.seq         = req->seq;
    rep.time_ns     = detbus_sim_now_ns(srv->sim);
    rep.aux_ns      = detbus_sim_next_event_ns(srv->sim);
    rep.addr        = addr;
    rep.value       = value;
    rep.payload_len = payload_len;
    rep.status      = (int32_t)(detbus_sim_is_failed(srv->sim)
                                    ? detbus_sim_result(srv->sim).status
                                    : DETBUS_OK);
    rep.irq_count   = (uint32_t)srv->pending_irq_count;

    uint8_t wire[DETBUS_COSIM_HDR_BYTES];
    encode_hdr(&rep, wire);
    int rc = write_full(srv->fd, wire, sizeof(wire));
    if (rc != DETBUS_OK) {
        return rc;
    }
    if (payload_len > 0U && payload) {
        rc = write_full(srv->fd, payload, payload_len);
        if (rc != DETBUS_OK) {
            return rc;
        }
    }
    if (srv->pending_irq_count > 0U) {
        uint8_t irq_wire[DETBUS_COSIM_MAX_IRQS * 4U];
        for (size_t i = 0; i < srv->pending_irq_count; ++i) {
            put_u32_le(irq_wire + i * 4U, srv->pending_irqs[i]);
        }
        rc = write_full(srv->fd, irq_wire, srv->pending_irq_count * 4U);
        srv->pending_irq_count = 0U;
        if (rc != DETBUS_OK) {
            return rc;
        }
    }
    if (pass_fd >= 0) {
        rc = send_fd_over_unix(srv->fd, pass_fd);
        if (rc != DETBUS_OK) {
            return rc;
        }
    }
    return DETBUS_OK;
}

detbus_run_result_t detbus_cosim_server_run(detbus_cosim_server_t *srv) {
    if (!srv || !srv->sim || srv->fd < 0) {
        return detbus_sim_result(NULL);
    }

    uint8_t *io_buf = (uint8_t *)malloc(DETBUS_COSIM_MAX_PAYLOAD);
    if (!io_buf) {
        detbus_sim_fail(srv->sim, DETBUS_ERR_NO_MEM, "cosim server OOM");
        return detbus_sim_result(srv->sim);
    }

    detbus_vbus_t *bus = detbus_sim_vbus(srv->sim);
    detbus_virq_t *virq = detbus_sim_virq(srv->sim);

    for (;;) {
        uint8_t hdr_wire[DETBUS_COSIM_HDR_BYTES];
        if (read_full(srv->fd, hdr_wire, sizeof(hdr_wire)) != DETBUS_OK) {
            break;
        }

        detbus_cosim_hdr_t req;
        decode_hdr(hdr_wire, &req);
        if (req.magic != DETBUS_COSIM_MAGIC || req.version != DETBUS_COSIM_VERSION ||
            req.payload_len > DETBUS_COSIM_MAX_PAYLOAD) {
            detbus_sim_fail(srv->sim, DETBUS_ERR_IO, "cosim protocol framing error");
            break;
        }
        if (req.payload_len > 0U) {
            if (read_full(srv->fd, io_buf, req.payload_len) != DETBUS_OK) {
                detbus_sim_fail(srv->sim, DETBUS_ERR_IO, "cosim truncated payload");
                break;
            }
        }

        srv->rpc_count++;
        detbus_sim_set_external_agent(srv->sim, (detbus_agent_id_t)req.agent_id);

        uint64_t reply_addr = req.addr;
        uint64_t reply_val = 0U;
        uint32_t reply_len = 0U;
        int      pass_fd = -1;
        bool stop = false;

        switch ((detbus_cosim_op_t)req.op) {
            case DETBUS_COSIM_OP_HELLO:
                reply_val = detbus_sim_seed(srv->sim);
                break;

            case DETBUS_COSIM_OP_STEP:
                (void)detbus_sim_step_to_ns(srv->sim, req.time_ns);
                break;

            case DETBUS_COSIM_OP_MMIO_READ: {
                uint32_t w = (uint32_t)req.value;
                if (w == 1U) {
                    reply_val = detbus_vbus_mmio_read8(bus, req.agent_id, req.addr);
                } else if (w == 2U) {
                    reply_val = detbus_vbus_mmio_read16(bus, req.agent_id, req.addr);
                } else if (w == 8U) {
                    reply_val = detbus_vbus_mmio_read64(bus, req.agent_id, req.addr);
                } else {
                    reply_val = detbus_vbus_mmio_read32(bus, req.agent_id, req.addr);
                }
                break;
            }

            case DETBUS_COSIM_OP_MMIO_WRITE: {
                uint32_t w = req.reserved;
                if (w == 1U) {
                    detbus_vbus_mmio_write8(bus, req.agent_id, req.addr, (uint8_t)req.value);
                } else if (w == 2U) {
                    detbus_vbus_mmio_write16(bus, req.agent_id, req.addr, (uint16_t)req.value);
                } else if (w == 8U) {
                    detbus_vbus_mmio_write64(bus, req.agent_id, req.addr, req.value);
                } else {
                    detbus_vbus_mmio_write32(bus, req.agent_id, req.addr, (uint32_t)req.value);
                }
                break;
            }

            case DETBUS_COSIM_OP_SHM_READ: {
                uint32_t len = (uint32_t)req.value;
                if (len > DETBUS_COSIM_MAX_PAYLOAD) {
                    detbus_sim_fail(srv->sim, DETBUS_ERR_BOUNDS, "cosim SHM read > max payload");
                } else {
                    detbus_vbus_shm_read(bus, req.agent_id, req.addr, io_buf, len);
                    reply_len = len;
                }
                break;
            }

            case DETBUS_COSIM_OP_SHM_WRITE:
                detbus_vbus_shm_write(bus, req.agent_id, req.addr, io_buf, req.payload_len);
                break;

            case DETBUS_COSIM_OP_BARRIER:
                if (req.value == DETBUS_COSIM_BARRIER_WMB) {
                    detbus_vbus_wmb(bus, req.agent_id);
                } else if (req.value == DETBUS_COSIM_BARRIER_RMB) {
                    detbus_vbus_rmb(bus, req.agent_id);
                } else {
                    detbus_vbus_mb(bus, req.agent_id);
                }
                break;

            case DETBUS_COSIM_OP_DMA_FLUSH:
                detbus_vbus_dma_flush(bus, req.agent_id, req.addr, (size_t)req.value);
                break;

            case DETBUS_COSIM_OP_DMA_INV:
                detbus_vbus_dma_inv(bus, req.agent_id, req.addr, (size_t)req.value);
                break;

            case DETBUS_COSIM_OP_IRQ_RAISE:
                detbus_virq_raise(virq, (uint32_t)req.value);
                break;

            case DETBUS_COSIM_OP_SHUTDOWN:
                (void)detbus_checker_verify_all(detbus_sim_checker(srv->sim));
                stop = true;
                break;

            case DETBUS_COSIM_OP_SHM_MAP:
                if (!srv->shm || srv->shm->fd < 0 || srv->shm->size == 0U) {
                    detbus_sim_fail(srv->sim, DETBUS_ERR_INVALID_ARG,
                                    "cosim OP_SHM_MAP requested but server has no attached mmap SHM");
                } else {
                    reply_addr = srv->shm->base_addr;
                    reply_val = (uint64_t)srv->shm->size;
                    pass_fd = srv->shm->fd;
                }
                break;

            default:
                detbus_sim_fail(srv->sim, DETBUS_ERR_INVALID_ARG,
                                "cosim unknown op %u", (unsigned)req.op);
                break;
        }

        if (send_server_reply(srv, &req, reply_addr, reply_val,
                              reply_len > 0U ? io_buf : NULL, reply_len, pass_fd) != DETBUS_OK) {
            break;
        }
        if (stop || detbus_sim_is_failed(srv->sim)) {
            break;
        }
    }

    free(io_buf);
    return detbus_sim_result(srv->sim);
}

/* ---------- Client Implementation ---------- */

int detbus_cosim_client_init(detbus_cosim_client_t *cli, int conn_fd, bool owns_fd) {
    if (!cli || conn_fd < 0) {
        return DETBUS_ERR_INVALID_ARG;
    }
    memset(cli, 0, sizeof(*cli));
    cli->fd = conn_fd;
    cli->owns_fd = owns_fd;
    cli->next_seq = 1U;
    cli->server_next_event_ns = UINT64_MAX;
    return DETBUS_OK;
}

int detbus_cosim_client_connect_unix(detbus_cosim_client_t *cli, const char *sock_path) {
    if (!cli || !sock_path || sock_path[0] == '\0') {
        return DETBUS_ERR_INVALID_ARG;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        return DETBUS_ERR_INVALID_ARG;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return DETBUS_ERR_IO;
    }
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1U);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return DETBUS_ERR_IO;
    }
    return detbus_cosim_client_init(cli, fd, true);
}

void detbus_cosim_client_set_irq_cb(detbus_cosim_client_t *cli,
                                    detbus_cosim_irq_cb cb, void *ctx) {
    if (!cli) {
        return;
    }
    cli->irq_cb = cb;
    cli->irq_ctx = ctx;
}

void detbus_cosim_client_close(detbus_cosim_client_t *cli) {
    if (!cli) {
        return;
    }
    if (cli->owns_fd && cli->fd >= 0) {
        close(cli->fd);
    }
    cli->fd = -1;
    cli->owns_fd = false;
}

static int client_rpc_ex(detbus_cosim_client_t *cli, detbus_cosim_hdr_t *req,
                         const void *tx_payload, detbus_cosim_hdr_t *rep,
                         void *rx_payload, size_t rx_cap, int *out_fd) {
    if (!cli || cli->fd < 0 || !req || !rep) {
        return DETBUS_ERR_INVALID_ARG;
    }
    if (out_fd) {
        *out_fd = -1;
    }
    req->magic = DETBUS_COSIM_MAGIC;
    req->version = DETBUS_COSIM_VERSION;
    req->flags = 0U;
    req->seq = cli->next_seq++;

    uint8_t wire[DETBUS_COSIM_HDR_BYTES];
    encode_hdr(req, wire);
    int rc = write_full(cli->fd, wire, sizeof(wire));
    if (rc != DETBUS_OK) {
        return rc;
    }
    if (req->payload_len > 0U && tx_payload) {
        rc = write_full(cli->fd, tx_payload, req->payload_len);
        if (rc != DETBUS_OK) {
            return rc;
        }
    }

    rc = read_full(cli->fd, wire, sizeof(wire));
    if (rc != DETBUS_OK) {
        return rc;
    }
    decode_hdr(wire, rep);
    if (rep->magic != DETBUS_COSIM_MAGIC || rep->version != DETBUS_COSIM_VERSION ||
        rep->seq != req->seq || (rep->flags & DETBUS_COSIM_FLAG_REPLY) == 0U) {
        return DETBUS_ERR_IO;
    }
    if (rep->payload_len > rx_cap || rep->irq_count > DETBUS_COSIM_MAX_IRQS) {
        return DETBUS_ERR_BOUNDS;
    }
    if (rep->payload_len > 0U) {
        rc = read_full(cli->fd, rx_payload, rep->payload_len);
        if (rc != DETBUS_OK) {
            return rc;
        }
    }

    cli->server_now_ns = rep->time_ns;
    cli->server_next_event_ns = rep->aux_ns;

    if (rep->irq_count > 0U) {
        uint8_t irq_wire[DETBUS_COSIM_MAX_IRQS * 4U];
        rc = read_full(cli->fd, irq_wire, rep->irq_count * 4U);
        if (rc != DETBUS_OK) {
            return rc;
        }
        if (cli->irq_cb) {
            for (uint32_t i = 0; i < rep->irq_count; ++i) {
                uint32_t vec = get_u32_le(irq_wire + i * 4U);
                cli->irq_cb(vec, rep->time_ns, cli->irq_ctx);
            }
        }
    }

    if ((rep->flags & DETBUS_COSIM_FLAG_HAS_FD) != 0U) {
        int rfd = -1;
        rc = recv_fd_over_unix(cli->fd, &rfd);
        if (rc != DETBUS_OK) {
            return rc;
        }
        if (out_fd) {
            *out_fd = rfd;
        } else {
            close(rfd);
        }
    }

    return (int)rep->status;
}

static int client_rpc(detbus_cosim_client_t *cli, detbus_cosim_hdr_t *req,
                      const void *tx_payload, detbus_cosim_hdr_t *rep,
                      void *rx_payload, size_t rx_cap) {
    return client_rpc_ex(cli, req, tx_payload, rep, rx_payload, rx_cap, NULL);
}

int detbus_cosim_client_hello(detbus_cosim_client_t *cli, uint64_t *out_seed) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_HELLO;
    int rc = client_rpc(cli, &req, NULL, &rep, NULL, 0U);
    if (rc == DETBUS_OK && out_seed) {
        *out_seed = rep.value;
    }
    return rc;
}

int detbus_cosim_client_step(detbus_cosim_client_t *cli, uint64_t target_ns,
                             uint64_t *out_next_event_ns) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_STEP;
    req.time_ns = target_ns;
    int rc = client_rpc(cli, &req, NULL, &rep, NULL, 0U);
    if (out_next_event_ns) {
        *out_next_event_ns = rep.aux_ns;
    }
    return rc;
}

int detbus_cosim_client_mmio_read(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, uint32_t width_bytes, uint64_t *out_val) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_MMIO_READ;
    req.agent_id = agent;
    req.addr = addr;
    req.value = width_bytes;
    int rc = client_rpc(cli, &req, NULL, &rep, NULL, 0U);
    if (rc == DETBUS_OK && out_val) {
        *out_val = rep.value;
    }
    return rc;
}

int detbus_cosim_client_mmio_write(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                   uint64_t addr, uint32_t width_bytes, uint64_t val) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_MMIO_WRITE;
    req.agent_id = agent;
    req.addr = addr;
    req.value = val;
    req.reserved = width_bytes;
    return client_rpc(cli, &req, NULL, &rep, NULL, 0U);
}

int detbus_cosim_client_shm_read(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                 uint64_t addr, void *dst, size_t len) {
    if (!dst || len > DETBUS_COSIM_MAX_PAYLOAD) {
        return DETBUS_ERR_INVALID_ARG;
    }
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_SHM_READ;
    req.agent_id = agent;
    req.addr = addr;
    req.value = (uint64_t)len;
    return client_rpc(cli, &req, NULL, &rep, dst, len);
}

int detbus_cosim_client_shm_write(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, const void *src, size_t len) {
    if (!src || len > DETBUS_COSIM_MAX_PAYLOAD) {
        return DETBUS_ERR_INVALID_ARG;
    }
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_SHM_WRITE;
    req.agent_id = agent;
    req.addr = addr;
    req.payload_len = (uint32_t)len;
    return client_rpc(cli, &req, src, &rep, NULL, 0U);
}

int detbus_cosim_client_barrier(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                detbus_cosim_barrier_kind_t kind) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_BARRIER;
    req.agent_id = agent;
    req.value = (uint64_t)kind;
    return client_rpc(cli, &req, NULL, &rep, NULL, 0U);
}

int detbus_cosim_client_dma_flush(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, size_t len) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_DMA_FLUSH;
    req.agent_id = agent;
    req.addr = addr;
    req.value = (uint64_t)len;
    return client_rpc(cli, &req, NULL, &rep, NULL, 0U);
}

int detbus_cosim_client_dma_inv(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                uint64_t addr, size_t len) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_DMA_INV;
    req.agent_id = agent;
    req.addr = addr;
    req.value = (uint64_t)len;
    return client_rpc(cli, &req, NULL, &rep, NULL, 0U);
}

int detbus_cosim_client_irq_raise(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint32_t vector) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_IRQ_RAISE;
    req.agent_id = agent;
    req.value = vector;
    return client_rpc(cli, &req, NULL, &rep, NULL, 0U);
}

int detbus_cosim_client_map_shm(detbus_cosim_client_t *cli, detbus_cosim_shm_t *out_shm) {
    if (!cli || !out_shm) {
        return DETBUS_ERR_INVALID_ARG;
    }
    memset(out_shm, 0, sizeof(*out_shm));
    out_shm->fd = -1;

    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_SHM_MAP;
    int rfd = -1;
    int rc = client_rpc_ex(cli, &req, NULL, &rep, NULL, 0U, &rfd);
    if (rc != DETBUS_OK) {
        if (rfd >= 0) {
            close(rfd);
        }
        return rc;
    }
    if (rfd < 0 || rep.value == 0ULL) {
        if (rfd >= 0) {
            close(rfd);
        }
        return DETBUS_ERR_IO;
    }
    size_t sz = (size_t)rep.value;
    void *ptr = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
    if (ptr == MAP_FAILED) {
        close(rfd);
        return DETBUS_ERR_NO_MEM;
    }
    out_shm->fd = rfd;
    out_shm->ptr = ptr;
    out_shm->size = sz;
    out_shm->base_addr = rep.addr;
    out_shm->owns_fd = true;
    return DETBUS_OK;
}

int detbus_cosim_client_shutdown(detbus_cosim_client_t *cli, detbus_status_t *out_status) {
    detbus_cosim_hdr_t req, rep;
    memset(&req, 0, sizeof(req));
    req.op = DETBUS_COSIM_OP_SHUTDOWN;
    int rc = client_rpc(cli, &req, NULL, &rep, NULL, 0U);
    if (out_status) {
        *out_status = (detbus_status_t)rep.status;
    }
    return rc;
}
