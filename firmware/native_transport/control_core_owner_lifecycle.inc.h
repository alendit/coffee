static void steam_water_clear(coffee_control_steam_water_t *water) {
    uint32_t generation = water->generation + 1U;
    if (generation == 0) generation = 1U;
    memset(water, 0, sizeof(*water));
    water->generation = generation;
}

static void steam_water_expire_if_due(coffee_control_core_t *core,
                                      uint64_t now_us) {
    if (core->steam_water.active && now_us >= core->steam_water.lease_expires_us)
        steam_water_clear(&core->steam_water);
}

bool coffee_control_steam_water_mode_update(coffee_control_core_t *core,
    bool active, uint64_t now_us) {
    if (core == NULL || now_us == 0) return false;
    (void)session_live(core, now_us);
    service_expire_owners(core, now_us);
    steam_water_expire_if_due(core, now_us);
    if (!active) {
        if (core->steam_water.active || core->steam_water.water_held)
            steam_water_clear(&core->steam_water);
        return false;
    }
    if (core->preinfusion.active) return false;
    if (!core->steam_water.active) {
        uint8_t masks[COFFEE_TRANSPORT_PORTS]
                     [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
        masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x20U;
        masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x30U;
        if (steam_water_owner_conflict(core, masks)) return false;
        coffee_control_steam_water_t *water = &core->steam_water;
        uint32_t generation = water->generation + 1U;
        if (generation == 0) generation = 1U;
        memset(water, 0, sizeof(*water));
        water->generation = generation;
        if (!steam_water_descriptor_from_builtin(
                COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                &water->descriptors[COFFEE_DIR_GICAR_TO_LCC]) ||
            !steam_water_descriptor_from_builtin(
                COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                &water->descriptors[COFFEE_DIR_LCC_TO_GICAR])) {
            steam_water_clear(water);
            return false;
        }
        const coffee_control_plan_t *plan =
            &core->banks[core->active_bank].plan;
        for (unsigned direction = 0; direction < COFFEE_TRANSPORT_PORTS;
             ++direction) {
            if (plan->enabled[direction] &&
                !descriptor_equal(&plan->descriptors[direction],
                                  &water->descriptors[direction])) {
                steam_water_clear(water);
                return false;
            }
            for (unsigned owner_index = 0;
                 owner_index < COFFEE_CONTROL_MAX_OWNERS; ++owner_index) {
                const coffee_control_owner_t *owner =
                    &core->owners[owner_index];
                if (owner->active && owner->enabled[direction] &&
                    !descriptor_equal(&owner->descriptors[direction],
                                      &water->descriptors[direction])) {
                    steam_water_clear(water);
                    return false;
                }
            }
        }
        memcpy(water->masks, masks, sizeof(water->masks));
        water->active = true;
    }
    core->steam_water.lease_expires_us = now_us +
        COFFEE_CONTROL_STEAM_WATER_LEASE_US;
    return true;
}

static bool preinfusion_identity_matches(
    const coffee_control_preinfusion_t *preinfusion, const char *shot_id,
    uint32_t generation) {
    return preinfusion != NULL &&
        (preinfusion->active || preinfusion->stop_pending) && shot_id != NULL &&
        generation != 0 && preinfusion->generation == generation &&
        strcmp(preinfusion->shot_id, shot_id) == 0;
}

coffee_control_result_t coffee_control_preinfusion_update(
    coffee_control_core_t *core, const char *shot_id, uint32_t generation,
    uint32_t path_owner_id, bool active, bool pump_enabled, uint64_t now_us) {
    const size_t shot_id_length = bounded_length(shot_id,
        COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES);
    if (core == NULL || now_us == 0 || generation == 0 ||
        shot_id == NULL || shot_id_length == 0 ||
        shot_id_length >= COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES)
        return COFFEE_CONTROL_ERR_INVALID;
    if (!active) {
        if (!core->preinfusion.active &&
            !core->preinfusion.stop_pending) return COFFEE_CONTROL_OK;
        if (!preinfusion_identity_matches(&core->preinfusion, shot_id,
                                           generation))
            return COFFEE_CONTROL_ERR_SESSION;
        memset(&core->preinfusion, 0, sizeof(core->preinfusion));
        return COFFEE_CONTROL_OK;
    }
    if (core->preinfusion.active &&
        !preinfusion_identity_matches(&core->preinfusion, shot_id,
                                     generation))
        return COFFEE_CONTROL_ERR_BUSY;
    if (core->preinfusion.active &&
        core->preinfusion.path_owner_id != path_owner_id)
        return COFFEE_CONTROL_ERR_BUSY;
    if (core->preinfusion.stop_latched &&
        core->preinfusion.generation == generation &&
        strcmp(core->preinfusion.shot_id, shot_id) == 0)
        return COFFEE_CONTROL_ERR_BUSY;
    if (core->steam_water.active) return COFFEE_CONTROL_ERR_BUSY;

    if (path_owner_id != 0) {
        int owner_index = service_owner_index(core, path_owner_id);
        if (owner_index < 0 ||
            !core->owners[owner_index].enabled[COFFEE_DIR_LCC_TO_GICAR] ||
            (core->owners[owner_index].masks[COFFEE_DIR_LCC_TO_GICAR][2] &
                0x30U) != 0x30U) return COFFEE_CONTROL_ERR_SESSION;
    }

    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x30U;
    if (preinfusion_owner_conflict(core, masks, path_owner_id))
        return COFFEE_CONTROL_ERR_BUSY;
    coffee_control_preinfusion_t *preinfusion = &core->preinfusion;
    if (!preinfusion->active) {
        memset(preinfusion, 0, sizeof(*preinfusion));
        if (!steam_water_descriptor_from_builtin(
                COFFEE_BUILTIN_FRAME_LCC_COMMAND,
                &preinfusion->descriptors[COFFEE_DIR_LCC_TO_GICAR]) ||
            !steam_water_descriptor_from_builtin(
                COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                &preinfusion->descriptors[COFFEE_DIR_GICAR_TO_LCC])) {
            memset(preinfusion, 0, sizeof(*preinfusion));
            return COFFEE_CONTROL_ERR_PROFILE;
        }
        memcpy(preinfusion->shot_id, shot_id, shot_id_length + 1U);
        preinfusion->generation = generation;
        preinfusion->path_owner_id = path_owner_id;
        preinfusion->enabled[COFFEE_DIR_LCC_TO_GICAR] = true;
        preinfusion->active = true;
    }
    preinfusion->pump_enabled = pump_enabled;
    return COFFEE_CONTROL_OK;
}

coffee_control_result_t coffee_control_preinfusion_stop_request(
    coffee_control_core_t *core, const char *shot_id, uint32_t generation,
    uint64_t now_us) {
    const size_t shot_id_length = bounded_length(shot_id,
        COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES);
    if (core == NULL || now_us == 0 || generation == 0 || shot_id == NULL ||
        shot_id_length == 0 ||
        shot_id_length >= COFFEE_CONTROL_AUTO_STOP_SHOT_ID_BYTES)
        return COFFEE_CONTROL_ERR_INVALID;
    coffee_control_preinfusion_t *preinfusion = &core->preinfusion;
    if (preinfusion->active || preinfusion->stop_pending) {
        if (!preinfusion_identity_matches(preinfusion, shot_id, generation) ||
            preinfusion->stop_pending || preinfusion->stop_attempted)
            return COFFEE_CONTROL_ERR_INVALID;
    } else {
        if (preinfusion->stop_latched &&
            preinfusion->generation == generation &&
            strcmp(preinfusion->shot_id, shot_id) == 0)
            return COFFEE_CONTROL_ERR_INVALID;
        memset(preinfusion, 0, sizeof(*preinfusion));
        memcpy(preinfusion->shot_id, shot_id, shot_id_length + 1U);
        preinfusion->generation = generation;
        if (!steam_water_descriptor_from_builtin(
                COFFEE_BUILTIN_FRAME_GICAR_REPLY,
                &preinfusion->descriptors[COFFEE_DIR_GICAR_TO_LCC])) {
            memset(preinfusion, 0, sizeof(*preinfusion));
            return COFFEE_CONTROL_ERR_PROFILE;
        }
    }
    if (preinfusion->path_owner_id != 0) {
        // The request owner stops native brewing. Never inject a stock toggle.
        preinfusion->pump_enabled = false;
        return COFFEE_CONTROL_OK;
    }
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08U;
    if (steam_water_owner_conflict(core, masks)) {
        preinfusion->stop_attempted = true;
        return COFFEE_CONTROL_ERR_BUSY;
    }
    if (preinfusion->descriptors[COFFEE_DIR_GICAR_TO_LCC].length == 0 &&
        !steam_water_descriptor_from_builtin(
            COFFEE_BUILTIN_FRAME_GICAR_REPLY,
            &preinfusion->descriptors[COFFEE_DIR_GICAR_TO_LCC]))
        return COFFEE_CONTROL_ERR_PROFILE;
    preinfusion->enabled[COFFEE_DIR_GICAR_TO_LCC] = true;
    preinfusion->stop_pending = true;
    return COFFEE_CONTROL_OK;
}

static void service_remove_owner(coffee_control_core_t *core, unsigned index) {
    if (index >= COFFEE_CONTROL_MAX_OWNERS) return;
    memset(&core->owners[index], 0, sizeof(core->owners[index]));
    service_rebuild_descriptors(core);
}

static void service_expire_owners(coffee_control_core_t *core,
                                  uint64_t now_us) {
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++) {
        if (core->owners[i].active &&
            now_us >= core->owners[i].lease_expires_us) {
            service_remove_owner(core, i);
        }
    }
}
