#include "core/dispatcher.h"
#include "core/core_engine.h"
#include "core/task_priority.h"
#include <stdbool.h>
#include <stdint.h>
#include <climits>
#include <cstddef>
#include <esp_timer.h>

/* Define weak Xdrv functions */
DEFINE_WEAK_XDRV(1)
DEFINE_WEAK_XDRV(2)
DEFINE_WEAK_XDRV(3)
DEFINE_WEAK_XDRV(4)
DEFINE_WEAK_XDRV(5)
DEFINE_WEAK_XDRV(6)
DEFINE_WEAK_XDRV(7)
DEFINE_WEAK_XDRV(8)
DEFINE_WEAK_XDRV(9)
DEFINE_WEAK_XDRV(10)

/* Define weak Xsns functions */
DEFINE_WEAK_XSNS(1)
DEFINE_WEAK_XSNS(2)
DEFINE_WEAK_XSNS(3)
DEFINE_WEAK_XSNS(4)
DEFINE_WEAK_XSNS(5)
DEFINE_WEAK_XSNS(6)
DEFINE_WEAK_XSNS(7)
DEFINE_WEAK_XSNS(8)
DEFINE_WEAK_XSNS(9)
DEFINE_WEAK_XSNS(10)

/* Define weak Xadp functions */
DEFINE_WEAK_XADP(1)
DEFINE_WEAK_XADP(2)
DEFINE_WEAK_XADP(3)
DEFINE_WEAK_XADP(4)
DEFINE_WEAK_XADP(5)
DEFINE_WEAK_XADP(6)
DEFINE_WEAK_XADP(7)
DEFINE_WEAK_XADP(8)
DEFINE_WEAK_XADP(9)
DEFINE_WEAK_XADP(10)

typedef bool (*XdrvFunc_t)(Signal_t);

/* ----------------------- Static Variables ------------------------------*/
static XdrvFunc_t s_xdrv_table[NUM_DRIVERS] = {
    Xdrv1, Xdrv2, Xdrv3, Xdrv4, Xdrv5,
    Xdrv6, Xdrv7, Xdrv8, Xdrv9, Xdrv10
};

static XdrvFunc_t s_xsns_table[NUM_SENSORS] = {
    Xsns1, Xsns2, Xsns3, Xsns4, Xsns5,
    Xsns6, Xsns7, Xsns8, Xsns9, Xsns10
};

static XdrvFunc_t s_xadp_table[NUM_ADAPTERS] = {
    Xadp1, Xadp2, Xadp3, Xadp4, Xadp5,
    Xadp6, Xadp7, Xadp8, Xadp9, Xadp10
};

static TaskHandle_t s_dispatcher_task_handle = NULL;
static volatile DispatchHook_t s_dispatch_hook = NULL;   /* Optional forwarder to script handlers */
static volatile bool s_dispatcher_ready = false;   /* Set once SIG_INIT has run for all modules */
static volatile uint8_t s_10ms_counter = 0;
static volatile uint8_t s_100ms_counter = 0;

/* ----------------------- Static functions -----------------------------*/

/**
 * @brief ESP Timer ISR Callback (runs every 10ms)
 */
static void IRAM_ATTR on_dispatcher_timer(void* arg) {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    // 1. Send 10ms signal on every interrupt
    dispatch_signal_from_isr(SIG_10MS, &xHigherPriorityTaskWoken);

    // 2. Count 10 x 10ms = 100ms
    s_10ms_counter++;
    if (s_10ms_counter >= 10) {
        s_10ms_counter = 0;
        dispatch_signal_from_isr(SIG_100MS, &xHigherPriorityTaskWoken);

        // 3. Count 10 x 100ms = 1s
        s_100ms_counter++;
        if (s_100ms_counter >= 10) {
            s_100ms_counter = 0;
            dispatch_signal_from_isr(SIG_1SEC, &xHigherPriorityTaskWoken);
        }
    }

    if (xHigherPriorityTaskWoken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

/**
 * @brief Internal function to execute drivers for a given signal, then the optional hook (script handlers).
 * @param signal Signal to execute.
 * @param sync True when called from dispatch_signal_sync (caller's task), false from the dispatcher task.
 */
static void execute_dispatch(Signal_t signal, bool sync) {
    for (uint8_t i = 0; i < NUM_DRIVERS; i++) {
        if (s_xdrv_table[i] != NULL) {
            s_xdrv_table[i](signal);
        }
    }
    for (uint8_t i = 0; i < NUM_SENSORS; i++) {
        if (s_xsns_table[i] != NULL) {
            s_xsns_table[i](signal);
        }
    }
    for (uint8_t i = 0; i < NUM_ADAPTERS; i++) {
        if (s_xadp_table[i] != NULL) {
            s_xadp_table[i](signal);
        }
    }
    // Forward to script handlers after the native modules
    DispatchHook_t hook = s_dispatch_hook;
    if (hook != NULL) {
        hook(signal, sync);
    }
}

/**
 * @brief Dispatcher Task: Sleeps until notified by ISR or non-ISR calls
 */
static void vDispatcherTask(void *pvParameters) {
    /* Wait until boot is complete (set by main after services_start) */
    core_state_wait(g_system_state_group, (uint8_t)SYS_NORMAL, portMAX_DELAY);
    uint32_t notified_bits = 0;
    //execute_dispatch(SIG_INIT); // Initial dispatch for all drivers
    for (uint8_t i = 0; i < NUM_DRIVERS; i++) {
        if (s_xdrv_table[i] != NULL) {
            // Check driver is set to run or not
            bool is_initialized = s_xdrv_table[i](SIG_INIT);
            if (!is_initialized)
                s_xdrv_table[i] = NULL;
        }
    }

    for (uint8_t i = 0; i < NUM_SENSORS; i++) {       
        if (s_xsns_table[i] != NULL) {
            // Check driver is set to run or not
            bool is_initialized = s_xsns_table[i](SIG_INIT);
            if (!is_initialized)
                s_xsns_table[i] = NULL;
        }
    }

    for (uint8_t i = 0; i < NUM_ADAPTERS; i++) {       
        if (s_xadp_table[i] != NULL) {
            // Check adapter is set to run or not
            bool is_initialized = s_xadp_table[i](SIG_INIT);
            if (!is_initialized)
                s_xadp_table[i] = NULL;
        }
    }
    // Tables are final now: synchronous dispatch from other tasks is allowed
    s_dispatcher_ready = true;
    for (;;) {
        /* Wait indefinitely for a notification, might be constain multiple set bits */
        if (xTaskNotifyWait(0x00, ULONG_MAX, &notified_bits, portMAX_DELAY) == pdTRUE) {
            // Check each bit in notified_bits and dispatch corresponding signals
            while (notified_bits)
            {
                Signal_t sig = (Signal_t) __builtin_ctz(notified_bits); // Get the index of the least significant (Count Trailing Zeros) 
                if (sig < SIG_MAX) {
                    execute_dispatch(sig, false);
                }
                notified_bits &= ~(1UL << sig); // Clear the dispatched bit
            }
        }
    }
}

/* -------------- Public functions --------------------------*/

void dispatcher_init(void) {
    xTaskCreatePinnedToCore(
        vDispatcherTask,
        "DispatcherTask",
        4096,
        NULL,
        TASK_PRIORITY_DISPATCHER,
        &s_dispatcher_task_handle,
        1
    );

    const esp_timer_create_args_t timer_args = {
        .callback = &on_dispatcher_timer,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "dispatcher_timer"
    };

    esp_timer_handle_t timer_handle;
    esp_timer_create(&timer_args, &timer_handle);
    esp_timer_start_periodic(timer_handle, 10000); // 10,000 us = 10 ms
}

void dispatch_signal(Signal_t signal) {
    if (s_dispatcher_task_handle == NULL || signal >= SIG_MAX) 
        return;

    uint32_t bit_to_set = (1UL << signal);
    xTaskNotify(s_dispatcher_task_handle, bit_to_set, eSetBits);
}

void dispatcher_set_hook(DispatchHook_t hook) {
    s_dispatch_hook = hook;
}

void dispatch_signal_sync(Signal_t signal) {
    // Before SIG_INIT finished the module tables are not final (a module may still be removed)
    if (!s_dispatcher_ready || signal >= SIG_MAX)
        return;

    execute_dispatch(signal, true);
}

void dispatch_signal_from_isr(Signal_t signal, BaseType_t *pxHigherPriorityTaskWoken) {
    if (s_dispatcher_task_handle == NULL || signal >= SIG_MAX) 
        return;

    uint32_t bit_to_set = (1UL << signal);
    xTaskNotifyFromISR(s_dispatcher_task_handle, bit_to_set, eSetBits, pxHigherPriorityTaskWoken);
}
