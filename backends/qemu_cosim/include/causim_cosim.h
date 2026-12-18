#ifndef CAUSIM_COSIM_H
#define CAUSIM_COSIM_H

#include "causim/causim.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAUSIM_COSIM_MAGIC       0x44424353U /* "DBCS" */
#define CAUSIM_COSIM_VERSION     1U
#define CAUSIM_COSIM_HDR_BYTES   72U
#define CAUSIM_COSIM_MAX_PAYLOAD (64U * 1024U)
#define CAUSIM_COSIM_MAX_IRQS    64U

typedef enum causim_cosim_op {
    CAUSIM_COSIM_OP_HELLO      = 1,
    CAUSIM_COSIM_OP_STEP       = 2,
    CAUSIM_COSIM_OP_MMIO_READ  = 3,
    CAUSIM_COSIM_OP_MMIO_WRITE = 4,
    CAUSIM_COSIM_OP_SHM_READ   = 5,
    CAUSIM_COSIM_OP_SHM_WRITE  = 6,
    CAUSIM_COSIM_OP_BARRIER    = 7,
    CAUSIM_COSIM_OP_DMA_FLUSH  = 8,
    CAUSIM_COSIM_OP_DMA_INV    = 9,
    CAUSIM_COSIM_OP_IRQ_RAISE  = 10,
    CAUSIM_COSIM_OP_SHUTDOWN   = 11,
    CAUSIM_COSIM_OP_SHM_MAP    = 12  /* Request zero-copy mmap SHM fd via SCM_RIGHTS */
} causim_cosim_op_t;

typedef enum causim_cosim_barrier_kind {
    CAUSIM_COSIM_BARRIER_WMB = 1,
    CAUSIM_COSIM_BARRIER_RMB = 2,
    CAUSIM_COSIM_BARRIER_MB  = 3
} causim_cosim_barrier_kind_t;

typedef struct causim_cosim_hdr {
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
} causim_cosim_hdr_t;

/* Callback invoked on client side whenever lockstep replies carry delivered IRQs. */
typedef void (*causim_cosim_irq_cb)(uint32_t vector, uint64_t sim_time_ns, void *ctx);

/* ---------- Zero-Copy mmap Shared-Memory Arena (QEMU / C-model fast path) ---------- */

typedef struct causim_cosim_shm {
    int      fd;
    void    *ptr;
    size_t   size;
    uint64_t base_addr;
    bool     owns_fd;
    char     backing_path[256]; /* Non-empty only when created with a named file path */
} causim_cosim_shm_t;

/* Create an unlinked anonymous POSIX shared-memory backing arena mapped into RAM. */
int  causim_cosim_shm_create(causim_cosim_shm_t *shm, uint64_t base_addr, size_t size);

/* Create a named file-backed shared arena (e.g. for QEMU -object memory-backend-file,share=on). */
int  causim_cosim_shm_create_file(causim_cosim_shm_t *shm, const char *path,
                                  uint64_t base_addr, size_t size);

/* Unmap and release a shared-memory arena. */
void causim_cosim_shm_close(causim_cosim_shm_t *shm);

/* ---------- Co-Sim Server (runs inside causim host process) ---------- */

typedef struct causim_cosim_server {
    causim_sim_t       *sim;
    int                 fd;
    bool                owns_fd;
    causim_cosim_shm_t *shm; /* Optional zero-copy SHM arena exposed via OP_SHM_MAP */
    uint32_t            pending_irqs[CAUSIM_COSIM_MAX_IRQS];
    size_t              pending_irq_count;
    uint64_t            rpc_count;
} causim_cosim_server_t;

/* Attach a causim_sim_t to an already-connected stream fd (e.g. socketpair or accept). */
int causim_cosim_server_init(causim_cosim_server_t *srv, causim_sim_t *sim,
                             int conn_fd, bool owns_fd);

/* Attach an optional zero-copy mmap SHM arena to be shared with the client on OP_SHM_MAP. */
int causim_cosim_server_attach_shm(causim_cosim_server_t *srv, causim_cosim_shm_t *shm);

/* Listen on a Unix domain socket path, accept one emulator connection, and bind sim. */
int causim_cosim_server_listen_unix(causim_cosim_server_t *srv, causim_sim_t *sim,
                                    const char *sock_path);

/* Process RPC messages in deterministic lockstep until SHUTDOWN, EOF, or sim failure. */
causim_run_result_t causim_cosim_server_run(causim_cosim_server_t *srv);

void causim_cosim_server_close(causim_cosim_server_t *srv);

/* ---------- Co-Sim Client (embeds inside QEMU device / external simulator) ---------- */

typedef struct causim_cosim_client {
    int                 fd;
    bool                owns_fd;
    uint64_t            next_seq;
    uint64_t            server_now_ns;
    uint64_t            server_next_event_ns;
    causim_cosim_irq_cb irq_cb;
    void               *irq_ctx;
} causim_cosim_client_t;

int  causim_cosim_client_init(causim_cosim_client_t *cli, int conn_fd, bool owns_fd);
int  causim_cosim_client_connect_unix(causim_cosim_client_t *cli, const char *sock_path);
void causim_cosim_client_set_irq_cb(causim_cosim_client_t *cli,
                                    causim_cosim_irq_cb cb, void *ctx);
void causim_cosim_client_close(causim_cosim_client_t *cli);

int causim_cosim_client_hello(causim_cosim_client_t *cli, uint64_t *out_seed);
int causim_cosim_client_step(causim_cosim_client_t *cli, uint64_t target_ns,
                             uint64_t *out_next_event_ns);
int causim_cosim_client_mmio_read(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                  uint64_t addr, uint32_t width_bytes, uint64_t *out_val);
int causim_cosim_client_mmio_write(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                   uint64_t addr, uint32_t width_bytes, uint64_t val);
int causim_cosim_client_shm_read(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                 uint64_t addr, void *dst, size_t len);
int causim_cosim_client_shm_write(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                  uint64_t addr, const void *src, size_t len);
int causim_cosim_client_barrier(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                causim_cosim_barrier_kind_t kind);
int causim_cosim_client_dma_flush(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                  uint64_t addr, size_t len);
int causim_cosim_client_dma_inv(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                uint64_t addr, size_t len);
int causim_cosim_client_irq_raise(causim_cosim_client_t *cli, causim_agent_id_t agent,
                                  uint32_t vector);
/* Map the server's zero-copy mmap SHM arena into the client address space via SCM_RIGHTS. */
int causim_cosim_client_map_shm(causim_cosim_client_t *cli, causim_cosim_shm_t *out_shm);
int causim_cosim_client_shutdown(causim_cosim_client_t *cli, causim_status_t *out_status);

#ifdef __cplusplus
}
#endif

#endif /* CAUSIM_COSIM_H */
