#ifndef DETBUS_COSIM_H
#define DETBUS_COSIM_H

#include "detbus/detbus.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DETBUS_COSIM_MAGIC       0x44424353U /* "DBCS" */
#define DETBUS_COSIM_VERSION     1U
#define DETBUS_COSIM_HDR_BYTES   72U
#define DETBUS_COSIM_MAX_PAYLOAD (64U * 1024U)
#define DETBUS_COSIM_MAX_IRQS    64U

typedef enum detbus_cosim_op {
    DETBUS_COSIM_OP_HELLO      = 1,
    DETBUS_COSIM_OP_STEP       = 2,
    DETBUS_COSIM_OP_MMIO_READ  = 3,
    DETBUS_COSIM_OP_MMIO_WRITE = 4,
    DETBUS_COSIM_OP_SHM_READ   = 5,
    DETBUS_COSIM_OP_SHM_WRITE  = 6,
    DETBUS_COSIM_OP_BARRIER    = 7,
    DETBUS_COSIM_OP_DMA_FLUSH  = 8,
    DETBUS_COSIM_OP_DMA_INV    = 9,
    DETBUS_COSIM_OP_IRQ_RAISE  = 10,
    DETBUS_COSIM_OP_SHUTDOWN   = 11,
    DETBUS_COSIM_OP_SHM_MAP    = 12  /* Request zero-copy mmap SHM fd via SCM_RIGHTS */
} detbus_cosim_op_t;

typedef enum detbus_cosim_barrier_kind {
    DETBUS_COSIM_BARRIER_WMB = 1,
    DETBUS_COSIM_BARRIER_RMB = 2,
    DETBUS_COSIM_BARRIER_MB  = 3
} detbus_cosim_barrier_kind_t;

typedef struct detbus_cosim_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t op;
    uint32_t flags;
    uint32_t agent_id;
    uint64_t seq;
    uint64_t time_ns;
    uint64_t aux_ns;
    uint64_t addr;
    uint64_t value;
    uint32_t payload_len;
    int32_t  status;
    uint32_t irq_count;
    uint32_t reserved;
} detbus_cosim_hdr_t;

/* Callback invoked on client side whenever lockstep replies carry delivered IRQs. */
typedef void (*detbus_cosim_irq_cb)(uint32_t vector, uint64_t sim_time_ns, void *ctx);

/* ---------- Zero-Copy mmap Shared-Memory Arena (QEMU / C-model fast path) ---------- */

typedef struct detbus_cosim_shm {
    int      fd;
    void    *ptr;
    size_t   size;
    uint64_t base_addr;
    bool     owns_fd;
    char     backing_path[256]; /* Non-empty only when created with a named file path */
} detbus_cosim_shm_t;

/* Create an unlinked anonymous POSIX shared-memory backing arena mapped into RAM. */
int  detbus_cosim_shm_create(detbus_cosim_shm_t *shm, uint64_t base_addr, size_t size);

/* Create a named file-backed shared arena (e.g. for QEMU -object memory-backend-file,share=on). */
int  detbus_cosim_shm_create_file(detbus_cosim_shm_t *shm, const char *path,
                                  uint64_t base_addr, size_t size);

/* Unmap and release a shared-memory arena. */
void detbus_cosim_shm_close(detbus_cosim_shm_t *shm);

/* ---------- Co-Sim Server (runs inside deterministic-bus host process) ---------- */

typedef struct detbus_cosim_server {
    detbus_sim_t       *sim;
    int                 fd;
    bool                owns_fd;
    detbus_cosim_shm_t *shm; /* Optional zero-copy SHM arena exposed via OP_SHM_MAP */
    uint32_t            pending_irqs[DETBUS_COSIM_MAX_IRQS];
    size_t              pending_irq_count;
    uint64_t            rpc_count;
} detbus_cosim_server_t;

/* Attach a detbus_sim_t to an already-connected stream fd (e.g. socketpair or accept). */
int detbus_cosim_server_init(detbus_cosim_server_t *srv, detbus_sim_t *sim,
                             int conn_fd, bool owns_fd);

/* Attach an optional zero-copy mmap SHM arena to be shared with the client on OP_SHM_MAP. */
int detbus_cosim_server_attach_shm(detbus_cosim_server_t *srv, detbus_cosim_shm_t *shm);

/* Listen on a Unix domain socket path, accept one emulator connection, and bind sim. */
int detbus_cosim_server_listen_unix(detbus_cosim_server_t *srv, detbus_sim_t *sim,
                                    const char *sock_path);

/* Process RPC messages in deterministic lockstep until SHUTDOWN, EOF, or sim failure. */
detbus_run_result_t detbus_cosim_server_run(detbus_cosim_server_t *srv);

void detbus_cosim_server_close(detbus_cosim_server_t *srv);

/* ---------- Co-Sim Client (embeds inside QEMU device / external simulator) ---------- */

typedef struct detbus_cosim_client {
    int                 fd;
    bool                owns_fd;
    uint64_t            next_seq;
    uint64_t            server_now_ns;
    uint64_t            server_next_event_ns;
    detbus_cosim_irq_cb irq_cb;
    void               *irq_ctx;
} detbus_cosim_client_t;

int  detbus_cosim_client_init(detbus_cosim_client_t *cli, int conn_fd, bool owns_fd);
int  detbus_cosim_client_connect_unix(detbus_cosim_client_t *cli, const char *sock_path);
void detbus_cosim_client_set_irq_cb(detbus_cosim_client_t *cli,
                                    detbus_cosim_irq_cb cb, void *ctx);
void detbus_cosim_client_close(detbus_cosim_client_t *cli);

int detbus_cosim_client_hello(detbus_cosim_client_t *cli, uint64_t *out_seed);
int detbus_cosim_client_step(detbus_cosim_client_t *cli, uint64_t target_ns,
                             uint64_t *out_next_event_ns);
int detbus_cosim_client_mmio_read(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, uint32_t width_bytes, uint64_t *out_val);
int detbus_cosim_client_mmio_write(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                   uint64_t addr, uint32_t width_bytes, uint64_t val);
int detbus_cosim_client_shm_read(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                 uint64_t addr, void *dst, size_t len);
int detbus_cosim_client_shm_write(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, const void *src, size_t len);
int detbus_cosim_client_barrier(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                detbus_cosim_barrier_kind_t kind);
int detbus_cosim_client_dma_flush(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint64_t addr, size_t len);
int detbus_cosim_client_dma_inv(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                uint64_t addr, size_t len);
int detbus_cosim_client_irq_raise(detbus_cosim_client_t *cli, detbus_agent_id_t agent,
                                  uint32_t vector);
/* Map the server's zero-copy mmap SHM arena into the client address space via SCM_RIGHTS. */
int detbus_cosim_client_map_shm(detbus_cosim_client_t *cli, detbus_cosim_shm_t *out_shm);
int detbus_cosim_client_shutdown(detbus_cosim_client_t *cli, detbus_status_t *out_status);

#ifdef __cplusplus
}
#endif

#endif /* DETBUS_COSIM_H */
