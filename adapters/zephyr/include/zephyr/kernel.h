#ifndef ZEPHYR_INCLUDE_KERNEL_H_
#define ZEPHYR_INCLUDE_KERNEL_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/toolchain.h>
#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include "detbus_zephyr_adapter.h"

typedef struct k_timeout {
    int64_t ns; /* <0: K_FOREVER, 0: K_NO_WAIT, >0: timeout in ns */
} k_timeout_t;

#define K_NO_WAIT      ((k_timeout_t){ 0 })
#define K_FOREVER      ((k_timeout_t){ -1 })
#define K_NSEC(n)      ((k_timeout_t){ (int64_t)(n) })
#define K_USEC(u)      ((k_timeout_t){ (int64_t)(u) * 1000LL })
#define K_MSEC(m)      ((k_timeout_t){ (int64_t)(m) * 1000000LL })
#define K_SECONDS(s)   ((k_timeout_t){ (int64_t)(s) * 1000000000LL })

struct k_sem {
    detbus_event_t ev;
    unsigned int   count;
    unsigned int   limit;
};

#define K_SEM_DEFINE(name, initial_count, count_limit) \
    struct k_sem name = { { (initial_count), 0U }, (initial_count), (count_limit) }

int          k_sem_init(struct k_sem *sem, unsigned int initial_count, unsigned int limit);
int          k_sem_take(struct k_sem *sem, k_timeout_t timeout);
void         k_sem_give(struct k_sem *sem);
unsigned int k_sem_count_get(struct k_sem *sem);
void         k_sem_reset(struct k_sem *sem);

struct k_mutex {
    bool           locked;
    detbus_event_t ev;
};

int k_mutex_init(struct k_mutex *mutex);
int k_mutex_lock(struct k_mutex *mutex, k_timeout_t timeout);
int k_mutex_unlock(struct k_mutex *mutex);

struct k_spinlock {
    int dummy;
};
typedef int k_spinlock_key_t;

static inline k_spinlock_key_t k_spin_lock(struct k_spinlock *l) {
    (void)l;
    return 0;
}
static inline void k_spin_unlock(struct k_spinlock *l, k_spinlock_key_t key) {
    (void)l;
    (void)key;
}

/* ---- FIFO ---- */
struct k_fifo_node {
    struct k_fifo_node *next;
};

struct k_fifo {
    struct k_fifo_node *head;
    struct k_fifo_node *tail;
    detbus_event_t      ev;
};

void  k_fifo_init(struct k_fifo *fifo);
void  k_fifo_put(struct k_fifo *fifo, void *data);
void *k_fifo_get(struct k_fifo *fifo, k_timeout_t timeout);

/* ---- Workqueue ---- */
struct k_work;
typedef void (*k_work_handler_t)(struct k_work *work);

struct k_work {
    k_work_handler_t handler;
    bool             queued;
    struct k_work   *next;
};

struct k_work_queue_config {
    const char *name;
    bool        no_yield;
};

struct k_work_q {
    struct k_work *head;
    struct k_work *tail;
    detbus_event_t ev;
    int            fiber_id;
};

void k_work_init(struct k_work *work, k_work_handler_t handler);
void k_work_queue_init(struct k_work_q *queue);
void k_work_queue_start(struct k_work_q *queue, void *stack, size_t stack_size,
                        int prio, const struct k_work_queue_config *cfg);
int  k_work_submit_to_queue(struct k_work_q *queue, struct k_work *work);

/* ---- Timing ---- */
int32_t k_msleep(int32_t ms);
int32_t k_usleep(int32_t us);
void    k_busy_wait(uint32_t usec_to_wait);
void    k_yield(void);
int64_t k_uptime_get(void);
int64_t k_uptime_ticks(void);

/* ---- Threads ---- */
typedef void (*k_thread_entry_t)(void *p1, void *p2, void *p3);

struct k_thread {
    int              fiber_id;
    k_thread_entry_t entry;
    void            *p1;
    void            *p2;
    void            *p3;
};

typedef struct k_thread *k_tid_t;
typedef uint8_t k_thread_stack_t;

#define K_THREAD_STACK_DEFINE(sym, size) k_thread_stack_t sym[size]
#define K_THREAD_STACK_SIZEOF(sym)       (sizeof(sym))

k_tid_t k_thread_create(struct k_thread *new_thread,
                        k_thread_stack_t *stack, size_t stack_size,
                        k_thread_entry_t entry,
                        void *p1, void *p2, void *p3,
                        int prio, uint32_t options, k_timeout_t delay);

/* ---- IRQ registration helpers mapped to detbus_virq ---- */
typedef void (*zephyr_isr_t)(const void *arg);

void detbus_zephyr_irq_connect(unsigned int irq, zephyr_isr_t isr, const void *arg);
void irq_enable(unsigned int irq);
void irq_disable(unsigned int irq);

#define IRQ_CONNECT(irq_p, priority_p, isr_p, isr_param_p, flags_p) \
    do {                                                            \
        (void)(priority_p);                                         \
        (void)(flags_p);                                            \
        detbus_zephyr_irq_connect((irq_p), (zephyr_isr_t)(isr_p),   \
                                  (const void *)(isr_param_p));     \
    } while (0)

#endif /* ZEPHYR_INCLUDE_KERNEL_H_ */
