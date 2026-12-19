extern "C" bool coffee_data_plane_set_target_profile(float temperature_c) {
    portENTER_CRITICAL(&s_lock);
    const bool ok = coffee_target_profile(temperature_c, false, nullptr);
    portEXIT_CRITICAL(&s_lock);
    return ok;
}

extern "C" bool coffee_data_plane_set_steam_target_profile(float temperature_c) {
    portENTER_CRITICAL(&s_lock);
    const bool ok = coffee_target_profile(temperature_c, true, &s_snapshot.steam_target_temperature_c);
    portEXIT_CRITICAL(&s_lock);
    return ok;
}

extern "C" uint32_t coffee_data_plane_set_target(float temperature_c) {
    uint8_t *retired = nullptr;
    portENTER_CRITICAL(&s_lock);
    const uint32_t id = coffee_target_begin(temperature_c, coffee_data_plane_started(), &retired);
    portEXIT_CRITICAL(&s_lock);
    if (retired != nullptr) heap_caps_free(retired);
    return id;
}
