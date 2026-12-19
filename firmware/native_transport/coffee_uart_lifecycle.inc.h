static void state_lock(void) {
    portENTER_CRITICAL(&coffee_uart.state_mux);
}

static void state_unlock(void) {
    portEXIT_CRITICAL(&coffee_uart.state_mux);
}

static void capture_lock(void) {
    portENTER_CRITICAL(&coffee_uart.capture_mux);
}

static void capture_unlock(void) {
    portEXIT_CRITICAL(&coffee_uart.capture_mux);
}

static coffee_lifecycle_t lifecycle_snapshot(void) {
    coffee_lifecycle_t snapshot;
    state_lock();
    snapshot = coffee_uart.published_lifecycle;
    state_unlock();
    return snapshot;
}

static bool stop_or_fault_requested(void) {
    bool requested;
    state_lock();
    requested = (coffee_uart_run_flags_locked() & COFFEE_WORKER_IO_STOPPING) != 0;
    state_unlock();
    return requested;
}

void coffee_uart_wake_stop(bool fault) {
    if (coffee_uart.control_events != NULL) {
        xEventGroupSetBits(coffee_uart.control_events,
            COFFEE_EVENT_WORKERS_STOP | (fault ? COFFEE_EVENT_OWNER_FAULT : 0));
    }
}

static void request_owner_stop(void) {
    coffee_uart_stop_workers(0);
    if (coffee_uart.control_events != NULL) {
        xEventGroupSetBits(coffee_uart.control_events, COFFEE_EVENT_OWNER_STOP);
    }
}

#include "coffee_uart_port.inc.h"

static bool idf_claim_reservation(void *context) {
    (void)context;
    return coffee_machine_uart_reserve_native(COFFEE_PORT_MASK);
}

static void idf_release_reservation(void *context) {
    (void)context;
    coffee_machine_uart_release_native(COFFEE_PORT_MASK);
}

static int idf_reserve(void *context) {
    (void)context;
    return coffee_reservation_transfer_to_lifecycle(
        &coffee_uart.reservation) ? 0 : -1;
}

#include "coffee_uart_lease.inc.h"

static int idf_drain_tx(void *context, unsigned port, uint32_t timeout_ms) {
    (void)context;
    if (port >= COFFEE_TRANSPORT_PORTS ||
        coffee_uart.tx_locks[port] == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    TickType_t started = xTaskGetTickCount();
    TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    if (xSemaphoreTake(coffee_uart.tx_locks[port], budget) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    TickType_t elapsed = xTaskGetTickCount() - started;
    TickType_t remaining = elapsed < budget ? budget - elapsed : 0;
    esp_err_t result = uart_wait_tx_done((uart_port_t)port, remaining);
    xSemaphoreGive(coffee_uart.tx_locks[port]);
    return result;
}

static void idf_release(void *context) {
    (void)context;
    // The persistent supervisor keeps both ports reserved between retries.
    coffee_uart.reservation.state = COFFEE_RESERVATION_PRECLAIMED;
}
