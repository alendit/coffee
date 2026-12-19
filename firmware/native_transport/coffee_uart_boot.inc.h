// Platform primitives for cold boot. Only mp_task writes these handles
// before the supervisor starts. They survive VM and UART session restarts.
bool coffee_uart_core_storage(void) {
    if (coffee_uart.control_core != NULL) return true;
    // Core owns only bounded data arrays, not synchronization primitives.
    coffee_control_core_t *storage = (coffee_control_core_t *)heap_caps_calloc(
        1, coffee_control_core_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == NULL) return false;
    coffee_uart.control_core = storage;
    return true;
}

bool coffee_uart_events(void) {
    if (!coffee_uart.control_events) coffee_uart.control_events = xEventGroupCreate();
    return coffee_uart.control_events != NULL;
}

bool coffee_uart_control_lock(void) {
    if (!coffee_uart.control_lock) coffee_uart.control_lock = xSemaphoreCreateMutex();
    return coffee_uart.control_lock != NULL;
}

bool coffee_uart_tx_lock(unsigned port) {
    if (port >= COFFEE_TRANSPORT_PORTS) return false;
    if (!coffee_uart.tx_locks[port]) coffee_uart.tx_locks[port] = xSemaphoreCreateMutex();
    return coffee_uart.tx_locks[port] != NULL;
}

bool coffee_uart_claim(void) {
    return coffee_machine_uart_reserve_native(COFFEE_PORT_MASK);
}

void coffee_uart_release(void) {
    coffee_machine_uart_release_native(COFFEE_PORT_MASK);
}

bool coffee_uart_spawn(void) {
    const bool created = xTaskCreatePinnedToCoreWithCaps(
        coffee_uart_supervisor_task, "coffee_uart_owner", COFFEE_SUPERVISOR_STACK_BYTES,
        NULL, ESP_TASKD_EVENT_PRIO, &coffee_uart.supervisor, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!created) coffee_uart.supervisor = NULL;
    return created;
}

// The one pre-VM LittleFS read installs the immutable hardware profile.
void coffee_machine_boot(void) {
    coffee_uart_boot(coffee_machine_profile_load(coffee_uart.ports, coffee_uart.profile_revision));
}
