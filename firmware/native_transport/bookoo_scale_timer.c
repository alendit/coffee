#include "bookoo_scale_timer.h"

#include <string.h>

static size_t bounded_length(const char *value, size_t capacity) {
    if (value == NULL) return 0;
    size_t length = 0;
    while (length < capacity && value[length] != '\0') ++length;
    return length;
}

static bool event_valid(const coffee_bookoo_timer_event_t *event) {
    if (event == NULL ||
        (event->flags & (uint8_t)~COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 ||
        (event->phase != COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
         event->phase != COFFEE_BOOKOO_TIMER_PHASE_START &&
         event->phase != COFFEE_BOOKOO_TIMER_PHASE_END) ||
        ((event->flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0 &&
         event->phase != COFFEE_BOOKOO_TIMER_PHASE_SHOT_START))
        return false;
    return
        bounded_length(event->shot_id, sizeof(event->shot_id)) > 0 &&
        bounded_length(event->shot_id, sizeof(event->shot_id)) <
            sizeof(event->shot_id) &&
        event->shot_start_us != 0 && event->phase_at_us >= event->shot_start_us &&
        (event->phase_boundary_us == 0 ||
         (event->phase_boundary_us >= event->shot_start_us &&
          event->phase_at_us >= event->phase_boundary_us));
}

static bool same_shot(const coffee_bookoo_timer_owner_t *owner,
                      const coffee_bookoo_timer_event_t *event) {
    return owner != NULL && event != NULL && owner->status.shot_id[0] != '\0' &&
        owner->status.lifecycle_epoch == event->lifecycle_epoch &&
        strcmp(owner->status.shot_id, event->shot_id) == 0;
}

static uint8_t *command_state(coffee_bookoo_timer_status_t *status,
                              uint8_t command) {
    if (status == NULL) return NULL;
    switch (command) {
        case COFFEE_BOOKOO_TIMER_COMMAND_RESET: return &status->reset_state;
        case COFFEE_BOOKOO_TIMER_COMMAND_START: return &status->start_state;
        case COFFEE_BOOKOO_TIMER_COMMAND_STOP: return &status->stop_state;
        default: return NULL;
    }
}

static void status_from_event(coffee_bookoo_timer_status_t *status,
                              const coffee_bookoo_timer_event_t *event) {
    if (status == NULL || event == NULL) return;
    memset(status, 0, sizeof(*status));
    status->lifecycle_epoch = event->lifecycle_epoch;
    status->phase_boundary_us =
        event->phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START ?
            event->shot_start_us : event->phase_boundary_us;
    status->phase_at_us = event->phase_at_us;
    memcpy(status->shot_id, event->shot_id, sizeof(status->shot_id));
}

static void command_terminal(coffee_bookoo_timer_owner_t *owner,
                             uint8_t state, uint8_t reason,
                             int32_t transport_status) {
    if (owner == NULL) return;
    owner->status.state = state;
    owner->status.reason = reason;
    owner->status.transport_status = transport_status;
    owner->active = 0;
    owner->inflight_command = COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    owner->deadline_us = 0;
}

bool coffee_bookoo_timer_phase_observe(
    coffee_bookoo_timer_phase_observer_t *observer,
    const char *shot_id, uint32_t lifecycle_epoch, bool live_machine,
    bool cleaning_qualification_pending, uint64_t observed_at_us,
    uint64_t shot_start_us, bool preinfusion_enabled,
    uint8_t preinfusion_failure_reason, bool has_normal_brew_start,
    uint64_t normal_brew_start_us, bool has_machine_end,
    uint64_t machine_end_us, bool native_start_qualified,
    coffee_bookoo_timer_event_t *event) {
    if (event != NULL) memset(event, 0, sizeof(*event));
    if (observer == NULL || event == NULL ||
        bounded_length(shot_id, COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES) == 0 ||
        bounded_length(shot_id, COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES) >=
            COFFEE_BOOKOO_TIMER_SHOT_ID_BYTES || shot_start_us == 0)
        return false;

    bool same = observer->active &&
        observer->lifecycle_epoch == lifecycle_epoch &&
        observer->shot_start_us == shot_start_us &&
        strcmp(observer->shot_id, shot_id) == 0;
    if (!same) {
        memset(observer, 0, sizeof(*observer));
        observer->active = 1;
        observer->lifecycle_epoch = lifecycle_epoch;
        observer->shot_start_us = shot_start_us;
        memcpy(observer->shot_id, shot_id, strlen(shot_id) + 1U);
    }
    if (cleaning_qualification_pending) observer->provisional_seen = 1;

    if (live_machine && !observer->reset_sent && !observer->ended &&
        !(has_machine_end && machine_end_us != 0)) {
        if (cleaning_qualification_pending || observed_at_us == 0 ||
            (!observer->provisional_seen && !native_start_qualified))
            return false;
        observer->reset_sent = 1;
        event->phase = COFFEE_BOOKOO_TIMER_PHASE_SHOT_START;
        event->lifecycle_epoch = lifecycle_epoch;
        event->shot_start_us = shot_start_us;
        event->phase_boundary_us = shot_start_us;
        event->phase_at_us = observed_at_us > shot_start_us ?
            observed_at_us : shot_start_us;
        memcpy(event->shot_id, observer->shot_id, sizeof(event->shot_id));
        if (!preinfusion_enabled) {
            event->flags |= COFFEE_BOOKOO_TIMER_EVENT_START_READY;
            observer->started = 1;
            observer->phase_start_us = event->phase_at_us;
        } else if (preinfusion_failure_reason == 0 &&
            has_normal_brew_start && normal_brew_start_us >= shot_start_us &&
            normal_brew_start_us <= observed_at_us) {
            event->flags |= COFFEE_BOOKOO_TIMER_EVENT_START_READY;
            event->phase_boundary_us = normal_brew_start_us;
            observer->started = 1;
            observer->phase_start_us = event->phase_at_us >
                normal_brew_start_us ? event->phase_at_us :
                normal_brew_start_us;
        }
        return true;
    }

    if (live_machine && observer->reset_sent && !observer->started &&
        !observer->ended && !(has_machine_end && machine_end_us != 0) &&
        preinfusion_enabled && preinfusion_failure_reason == 0 &&
        has_normal_brew_start && normal_brew_start_us >= shot_start_us &&
        normal_brew_start_us <= observed_at_us) {
        const uint64_t phase_start_us = observed_at_us > normal_brew_start_us ?
            observed_at_us : normal_brew_start_us;
        observer->started = 1;
        observer->phase_start_us = phase_start_us;
        event->phase = COFFEE_BOOKOO_TIMER_PHASE_START;
        event->lifecycle_epoch = lifecycle_epoch;
        event->shot_start_us = shot_start_us;
        event->phase_boundary_us = normal_brew_start_us;
        event->phase_at_us = phase_start_us;
        memcpy(event->shot_id, observer->shot_id, sizeof(event->shot_id));
        return true;
    }

    if (has_machine_end && machine_end_us != 0 && !observer->ended) {
        observer->ended = 1;
        if (!observer->reset_sent ||
            (observer->started && machine_end_us < observer->phase_start_us))
            return false;
        event->phase = COFFEE_BOOKOO_TIMER_PHASE_END;
        event->lifecycle_epoch = lifecycle_epoch;
        event->shot_start_us = shot_start_us;
        event->phase_boundary_us = machine_end_us;
        event->phase_at_us = machine_end_us;
        memcpy(event->shot_id, observer->shot_id, sizeof(event->shot_id));
        return true;
    }
    return false;
}

void coffee_bookoo_timer_event_queue_init(
    coffee_bookoo_timer_event_queue_t *queue) {
    if (queue != NULL) memset(queue, 0, sizeof(*queue));
}

bool coffee_bookoo_timer_event_queue_push(
    coffee_bookoo_timer_event_queue_t *queue,
    const coffee_bookoo_timer_event_t *event) {
    if (queue == NULL || !event_valid(event)) {
        if (queue != NULL) queue->dropped++;
        return false;
    }
    if (queue->count >= COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY) {
        queue->dropped++;
        return false;
    }
    queue->events[queue->tail] = *event;
    queue->tail = (uint8_t)((queue->tail + 1U) %
        COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY);
    queue->count++;
    return true;
}

bool coffee_bookoo_timer_event_queue_pop(
    coffee_bookoo_timer_event_queue_t *queue,
    coffee_bookoo_timer_event_t *event) {
    if (queue == NULL || event == NULL || queue->count == 0) return false;
    *event = queue->events[queue->head];
    memset(&queue->events[queue->head], 0,
           sizeof(queue->events[queue->head]));
    queue->head = (uint8_t)((queue->head + 1U) %
        COFFEE_BOOKOO_TIMER_EVENT_QUEUE_CAPACITY);
    queue->count--;
    return true;
}

void coffee_bookoo_timer_owner_init(coffee_bookoo_timer_owner_t *owner) {
    if (owner != NULL) memset(owner, 0, sizeof(*owner));
}

void coffee_bookoo_timer_skip(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint8_t reason) {
    if (owner == NULL || !event_valid(event) || owner->active) return;
    memset(&owner->status, 0, sizeof(owner->status));
    status_from_event(&owner->status, event);
    owner->status.state = COFFEE_BOOKOO_TIMER_STATE_SKIPPED;
    owner->status.reason = reason;
}

bool coffee_bookoo_timer_begin(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint64_t ready_at_us,
    uint32_t connection_generation, uint8_t address_type,
    const uint8_t address[6], uint64_t now_us, uint64_t timeout_us) {
    if (owner == NULL || !event_valid(event) ||
        event->phase != COFFEE_BOOKOO_TIMER_PHASE_SHOT_START) {
        if (owner != NULL && event != NULL)
            coffee_bookoo_timer_skip(owner, event,
                COFFEE_BOOKOO_TIMER_REASON_INVALID_EVENT);
        return false;
    }
    if (owner->active) return false;
    const uint64_t phase_boundary_us = event->shot_start_us;
    if (ready_at_us == 0 || ready_at_us > phase_boundary_us ||
        connection_generation == 0 || address == NULL) {
        coffee_bookoo_timer_skip(owner, event,
            ready_at_us > phase_boundary_us ?
                COFFEE_BOOKOO_TIMER_REASON_LATE_CONNECTION :
                COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY);
        return false;
    }
    uint32_t previous_request_id = owner->next_request_id;
    memset(owner, 0, sizeof(*owner));
    owner->next_request_id = previous_request_id;
    status_from_event(&owner->status, event);
    owner->status.state = COFFEE_BOOKOO_TIMER_STATE_QUEUED;
    owner->status.reset_state = COFFEE_BOOKOO_TIMER_COMMAND_QUEUED;
    owner->active = 1;
    owner->address_type = address_type;
    memcpy(owner->address, address, sizeof(owner->address));
    owner->shot_start_us = event->shot_start_us;
    owner->status.connection_generation = connection_generation;
    owner->deadline_us = timeout_us != 0 && now_us <= UINT64_MAX - timeout_us ?
        now_us + timeout_us : 0;
    return true;
}

bool coffee_bookoo_timer_start(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event) {
    if (owner == NULL || !event_valid(event) || !owner->active ||
        owner->ended || !same_shot(owner, event) ||
        owner->status.start_state != COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED)
        return false;
    if (owner->status.reset_state != COFFEE_BOOKOO_TIMER_COMMAND_QUEUED &&
        owner->status.reset_state != COFFEE_BOOKOO_TIMER_COMMAND_SUBMITTED &&
        owner->status.reset_state !=
            COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE)
        return false;
    if (event->phase != COFFEE_BOOKOO_TIMER_PHASE_START &&
        !(event->phase == COFFEE_BOOKOO_TIMER_PHASE_SHOT_START &&
          (event->flags & COFFEE_BOOKOO_TIMER_EVENT_START_READY) != 0))
        return false;
    if (event->phase_boundary_us < owner->shot_start_us ||
        event->phase_at_us < event->phase_boundary_us ||
        event->phase_at_us < owner->status.phase_at_us)
        return false;

    owner->status.phase_boundary_us = event->phase_boundary_us;
    owner->status.phase_at_us = event->phase_at_us;
    owner->status.start_state = COFFEE_BOOKOO_TIMER_COMMAND_QUEUED;
    if (owner->inflight_command == COFFEE_BOOKOO_TIMER_COMMAND_NONE)
        owner->status.state = COFFEE_BOOKOO_TIMER_STATE_QUEUED;
    return true;
}

bool coffee_bookoo_timer_end(coffee_bookoo_timer_owner_t *owner,
    const coffee_bookoo_timer_event_t *event, uint64_t now_us,
    uint64_t timeout_us) {
    if (owner == NULL || !event_valid(event) ||
        event->phase != COFFEE_BOOKOO_TIMER_PHASE_END ||
        !owner->active || !same_shot(owner, event) || owner->ended ||
        event->phase_at_us < owner->status.phase_at_us) return false;
    owner->ended = 1;
    owner->status.machine_end_us = event->phase_at_us;
    if (owner->inflight_command == COFFEE_BOOKOO_TIMER_COMMAND_RESET &&
        owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_QUEUED)
        owner->status.start_state = COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
    if (owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE) return true;
    if (owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_QUEUED)
        owner->status.start_state = COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
    if (owner->start_may_have_reached ||
        owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE ||
        owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN) {
        owner->status.stop_state = COFFEE_BOOKOO_TIMER_COMMAND_QUEUED;
        owner->status.state = COFFEE_BOOKOO_TIMER_STATE_STOP_QUEUED;
        if (owner->deadline_us == 0 && timeout_us != 0 &&
            now_us <= UINT64_MAX - timeout_us)
            owner->deadline_us = now_us + timeout_us;
        return true;
    }
    if (owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_ERROR) {
        command_terminal(owner, COFFEE_BOOKOO_TIMER_STATE_ERROR,
            owner->status.reason, owner->status.transport_status);
    } else {
        command_terminal(owner, COFFEE_BOOKOO_TIMER_STATE_COMPLETE,
            COFFEE_BOOKOO_TIMER_REASON_ENDED_BEFORE_START, 0);
    }
    return true;
}

uint8_t coffee_bookoo_timer_next_command(
    const coffee_bookoo_timer_owner_t *owner) {
    if (owner == NULL || !owner->active ||
        owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE)
        return COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    if (owner->ended) {
        if (owner->status.stop_state == COFFEE_BOOKOO_TIMER_COMMAND_QUEUED)
            return COFFEE_BOOKOO_TIMER_COMMAND_STOP;
        return COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    }
    if (owner->status.reset_state == COFFEE_BOOKOO_TIMER_COMMAND_QUEUED)
        return COFFEE_BOOKOO_TIMER_COMMAND_RESET;
    if (owner->status.reset_state ==
            COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE &&
        owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_QUEUED)
        return COFFEE_BOOKOO_TIMER_COMMAND_START;
    return COFFEE_BOOKOO_TIMER_COMMAND_NONE;
}

bool coffee_bookoo_timer_mark_submitted(coffee_bookoo_timer_owner_t *owner,
    uint8_t command, uint64_t now_us, uint64_t timeout_us) {
    uint8_t *state = owner == NULL ? NULL : command_state(&owner->status,
                                                          command);
    if (owner == NULL || !owner->active || state == NULL ||
        owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE ||
        coffee_bookoo_timer_next_command(owner) != command) return false;
    *state = COFFEE_BOOKOO_TIMER_COMMAND_SUBMITTED;
    owner->inflight_command = command;
    owner->status.last_command = command;
    owner->next_request_id++;
    if (owner->next_request_id == 0) owner->next_request_id = 1;
    owner->status.request_id = owner->next_request_id;
    owner->status.state = command == COFFEE_BOOKOO_TIMER_COMMAND_STOP ?
        COFFEE_BOOKOO_TIMER_STATE_STOP_SUBMITTED :
        COFFEE_BOOKOO_TIMER_STATE_SUBMITTED;
    owner->status.submitted_us = now_us;
    owner->status.completed_us = 0;
    owner->status.transport_status = 0;
    owner->deadline_us = timeout_us != 0 && now_us <= UINT64_MAX - timeout_us ?
        now_us + timeout_us : 0;
    return true;
}

bool coffee_bookoo_timer_complete(coffee_bookoo_timer_owner_t *owner,
    uint8_t command, int32_t transport_status, uint64_t now_us) {
    uint8_t *state = owner == NULL ? NULL : command_state(&owner->status,
                                                          command);
    if (owner == NULL || state == NULL ||
        owner->inflight_command != command || !owner->active) return false;
    *state = transport_status == 0 ?
        COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE :
        (transport_status < 0 ? COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN :
                                COFFEE_BOOKOO_TIMER_COMMAND_ERROR);
    owner->inflight_command = COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    owner->deadline_us = 0;
    owner->status.transport_status = transport_status;
    owner->status.completed_us = now_us;
    if (transport_status < 0) {
        owner->status.reason = COFFEE_BOOKOO_TIMER_REASON_TRANSPORT_ERROR;
        if (command == COFFEE_BOOKOO_TIMER_COMMAND_RESET)
            owner->status.start_state =
                COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
        if (command == COFFEE_BOOKOO_TIMER_COMMAND_START)
            owner->start_may_have_reached = 1;
        if (command == COFFEE_BOOKOO_TIMER_COMMAND_START && owner->ended) {
            owner->status.stop_state = COFFEE_BOOKOO_TIMER_COMMAND_QUEUED;
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_STOP_QUEUED;
            return true;
        }
        if (command == COFFEE_BOOKOO_TIMER_COMMAND_STOP ||
            command == COFFEE_BOOKOO_TIMER_COMMAND_RESET) {
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_UNKNOWN;
            owner->active = 0;
        } else {
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_UNKNOWN;
        }
        return true;
    }
    if (transport_status > 0) {
        if (command == COFFEE_BOOKOO_TIMER_COMMAND_RESET)
            owner->status.start_state =
                COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
        owner->status.reason = COFFEE_BOOKOO_TIMER_REASON_TRANSPORT_ERROR;
        owner->status.state = COFFEE_BOOKOO_TIMER_STATE_ERROR;
        owner->active = 0;
        return true;
    }
    owner->status.reason = COFFEE_BOOKOO_TIMER_REASON_NONE;
    if (command == COFFEE_BOOKOO_TIMER_COMMAND_RESET) {
        if (owner->ended) {
            owner->status.start_state = COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
            command_terminal(owner, COFFEE_BOOKOO_TIMER_STATE_COMPLETE,
                COFFEE_BOOKOO_TIMER_REASON_ENDED_BEFORE_START, 0);
        } else if (owner->status.start_state ==
                   COFFEE_BOOKOO_TIMER_COMMAND_QUEUED) {
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_QUEUED;
        } else {
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_WAITING_FOR_START;
        }
    } else if (command == COFFEE_BOOKOO_TIMER_COMMAND_START) {
        owner->start_may_have_reached = 1;
        if (owner->ended) {
            owner->status.stop_state = COFFEE_BOOKOO_TIMER_COMMAND_QUEUED;
            owner->status.state = COFFEE_BOOKOO_TIMER_STATE_STOP_QUEUED;
        } else {
            owner->status.state =
                COFFEE_BOOKOO_TIMER_STATE_RUNNING_UNCONFIRMED;
        }
    } else {
        command_terminal(owner, COFFEE_BOOKOO_TIMER_STATE_COMPLETE,
            COFFEE_BOOKOO_TIMER_REASON_NONE, 0);
    }
    return true;
}

bool coffee_bookoo_timer_expire(coffee_bookoo_timer_owner_t *owner,
    uint64_t now_us) {
    uint8_t command;
    uint8_t *state;
    if (owner == NULL || !owner->active || owner->deadline_us == 0 ||
        now_us < owner->deadline_us) return false;
    command = owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE ?
        owner->inflight_command : coffee_bookoo_timer_next_command(owner);
    state = command_state(&owner->status, command);
    const bool physical_state_may_have_changed =
        owner->inflight_command != 0 || owner->start_may_have_reached ||
        owner->status.start_state ==
            COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE ||
        owner->status.start_state == COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN;
    if (state != NULL) *state = physical_state_may_have_changed ?
        COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN : COFFEE_BOOKOO_TIMER_COMMAND_ERROR;
    if (command == COFFEE_BOOKOO_TIMER_COMMAND_RESET)
        owner->status.start_state =
            COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
    owner->status.state = physical_state_may_have_changed ?
        COFFEE_BOOKOO_TIMER_STATE_UNKNOWN : COFFEE_BOOKOO_TIMER_STATE_ERROR;
    owner->status.reason = COFFEE_BOOKOO_TIMER_REASON_WRITE_TIMEOUT;
    owner->status.transport_status = -1;
    owner->inflight_command = COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    owner->active = 0;
    owner->deadline_us = 0;
    return true;
}

void coffee_bookoo_timer_connection_lost(
    coffee_bookoo_timer_owner_t *owner, uint32_t connection_generation,
    int32_t transport_status) {
    if (owner == NULL || !owner->active || connection_generation == 0 ||
        owner->status.connection_generation != connection_generation) return;
    if (owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE) {
        uint8_t *state = command_state(&owner->status,
                                       owner->inflight_command);
        if (state != NULL) *state = COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN;
        if (owner->inflight_command == COFFEE_BOOKOO_TIMER_COMMAND_RESET)
            owner->status.start_state =
                COFFEE_BOOKOO_TIMER_COMMAND_NOT_REQUESTED;
    }
    owner->status.state = COFFEE_BOOKOO_TIMER_STATE_UNKNOWN;
    owner->status.reason = COFFEE_BOOKOO_TIMER_REASON_DISCONNECT;
    owner->status.transport_status = transport_status;
    owner->inflight_command = COFFEE_BOOKOO_TIMER_COMMAND_NONE;
    owner->active = 0;
    owner->deadline_us = 0;
}

bool coffee_bookoo_timer_link_matches(
    const coffee_bookoo_timer_owner_t *owner,
    uint32_t connection_generation, uint8_t address_type,
    const uint8_t address[6]) {
    return owner != NULL && owner->active && address != NULL &&
        owner->status.connection_generation == connection_generation &&
        owner->address_type == address_type &&
        memcmp(owner->address, address, sizeof(owner->address)) == 0;
}

bool coffee_bookoo_timer_is_active(
    const coffee_bookoo_timer_owner_t *owner) {
    return owner != NULL && owner->active;
}

bool coffee_bookoo_timer_write_pending(
    const coffee_bookoo_timer_owner_t *owner) {
    return owner != NULL &&
        owner->inflight_command != COFFEE_BOOKOO_TIMER_COMMAND_NONE;
}

uint64_t coffee_bookoo_timer_deadline_us(
    const coffee_bookoo_timer_owner_t *owner) {
    return owner == NULL ? 0 : owner->deadline_us;
}

bool coffee_bookoo_timer_command_payload(uint8_t command, uint8_t out[6]) {
    if (out == NULL || command < COFFEE_BOOKOO_TIMER_COMMAND_RESET ||
        command > COFFEE_BOOKOO_TIMER_COMMAND_STOP) return false;
    out[0] = 0x03;
    out[1] = 0x0a;
    out[2] = command == COFFEE_BOOKOO_TIMER_COMMAND_RESET ? 0x06 :
        command == COFFEE_BOOKOO_TIMER_COMMAND_START ? 0x04 : 0x05;
    out[3] = 0x00;
    out[4] = 0x00;
    out[5] = out[0] ^ out[1] ^ out[2] ^ out[3] ^ out[4];
    return true;
}

const char *coffee_bookoo_timer_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_BOOKOO_TIMER_STATE_QUEUED: return "queued";
        case COFFEE_BOOKOO_TIMER_STATE_SUBMITTED: return "submitted";
        case COFFEE_BOOKOO_TIMER_STATE_RUNNING_UNCONFIRMED:
            return "running_unconfirmed";
        case COFFEE_BOOKOO_TIMER_STATE_STOP_QUEUED: return "stop_queued";
        case COFFEE_BOOKOO_TIMER_STATE_STOP_SUBMITTED:
            return "stop_submitted";
        case COFFEE_BOOKOO_TIMER_STATE_COMPLETE: return "complete";
        case COFFEE_BOOKOO_TIMER_STATE_SKIPPED: return "skipped";
        case COFFEE_BOOKOO_TIMER_STATE_ERROR: return "error";
        case COFFEE_BOOKOO_TIMER_STATE_UNKNOWN: return "unknown";
        case COFFEE_BOOKOO_TIMER_STATE_WAITING_FOR_START:
            return "waiting_for_start";
        default: return "none";
    }
}

const char *coffee_bookoo_timer_command_state_name(uint8_t state) {
    switch (state) {
        case COFFEE_BOOKOO_TIMER_COMMAND_QUEUED: return "queued";
        case COFFEE_BOOKOO_TIMER_COMMAND_SUBMITTED: return "submitted";
        case COFFEE_BOOKOO_TIMER_COMMAND_TRANSPORT_COMPLETE:
            return "transport_complete";
        case COFFEE_BOOKOO_TIMER_COMMAND_ERROR: return "error";
        case COFFEE_BOOKOO_TIMER_COMMAND_UNKNOWN: return "unknown";
        default: return "not_requested";
    }
}

const char *coffee_bookoo_timer_command_name(uint8_t command) {
    switch (command) {
        case COFFEE_BOOKOO_TIMER_COMMAND_RESET: return "reset";
        case COFFEE_BOOKOO_TIMER_COMMAND_START: return "start";
        case COFFEE_BOOKOO_TIMER_COMMAND_STOP: return "stop";
        default: return "none";
    }
}

const char *coffee_bookoo_timer_reason_name(uint8_t reason) {
    switch (reason) {
        case COFFEE_BOOKOO_TIMER_REASON_OWNER_NOT_READY:
            return "owner_not_ready";
        case COFFEE_BOOKOO_TIMER_REASON_LATE_CONNECTION:
            return "late_connection";
        case COFFEE_BOOKOO_TIMER_REASON_EVENT_QUEUE_FULL:
            return "event_queue_full";
        case COFFEE_BOOKOO_TIMER_REASON_INVALID_EVENT:
            return "invalid_event";
        case COFFEE_BOOKOO_TIMER_REASON_ENDED_BEFORE_START:
            return "ended_before_start";
        case COFFEE_BOOKOO_TIMER_REASON_TRANSPORT_ERROR:
            return "transport_error";
        case COFFEE_BOOKOO_TIMER_REASON_DISCONNECT: return "disconnect";
        case COFFEE_BOOKOO_TIMER_REASON_WRITE_TIMEOUT:
            return "write_timeout";
        case COFFEE_BOOKOO_TIMER_REASON_CONNECTION_CHANGED:
            return "connection_changed";
        default: return "none";
    }
}
