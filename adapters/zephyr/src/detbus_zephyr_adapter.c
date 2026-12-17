#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define DETBUS_ZEPHYR_MAX_DEVS 64U

typedef struct zephyr_dev_entry {
    const struct device      *dev;
    detbus_zephyr_dev_init_fn init_fn;
} zephyr_dev_entry_t;

static zephyr_dev_entry_t g_registered_devs[DETBUS_ZEPHYR_MAX_DEVS];
static size_t             g_registered_dev_count = 0U;

void detbus_zephyr_register_device(const struct device *dev,
                                   detbus_zephyr_dev_init_fn init_fn) {
    if (g_registered_dev_count < DETBUS_ZEPHYR_MAX_DEVS) {
        g_registered_devs[g_registered_dev_count].dev = dev;
        g_registered_devs[g_registered_dev_count].init_fn = init_fn;
        g_registered_dev_count++;
    }
}

const struct device *detbus_zephyr_find_device(const char *compat_name) {
    if (!compat_name) {
        return NULL;
    }
    for (size_t i = 0; i < g_registered_dev_count; ++i) {
        if (g_registered_devs[i].dev && g_registered_devs[i].dev->name &&
            strcmp(g_registered_devs[i].dev->name, compat_name) == 0) {
            return g_registered_devs[i].dev;
        }
    }
    return NULL;
}

int detbus_zephyr_init_devices(void) {
    for (size_t i = 0; i < g_registered_dev_count; ++i) {
        if (g_registered_devs[i].init_fn) {
            int rc = g_registered_devs[i].init_fn(g_registered_devs[i].dev);
            if (rc != 0) {
                return rc;
            }
        }
    }
    return 0;
}

static detbus_sim_t     *g_zsim = NULL;
static detbus_agent_id_t g_zagent = DETBUS_AGENT_DEVICE;
static bool              g_arm64_io_barriers = true;

typedef struct zephyr_irq_binding {
    bool         used;
    zephyr_isr_t isr;
    const void  *arg;
} zephyr_irq_binding_t;

static zephyr_irq_binding_t g_irq_bindings[DETBUS_MAX_IRQ_VECTORS];

void detbus_zephyr_bind(detbus_sim_t *sim, detbus_agent_id_t fw_agent) {
    g_zsim = sim;
    g_zagent = fw_agent;
    g_arm64_io_barriers = true;
    memset(g_irq_bindings, 0, sizeof(g_irq_bindings));
}

void detbus_zephyr_unbind(void) {
    g_zsim = NULL;
    memset(g_irq_bindings, 0, sizeof(g_irq_bindings));
}

detbus_sim_t *detbus_zephyr_sim(void) {
    return g_zsim;
}

detbus_agent_id_t detbus_zephyr_agent(void) {
    if (g_zsim) {
        return detbus_sim_current_agent(g_zsim);
    }
    return g_zagent;
}

void detbus_zephyr_set_arm64_io_barriers(bool enable) {
    g_arm64_io_barriers = enable;
}

/* ---- ARM64 Zephyr sys_io.h faithful semantics ---- */

uint8_t sys_read8(mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    uint8_t v = detbus_vbus_mmio_read8(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr);
    if (g_arm64_io_barriers) {
        detbus_vbus_rmb(detbus_sim_vbus(g_zsim), ag);
    }
    return v;
}

uint16_t sys_read16(mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    uint16_t v = detbus_vbus_mmio_read16(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr);
    if (g_arm64_io_barriers) {
        detbus_vbus_rmb(detbus_sim_vbus(g_zsim), ag);
    }
    return v;
}

uint32_t sys_read32(mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    uint32_t v = detbus_vbus_mmio_read32(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr);
    if (g_arm64_io_barriers) {
        detbus_vbus_rmb(detbus_sim_vbus(g_zsim), ag);
    }
    return v;
}

uint64_t sys_read64(mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    uint64_t v = detbus_vbus_mmio_read64(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr);
    if (g_arm64_io_barriers) {
        detbus_vbus_rmb(detbus_sim_vbus(g_zsim), ag);
    }
    return v;
}

void sys_write8(uint8_t data, mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    if (g_arm64_io_barriers) {
        detbus_vbus_wmb(detbus_sim_vbus(g_zsim), ag);
    }
    detbus_vbus_mmio_write8(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr, data);
}

void sys_write16(uint16_t data, mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    if (g_arm64_io_barriers) {
        detbus_vbus_wmb(detbus_sim_vbus(g_zsim), ag);
    }
    detbus_vbus_mmio_write16(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr, data);
}

void sys_write32(uint32_t data, mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    if (g_arm64_io_barriers) {
        detbus_vbus_wmb(detbus_sim_vbus(g_zsim), ag);
    }
    detbus_vbus_mmio_write32(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr, data);
}

void sys_write64(uint64_t data, mem_addr_t addr) {
    detbus_agent_id_t ag = detbus_zephyr_agent();
    if (g_arm64_io_barriers) {
        detbus_vbus_wmb(detbus_sim_vbus(g_zsim), ag);
    }
    detbus_vbus_mmio_write64(detbus_sim_vbus(g_zsim), ag, (uint64_t)addr, data);
}

/* ---- Zephyr kernel synchronization & timing primitives ---- */

int k_sem_init(struct k_sem *sem, unsigned int initial_count, unsigned int limit) {
    if (!sem || limit == 0U || initial_count > limit) {
        return -EINVAL;
    }
    detbus_event_init(&sem->ev);
    sem->ev.pending_signals = initial_count;
    sem->count = initial_count;
    sem->limit = limit;
    return 0;
}

int k_sem_take(struct k_sem *sem, k_timeout_t timeout) {
    if (!sem || !g_zsim) {
        return -EINVAL;
    }
    if (sem->count > 0U) {
        sem->count--;
        if (sem->ev.pending_signals > 0U) {
            sem->ev.pending_signals--;
        }
        detbus_sim_chaos_point(g_zsim, "k_sem_take");
        return 0;
    }
    if (timeout.ns == 0) {
        return -EBUSY;
    }
    uint64_t wait_ns = (timeout.ns < 0) ? 0U : (uint64_t)timeout.ns;
    bool got = detbus_sim_wait_event(g_zsim, &sem->ev, wait_ns);
    if (!got) {
        return -EAGAIN;
    }
    if (sem->count > 0U) {
        sem->count--;
    }
    return 0;
}

void k_sem_give(struct k_sem *sem) {
    if (!sem || !g_zsim) {
        return;
    }
    if (sem->count < sem->limit) {
        sem->count++;
    }
    detbus_sim_signal_event(g_zsim, &sem->ev);
}

unsigned int k_sem_count_get(struct k_sem *sem) {
    return sem ? sem->count : 0U;
}

void k_sem_reset(struct k_sem *sem) {
    if (!sem) {
        return;
    }
    sem->count = 0U;
    sem->ev.pending_signals = 0U;
}

int k_mutex_init(struct k_mutex *mutex) {
    if (!mutex) {
        return -EINVAL;
    }
    mutex->locked = false;
    detbus_event_init(&mutex->ev);
    return 0;
}

int k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout) {
    if (!mutex || !g_zsim) {
        return -EINVAL;
    }
    while (mutex->locked) {
        if (timeout.ns == 0) {
            return -EBUSY;
        }
        uint64_t wait_ns = (timeout.ns < 0) ? 0U : (uint64_t)timeout.ns;
        if (!detbus_sim_wait_event(g_zsim, &mutex->ev, wait_ns)) {
            return -EAGAIN;
        }
    }
    mutex->locked = true;
    return 0;
}

int k_mutex_unlock(struct k_mutex *mutex) {
    if (!mutex || !g_zsim) {
        return -EINVAL;
    }
    mutex->locked = false;
    detbus_sim_signal_event(g_zsim, &mutex->ev);
    return 0;
}

int32_t k_msleep(int32_t ms) {
    if (g_zsim && ms > 0) {
        detbus_sim_sleep_ns(g_zsim, (uint64_t)ms * 1000000ULL);
    }
    return 0;
}

int32_t k_usleep(int32_t us) {
    if (g_zsim && us > 0) {
        detbus_sim_sleep_ns(g_zsim, (uint64_t)us * 1000ULL);
    }
    return 0;
}

void k_busy_wait(uint32_t usec_to_wait) {
    if (g_zsim && usec_to_wait > 0U) {
        detbus_sim_sleep_ns(g_zsim, (uint64_t)usec_to_wait * 1000ULL);
    }
}

void k_yield(void) {
    if (g_zsim) {
        detbus_sim_yield(g_zsim);
    }
}

int64_t k_uptime_get(void) {
    if (!g_zsim) {
        return 0;
    }
    return (int64_t)(detbus_sim_now_ns(g_zsim) / 1000000ULL);
}

int64_t k_uptime_ticks(void) {
    if (!g_zsim) {
        return 0;
    }
    return (int64_t)detbus_sim_now_ns(g_zsim);
}

static void zephyr_thread_trampoline(detbus_sim_t *sim, void *arg) {
    (void)sim;
    struct k_thread *th = (struct k_thread *)arg;
    th->entry(th->p1, th->p2, th->p3);
}

k_tid_t k_thread_create(struct k_thread *new_thread,
                        k_thread_stack_t *stack, size_t stack_size,
                        k_thread_entry_t entry,
                        void *p1, void *p2, void *p3,
                        int prio, uint32_t options, k_timeout_t delay) {
    (void)stack;
    (void)prio;
    (void)options;
    (void)delay;
    if (!new_thread || !entry || !g_zsim) {
        return NULL;
    }
    if (stack_size < DETBUS_DEFAULT_STACK_SZ) {
        stack_size = DETBUS_DEFAULT_STACK_SZ;
    }
    new_thread->entry = entry;
    new_thread->p1 = p1;
    new_thread->p2 = p2;
    new_thread->p3 = p3;
    new_thread->fiber_id = detbus_sim_spawn_daemon(g_zsim, "zephyr_thread", g_zagent,
                                                   zephyr_thread_trampoline, new_thread,
                                                   stack_size);
    return new_thread;
}

/* ---- FIFO ---- */

void k_fifo_init(struct k_fifo *fifo) {
    if (!fifo) {
        return;
    }
    fifo->head = NULL;
    fifo->tail = NULL;
    detbus_event_init(&fifo->ev);
}

void k_fifo_put(struct k_fifo *fifo, void *data) {
    if (!fifo || !data || !g_zsim) {
        return;
    }
    struct k_fifo_node *node = (struct k_fifo_node *)data;
    node->next = NULL;
    if (fifo->tail) {
        fifo->tail->next = node;
    } else {
        fifo->head = node;
    }
    fifo->tail = node;
    detbus_sim_signal_event(g_zsim, &fifo->ev);
}

void *k_fifo_get(struct k_fifo *fifo, k_timeout_t timeout) {
    if (!fifo || !g_zsim) {
        return NULL;
    }
    while (!fifo->head) {
        if (timeout.ns == 0) {
            return NULL;
        }
        uint64_t wait_ns = (timeout.ns < 0) ? 0U : (uint64_t)timeout.ns;
        if (!detbus_sim_wait_event(g_zsim, &fifo->ev, wait_ns)) {
            return NULL;
        }
    }
    struct k_fifo_node *node = fifo->head;
    fifo->head = node->next;
    if (!fifo->head) {
        fifo->tail = NULL;
    }
    node->next = NULL;
    return (void *)node;
}

/* ---- Workqueue ---- */

void k_work_init(struct k_work *work, k_work_handler_t handler) {
    if (!work) {
        return;
    }
    work->handler = handler;
    work->queued = false;
    work->next = NULL;
}

void k_work_queue_init(struct k_work_q *queue) {
    if (!queue) {
        return;
    }
    queue->head = NULL;
    queue->tail = NULL;
    queue->fiber_id = -1;
    detbus_event_init(&queue->ev);
}

static void zephyr_workq_fiber(detbus_sim_t *sim, void *arg) {
    struct k_work_q *q = (struct k_work_q *)arg;
    for (;;) {
        while (!q->head) {
            (void)detbus_sim_wait_event(sim, &q->ev, 0U);
        }
        struct k_work *w = q->head;
        q->head = w->next;
        if (!q->head) {
            q->tail = NULL;
        }
        /* Zephyr clears QUEUED before invoking handler so handler or ISR can re-submit! */
        w->next = NULL;
        w->queued = false;
        detbus_sim_chaos_point(sim, "k_work_dispatch");
        if (w->handler) {
            w->handler(w);
        }
    }
}

void k_work_queue_start(struct k_work_q *queue, void *stack, size_t stack_size,
                        int prio, const struct k_work_queue_config *cfg) {
    (void)stack;
    (void)prio;
    if (!queue || !g_zsim) {
        return;
    }
    if (stack_size < DETBUS_DEFAULT_STACK_SZ) {
        stack_size = DETBUS_DEFAULT_STACK_SZ;
    }
    const char *name = (cfg && cfg->name) ? cfg->name : "zephyr_workq";
    queue->fiber_id = detbus_sim_spawn_daemon(g_zsim, name, g_zagent,
                                              zephyr_workq_fiber, queue, stack_size);
}

int k_work_submit_to_queue(struct k_work_q *queue, struct k_work *work) {
    if (!queue || !work || !g_zsim) {
        return -EINVAL;
    }
    if (work->queued) {
        return 0; /* Already pending on queue (Zephyr coalescing semantics). */
    }
    work->queued = true;
    work->next = NULL;
    if (queue->tail) {
        queue->tail->next = work;
    } else {
        queue->head = work;
    }
    queue->tail = work;
    detbus_sim_signal_event(g_zsim, &queue->ev);
    return 1;
}

static void zephyr_isr_trampoline(detbus_sim_t *sim, uint32_t vector, void *ctx) {
    (void)sim;
    (void)vector;
    const zephyr_irq_binding_t *b = (const zephyr_irq_binding_t *)ctx;
    if (b && b->used && b->isr) {
        b->isr(b->arg);
    }
}

void detbus_zephyr_irq_connect(unsigned int irq, zephyr_isr_t isr, const void *arg) {
    if (!g_zsim || irq >= DETBUS_MAX_IRQ_VECTORS) {
        return;
    }
    g_irq_bindings[irq].used = true;
    g_irq_bindings[irq].isr = isr;
    g_irq_bindings[irq].arg = arg;
    (void)detbus_virq_register(detbus_sim_virq(g_zsim), irq,
                               zephyr_isr_trampoline, &g_irq_bindings[irq]);
}

void irq_enable(unsigned int irq) {
    if (g_zsim && irq < DETBUS_MAX_IRQ_VECTORS) {
        detbus_virq_mask(detbus_sim_virq(g_zsim), irq, false);
    }
}

void irq_disable(unsigned int irq) {
    if (g_zsim && irq < DETBUS_MAX_IRQ_VECTORS) {
        detbus_virq_mask(detbus_sim_virq(g_zsim), irq, true);
    }
}

void detbus_zephyr_log(int level, const char *fmt, ...) {
    if (!g_zsim || !fmt) {
        return;
    }
    char msg[48];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    detbus_trace_record(detbus_sim_trace(g_zsim), DETBUS_TRACE_USER,
                        detbus_zephyr_agent(), detbus_sim_current_fiber(g_zsim),
                        0U, (uint64_t)level, 0U, msg);
}
