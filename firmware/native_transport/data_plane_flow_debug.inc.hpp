namespace {

static void flow_debug_snapshot_fill(
    coffee_pump_flow_debug_snapshot_t *snapshot, const char *shot_id,
    uint32_t flow_revision, uint32_t model_revision, uint64_t shot_start_us,
    uint64_t captured_us, const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *posterior) {
    if (snapshot == nullptr) return;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->format_version = COFFEE_PUMP_FLOW_DEBUG_FORMAT_VERSION;
    coffee_text_copy(snapshot->runtime_id, sizeof(snapshot->runtime_id),
        s_runtime_id);
    coffee_text_copy(snapshot->shot_id, sizeof(snapshot->shot_id),
        shot_id == nullptr ? "" : shot_id);
    coffee_text_copy(snapshot->recipe_id, sizeof(snapshot->recipe_id),
        s_recipes.live_valid ? s_recipes.live.recipe.id : "");
    snapshot->recipe_revision = s_recipes.live_valid ?
        s_recipes.live.recipe.revision : 0U;
    snapshot->flow_revision = flow_revision;
    snapshot->model_revision = model_revision;
    snapshot->shot_start_us = shot_start_us;
    snapshot->captured_us = captured_us;
    if (settings != nullptr) snapshot->settings = *settings;
    if (model != nullptr) snapshot->model = *model;
    if (posterior != nullptr) snapshot->posterior = *posterior;
    if (settings != nullptr && settings->enabled) snapshot->flags |= 1U;
    if (posterior != nullptr && posterior->valid) snapshot->flags |= 2U;
}

static void flow_debug_capture_begin(BrewPumpDecisionScratch *state,
    const coffee_pump_strength_state_t *pump,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *posterior,
    uint32_t model_revision, uint64_t shot_start_us, uint64_t now) {
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (state == nullptr || pump == nullptr ||
        !__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE) ||
        slots == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (!__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE) ||
        slots == nullptr) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    int8_t selected = -1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT; ++index) {
        if (slots[index].state ==
                COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE) {
            selected = static_cast<int8_t>(index);
            break;
        }
    }
    if (selected < 0) {
        if (s_pump_flow_debug_dropped_shots != UINT32_MAX)
            ++s_pump_flow_debug_dropped_shots;
        state->flow_debug_slot_index = -1;
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    coffee_pump_flow_debug_slot_t &slot =
        slots[static_cast<uint8_t>(selected)];
    slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE;
    slot.end_snapshot_valid = 0U;
    slot.next_sequence = 1U;
    slot.decision_count = 0U;
    slot.command_count = 0U;
    slot.pending_commands = 0U;
    slot.dropped_decisions = 0U;
    slot.dropped_commands = 0U;
    flow_debug_snapshot_fill(&slot.start_snapshot, pump->shot_id,
        pump->flow_shot_revision, model_revision, shot_start_us, now,
        &pump->flow.settings, model, posterior);
    slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE;
    state->flow_debug_slot_index = selected;
    portEXIT_CRITICAL(&s_lock);
}

static void flow_debug_capture_finish(BrewPumpDecisionScratch *state,
    const char *ended_shot_id, uint32_t flow_revision,
    uint32_t model_revision, uint64_t shot_start_us, uint64_t now,
    const coffee_pump_flow_settings_t *settings,
    const coffee_pump_flow_model_t *model,
    const coffee_pump_flow_learning_state_t *posterior) {
    if (state == nullptr) return;
    const int8_t selected = state->flow_debug_slot_index;
    state->flow_debug_slot_index = -1;
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (selected < 0 || selected >= static_cast<int8_t>(
            COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT) ||
        slots == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots == nullptr) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    coffee_pump_flow_debug_slot_t &slot =
        slots[static_cast<uint8_t>(selected)];
    if (slot.state == COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE &&
        strcmp(slot.start_snapshot.shot_id,
               ended_shot_id == nullptr ? "" : ended_shot_id) == 0) {
        flow_debug_snapshot_fill(&slot.end_snapshot, ended_shot_id,
            flow_revision, model_revision, shot_start_us, now, settings,
            model, posterior);
        slot.end_snapshot_valid = 1U;
        if (__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE))
            slot.state = slot.pending_commands == 0U ?
                COFFEE_PUMP_FLOW_DEBUG_SLOT_READY :
                COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING;
        else {
            slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_FREE;
            if (s_pump_flow_debug_dropped_shots != UINT32_MAX)
                ++s_pump_flow_debug_dropped_shots;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static void flow_debug_capture_decision(
    int8_t slot_index, const coffee_pump_flow_debug_decision_t *record,
    const char *shot_id) {
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (record == nullptr ||
        !__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE) ||
        slots == nullptr || slot_index < 0 ||
        slot_index >= static_cast<int8_t>(
            COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT)) return;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots == nullptr) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    coffee_pump_flow_debug_slot_t &slot =
        slots[static_cast<uint8_t>(slot_index)];
    if (__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE) &&
        slot.state == COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE &&
        strcmp(slot.start_snapshot.shot_id, shot_id) == 0) {
        if (slot.decision_count < COFFEE_PUMP_FLOW_DEBUG_DECISIONS_PER_SLOT) {
            coffee_pump_flow_debug_decision_t value = *record;
            const uint32_t captured_updates = slot.decision_count == 0U ?
                slot.start_snapshot.posterior.independent_observations :
                slot.decisions[slot.decision_count - 1U].independent_observations;
            if (value.independent_observations > captured_updates)
                value.flags |= COFFEE_PUMP_FLOW_DEBUG_LEARNER_UPDATED;
            value.sequence = slot.next_sequence++;
            slot.decisions[slot.decision_count++] = value;
        } else {
            ++slot.dropped_decisions;
            if (s_pump_flow_debug_dropped_decisions != UINT32_MAX)
                ++s_pump_flow_debug_dropped_decisions;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static void flow_debug_capture_command(
    const coffee_pump_flow_debug_command_t *record, const char *shot_id) {
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (record == nullptr || slots == nullptr || shot_id == nullptr ||
        shot_id[0] == '\0') return;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots == nullptr) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT; ++index) {
        coffee_pump_flow_debug_slot_t &slot = slots[index];
        if ((slot.state != COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE &&
             slot.state != COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING) ||
            strcmp(slot.start_snapshot.shot_id, shot_id) != 0) continue;
        if (__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE) &&
            slot.command_count < COFFEE_PUMP_FLOW_DEBUG_COMMANDS_PER_SLOT) {
            coffee_pump_flow_debug_command_t value = *record;
            value.sequence = slot.next_sequence++;
            slot.commands[slot.command_count++] = value;
        } else if (slot.dropped_commands != UINT32_MAX) {
            ++slot.dropped_commands;
            if (s_pump_flow_debug_dropped_commands != UINT32_MAX)
                ++s_pump_flow_debug_dropped_commands;
        }
        if (slot.pending_commands != 0U) --slot.pending_commands;
        if (slot.state == COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING &&
            slot.pending_commands == 0U)
            slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_READY;
        break;
    }
    portEXIT_CRITICAL(&s_lock);
}

static bool flow_debug_capture_command_reserve(const char *shot_id) {
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots == nullptr || shot_id == nullptr || shot_id[0] == '\0' ||
        !__atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE))
        return false;
    bool reserved = false;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots != nullptr &&
        __atomic_load_n(&s_pump_flow_debug_enabled, __ATOMIC_ACQUIRE)) {
        for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT;
             ++index) {
            coffee_pump_flow_debug_slot_t &slot = slots[index];
            if (slot.state != COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE ||
                strcmp(slot.start_snapshot.shot_id, shot_id) != 0) continue;
            if (slot.pending_commands != UINT32_MAX) {
                ++slot.pending_commands;
                reserved = true;
            }
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return reserved;
}

static void flow_debug_capture_command_cancel(const char *shot_id) {
    coffee_pump_flow_debug_slot_t *slots =
        __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots == nullptr || shot_id == nullptr || shot_id[0] == '\0') return;
    portENTER_CRITICAL(&s_lock);
    slots = __atomic_load_n(&s_pump_flow_debug_slots, __ATOMIC_ACQUIRE);
    if (slots != nullptr) {
        for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_DEBUG_SLOT_COUNT;
             ++index) {
            coffee_pump_flow_debug_slot_t &slot = slots[index];
            if ((slot.state != COFFEE_PUMP_FLOW_DEBUG_SLOT_ACTIVE &&
                 slot.state != COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING) ||
                strcmp(slot.start_snapshot.shot_id, shot_id) != 0) continue;
            if (slot.pending_commands != 0U) --slot.pending_commands;
            if (slot.state == COFFEE_PUMP_FLOW_DEBUG_SLOT_ENDING &&
                slot.pending_commands == 0U)
                slot.state = COFFEE_PUMP_FLOW_DEBUG_SLOT_READY;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

}  // namespace
