static void reset_machine_event_baseline(void) {
    coffee_machine_subscription_reset_baseline(&s_machine_event_baseline);
}

static bool observe_brew_machine_event(
    void *context, const coffee_machine_subscription_event_t *event) {
    brew_event_observer_t *observer = context;
    if (observer == NULL || event == NULL) return false;
    if (event->kind == COFFEE_SUBSCRIPTION_EVENT_SYNTHETIC_GAP ||
        (event->source != NULL &&
         event->source->kind == COFFEE_MACHINE_EVENT_GAP)) {
        observer->gap = true;
        return true;
    }
    if (event->kind == COFFEE_SUBSCRIPTION_EVENT_RISING &&
        event->view == COFFEE_MACHINE_VIEW_ORIGINAL &&
        event->signal_id == COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) {
        if (event->source != NULL) {
            observer->brew_rise_us = event->source->rx_us != 0 ?
                event->source->rx_us : event->source->frame_ready_us;
        }
        return true;
    }
    if (event->kind != COFFEE_SUBSCRIPTION_EVENT_SIGNAL ||
        event->view != COFFEE_MACHINE_VIEW_ORIGINAL) return true;
    if (event->signal_id == COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON &&
        event->value != 0) {
        if (observer->reason == NULL) observer->reason = "steam_button_event";
    } else if (event->signal_id == COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON &&
               event->value != 0) {
        if (observer->reason == NULL) observer->reason = "hot_water_button_event";
    }
    return true;
}

static const char *consume_machine_events(const coffee_brew_input_t *input,
                                          bool *backlog,
                                          uint64_t *brew_rise_us) {
    if (backlog != NULL) *backlog = false;
    if (brew_rise_us != NULL) *brew_rise_us = 0;
    if (s_machine_event_batch == NULL) return "native_event_ring_unavailable";
    if (!s_machine_event_cursor_valid) {
        s_machine_event_cursor = input->machine_event_sequence;
        reset_machine_event_baseline();
        s_machine_event_cursor_valid = true;
    }
    if (!coffee_data_plane_machine_events(s_machine_event_cursor,
            COFFEE_MACHINE_EVENT_BATCH_MAX, s_machine_event_batch)) {
        return "native_event_ring_unavailable";
    }
    if (s_machine_event_batch->lost != 0) {
        s_machine_event_cursor = s_machine_event_batch->newest_sequence;
        reset_machine_event_baseline();
        return "telemetry_gap";
    }
    brew_event_observer_t observer = {0};
    uint32_t next_cursor = s_machine_event_cursor;
    if (!coffee_machine_subscription_process_batch(s_machine_event_batch,
            s_machine_event_cursor, &s_brew_machine_event_filter,
            &s_machine_event_baseline, observe_brew_machine_event, &observer,
            &next_cursor)) {
        s_machine_event_cursor = s_machine_event_batch->newest_sequence;
        reset_machine_event_baseline();
        return "machine_event_invalid";
    }
    s_machine_event_cursor = next_cursor;
    if (brew_rise_us != NULL) *brew_rise_us = observer.brew_rise_us;
    if (observer.gap) {
        s_machine_event_cursor = s_machine_event_batch->newest_sequence;
        reset_machine_event_baseline();
        return observer.reason != NULL ? observer.reason : "telemetry_gap";
    }
    if (observer.reason != NULL) {
        reset_machine_event_baseline();
        return observer.reason;
    }
    if (backlog != NULL && next_cursor < s_machine_event_batch->newest_sequence)
        *backlog = true;
    return NULL;
}

static void update_demand(const coffee_brew_algorithm_output_t *output) {
    status_write_begin();
    s_status.pid_demand = output->pid_demand;
    s_status.feedforward_demand = output->feedforward_demand;
    s_status.total_demand = output->total_demand;
    s_status.estimated_flow_ml_s = output->estimated_flow_ml_s;
    status_write_end();
}

static uint32_t duty_on_duration_us(float normalized_duty) {
    if (normalized_duty <= 0.0f) return 0;
    if (normalized_duty >= 1.0f) return (uint32_t)BREW_WINDOW_US;
    return (uint32_t)(normalized_duty * (float)BREW_WINDOW_US + 0.5f);
}
