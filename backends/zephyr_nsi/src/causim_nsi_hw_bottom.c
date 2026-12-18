/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Native Simulator runner-side bottom half for causim (causim_nsi).
 * Compiled into the native_simulator runner target so NSI_HW_EVENT is placed
 * into the runner's hardware event scheduler section.
 */

#include <stdint.h>

#include "irq_ctrl.h"
#include "nsi_hw_scheduler.h"
#include "nsi_hws_models_if.h"

typedef void (*causim_nsi_hw_cb_t)(uint64_t now_us);

static uint64_t           g_causim_hw_timer = NSI_NEVER;
static causim_nsi_hw_cb_t g_causim_hw_cb = (causim_nsi_hw_cb_t)0;

static void causim_nsi_hw_event_dispatch(void)
{
    g_causim_hw_timer = NSI_NEVER;
    if (g_causim_hw_cb) {
        g_causim_hw_cb(nsi_hws_get_time());
    }
}

NSI_HW_EVENT(g_causim_hw_timer, causim_nsi_hw_event_dispatch, 50);

void causim_nsi_hw_set_callback(causim_nsi_hw_cb_t cb)
{
    g_causim_hw_cb = cb;
}

void causim_nsi_hw_schedule_us(uint64_t target_us)
{
    g_causim_hw_timer = target_us;
    nsi_hws_find_next_event();
}

void causim_nsi_hw_raise_irq(unsigned int nsi_irq_line)
{
    hw_irq_ctrl_set_irq(nsi_irq_line);
}

uint64_t causim_nsi_hw_now_us(void)
{
    return nsi_hws_get_time();
}
