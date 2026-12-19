#define COFFEE_RX_RING_BYTES 512
#define COFFEE_UART_EVENT_QUEUE COFFEE_PAIR_EVENT_DEPTH
#define COFFEE_RX_FULL_THRESHOLD 1
#define COFFEE_RX_TIMEOUT_SYMBOLS 1
#define COFFEE_COMMAND_QUEUE_DEPTH COFFEE_ISSUE_LIMIT
#define COFFEE_WORKER_QUEUE_SET_DEPTH \
    (COFFEE_UART_EVENT_QUEUE + COFFEE_COMMAND_QUEUE_DEPTH)
#if SOC_UART_SUPPORT_WAKEUP_INT
#define COFFEE_UART_DEFAULT_INTR_MASK \
    (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | \
     UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | \
     UART_INTR_PARITY_ERR | UART_INTR_WAKEUP)
#else
#define COFFEE_UART_DEFAULT_INTR_MASK \
    (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | \
     UART_INTR_RXFIFO_OVF | UART_INTR_BRK_DET | UART_INTR_PARITY_ERR)
#endif
#define COFFEE_UART_EVENT_INTR_MASK \
    (COFFEE_UART_DEFAULT_INTR_MASK | UART_INTR_FRAM_ERR | \
     UART_INTR_CMD_CHAR_DET)

// Platform operations for the sole supervisor. Rust selects the order,
// owns membership and retries and never passes the staging area to a worker.
static int uart_port_setup(unsigned port, const coffee_uart_config_t *config) {
    if (config->id != port) return ESP_ERR_INVALID_ARG;
    uart_config_t uart_config = {
        .baud_rate = config->baudrate,
        .data_bits = config->bits == 5 ? UART_DATA_5_BITS :
            config->bits == 6 ? UART_DATA_6_BITS :
            config->bits == 7 ? UART_DATA_7_BITS : UART_DATA_8_BITS,
        .parity = config->parity < 0 ? UART_PARITY_DISABLE :
            config->parity == 0 ? UART_PARITY_EVEN : UART_PARITY_ODD,
        .stop_bits = config->stop == 1 ? UART_STOP_BITS_1 : UART_STOP_BITS_2,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
#if SOC_UART_SUPPORT_XTAL_CLK
        .source_clk = UART_SCLK_XTAL,
#else
        .source_clk = UART_SCLK_DEFAULT,
#endif
    };

    return uart_param_config((uart_port_t)port, &uart_config);
}

static int uart_port_enable(unsigned port) {
    // Queue attachment leaves RX interrupts masked. IDF's individual RX
    // threshold setter only writes CONF1 while RXFIFO_FULL is enabled, so
    // apply both thresholds and enable the default mask in one final call.
    const uart_intr_config_t intr_config = {
        .intr_enable_mask = COFFEE_UART_DEFAULT_INTR_MASK,
        .rx_timeout_thresh = COFFEE_RX_TIMEOUT_SYMBOLS,
        .txfifo_empty_intr_thresh = 0,
        .rxfifo_full_thresh = COFFEE_RX_FULL_THRESHOLD,
    };
    return uart_intr_config((uart_port_t)port, &intr_config);
}

#ifdef ESP_PLATFORM
__attribute__((optimize("no-jump-tables"), noinline, noclone))
#endif
static int uart_port_io(uint8_t operation, unsigned port, uint32_t index) {
    static uart_event_t saved[COFFEE_UART_EVENT_QUEUE];
    const coffee_uart_config_t *config = &coffee_uart.ports[port];
    const uart_port_t id = (uart_port_t)port;
    QueueSetHandle_t set = coffee_uart.worker_queue_sets[port];
    QueueHandle_t commands = coffee_uart.command_queues[port];
    QueueHandle_t events = coffee_uart.events[port];
    switch (operation) {
    case COFFEE_PAIR_SETUP:
        return uart_port_setup(port, config);
    case COFFEE_PAIR_ALLOC_COMMANDS:
        coffee_uart.command_queues[port] = xQueueCreate(
            COFFEE_COMMAND_QUEUE_DEPTH, sizeof(coffee_uart_transfer_t));
        return coffee_uart.command_queues[port] ? ESP_OK : ESP_ERR_NO_MEM;
    case COFFEE_PAIR_ALLOC_SET:
        coffee_uart.worker_queue_sets[port] = xQueueCreateSet(COFFEE_WORKER_QUEUE_SET_DEPTH);
        return coffee_uart.worker_queue_sets[port] ? ESP_OK : ESP_ERR_NO_MEM;
    case COFFEE_PAIR_ADD_COMMANDS:
        return xQueueAddToSet((QueueSetMemberHandle_t)commands, set) == pdPASS ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_INSTALL_DRIVER: {
        QueueHandle_t queue = NULL;
        int result = uart_driver_install(id, COFFEE_RX_RING_BYTES, 0,
            COFFEE_UART_EVENT_QUEUE, &queue, 0);
        if (result == ESP_OK) coffee_uart.events[port] = queue;
        return result;
    }
    case COFFEE_PAIR_MASK:
        return uart_disable_intr_mask(id, COFFEE_UART_EVENT_INTR_MASK);
    case COFFEE_PAIR_TAKE_EVENT:
        if (!events || index >= COFFEE_UART_EVENT_QUEUE) return ESP_ERR_INVALID_ARG;
        return xQueueReceive(events, &saved[index], 0) == pdTRUE ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_EVENTS_EMPTY:
        return !events || !uxQueueMessagesWaiting(events) ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_ADD_EVENTS:
        if (!events) return ESP_FAIL;
        return xQueueAddToSet((QueueSetMemberHandle_t)events, set) == pdPASS ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_PINS:
        return uart_set_pin(id, config->tx, config->rx,
                            UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    case COFFEE_PAIR_INVERT:
        return uart_set_line_inverse(id, (config->invert_rx ? UART_SIGNAL_RXD_INV : 0) |
                                        (config->invert_tx ? UART_SIGNAL_TXD_INV : 0));
    case COFFEE_PAIR_REPLAY:
        if (index >= COFFEE_UART_EVENT_QUEUE) return ESP_ERR_INVALID_ARG;
        return xQueueSend(events, &saved[index], 0) == pdTRUE ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_ENABLE:
        return uart_port_enable(port);
    case COFFEE_PAIR_DISCARD_RX: {
        size_t pending = 0;
        int result = uart_get_buffered_data_len(id, &pending);
        if (result != ESP_OK) return result;
        result = uart_flush_input(id);
        if (result == ESP_OK) {
            state_lock();
            coffee_uart_traffic_event_locked(COFFEE_UART_HEALTH_DISCARD, port,
                pending > UINT32_MAX ? UINT32_MAX : (uint32_t)pending);
            state_unlock();
        }
        return result;
    }
    case COFFEE_PAIR_SELECT_NEXT: {
        QueueSetMemberHandle_t member = xQueueSelectFromSet(set, 0);
        if (member == NULL) return 0;
        if (member == (QueueSetMemberHandle_t)events) return 1;
        if (member == (QueueSetMemberHandle_t)commands) return 2;
        return -1;
    }
    case COFFEE_PAIR_TAKE_COMMAND: {
        coffee_uart_transfer_t command;
        if (xQueueReceive(commands, &command, 0) != pdTRUE) return ESP_FAIL;
        state_lock();
        coffee_command_cancel(port, command.id);
        state_unlock();
        return ESP_OK;
    }
    case COFFEE_PAIR_COMMANDS_EMPTY:
        return !uxQueueMessagesWaiting(commands) ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_SET_EMPTY:
        return !uxQueueMessagesWaiting((QueueHandle_t)set) ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_REMOVE_EVENTS:
        return xQueueRemoveFromSet((QueueSetMemberHandle_t)events, set) == pdPASS ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_REMOVE_COMMANDS:
        return xQueueRemoveFromSet((QueueSetMemberHandle_t)commands, set) == pdPASS ? ESP_OK : ESP_FAIL;
    case COFFEE_PAIR_FREE_SET:
        vQueueDelete((QueueHandle_t)set);
        coffee_uart.worker_queue_sets[port] = NULL;
        return ESP_OK;
    case COFFEE_PAIR_FREE_COMMANDS:
        vQueueDelete(commands);
        coffee_uart.command_queues[port] = NULL;
        return ESP_OK;
    case COFFEE_PAIR_DELETE_DRIVER: {
        int result = uart_driver_delete(id);
        if (result == ESP_OK) coffee_uart.events[port] = NULL;
        return result;
    }
    case COFFEE_PAIR_DRAIN_STATE: {
        state_lock();
        int result = coffee_command_drain(port);
        state_unlock();
        return result;
    }
    default:
        return ESP_ERR_INVALID_ARG;
    }
}
