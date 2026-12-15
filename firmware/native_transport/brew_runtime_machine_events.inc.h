typedef struct {
    uint64_t rise;
    uint32_t next;
    uint32_t newest;
    bool valid;
    bool lost;
    bool gap;
    uint8_t button;
} brew_events_t;

void coffee_brew_reset_baseline(void) {
    coffee_machine_subscription_reset_baseline(&s_machine_event_baseline);
}

static bool observe_brew_machine_event(
    void *context, const coffee_machine_subscription_event_t *event) {
    brew_events_t *observer = context;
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
            observer->rise = event->source->rx_us != 0 ?
                event->source->rx_us : event->source->frame_ready_us;
        }
        return true;
    }
    if (event->kind != COFFEE_SUBSCRIPTION_EVENT_SIGNAL ||
        event->view != COFFEE_MACHINE_VIEW_ORIGINAL) return true;
    if (event->signal_id == COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON &&
        event->value != 0) {
        if (!observer->button) observer->button = 1;
    } else if (event->signal_id == COFFEE_BUILTIN_SIGNAL_HOT_WATER_BUTTON &&
               event->value != 0) {
        if (!observer->button) observer->button = 2;
    }
    return true;
}

bool coffee_brew_read_events(uint32_t cursor, brew_events_t *out) {
    if (s_machine_event_batch == NULL ||
        !coffee_data_plane_machine_events(cursor, COFFEE_MACHINE_EVENT_BATCH_MAX,
                                          s_machine_event_batch)) return false;
    out->newest = s_machine_event_batch->newest_sequence;
    out->next = cursor;
    out->lost = s_machine_event_batch->lost != 0;
    if (!out->lost) {
        out->valid = coffee_machine_subscription_process_batch(
            s_machine_event_batch, cursor, &s_brew_machine_event_filter,
            &s_machine_event_baseline, observe_brew_machine_event, out, &out->next);
    }
    return true;
}
