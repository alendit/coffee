extern "C" bool coffee_data_plane_set_target_profile(float temperature_c) {
    if (!isfinite(temperature_c) || temperature_c < 0.0f ||
        temperature_c > 150.0f) return false;
    const int16_t tenths = static_cast<int16_t>(lrintf(temperature_c * 10.0f));
    portENTER_CRITICAL(&s_lock);
    s_target_c = static_cast<float>(tenths) / 10.0f;
    s_target_profile_configured = true;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" bool coffee_data_plane_set_steam_target_profile(
    float temperature_c) {
    if (!isfinite(temperature_c) || temperature_c < 0.0f ||
        temperature_c > 150.0f) return false;
    const int16_t tenths = static_cast<int16_t>(lrintf(temperature_c * 10.0f));
    portENTER_CRITICAL(&s_lock);
    s_steam_target_c = static_cast<float>(tenths) / 10.0f;
    s_snapshot.steam_target_temperature_c = s_steam_target_c;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

extern "C" uint32_t coffee_data_plane_set_target(float temperature_c) {
    if (!isfinite(temperature_c) || temperature_c < 0.0f ||
        temperature_c > 150.0f) {
        return 0;
    }
    const int16_t tenths = static_cast<int16_t>(lrintf(temperature_c * 10.0f));
    // Python persists settings separately. Publish its native mirror and the
    // corresponding completed receipt together; no configuration worker is
    // required for this acknowledgement.
    uint8_t *retired_payload = nullptr;
    portENTER_CRITICAL(&s_lock);
    if (!s_started) {
        portEXIT_CRITICAL(&s_lock);
        return 0;
    }
    coffee_data_job_slot_t *job = new_job_locked(
        1, 2, &retired_payload);
    job->target_tenths = tenths;
    s_target_c = static_cast<float>(tenths) / 10.0f;
    s_target_profile_configured = true;
    const uint32_t id = job->id;
    portEXIT_CRITICAL(&s_lock);
    if (retired_payload != nullptr) heap_caps_free(retired_payload);
    return id;
}
