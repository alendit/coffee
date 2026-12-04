

int16_t display_temperature_tenths(float value) {
    return isfinite(value) ? static_cast<int16_t>(lrintf(value * 10.0f)) :
                             kNoGraphPoint;
}

bool display_snapshot_changed(const coffee_machine_snapshot_t &before,
                              const coffee_machine_snapshot_t &after) {
    if (display_temperature_tenths(before.temperature_c) !=
            display_temperature_tenths(after.temperature_c) ||
        display_temperature_tenths(before.target_temperature_c) !=
            display_temperature_tenths(after.target_temperature_c) ||
        display_temperature_tenths(before.steam_target_temperature_c) !=
            display_temperature_tenths(after.steam_target_temperature_c) ||
        display_temperature_tenths(before.effective_target_temperature_c) !=
            display_temperature_tenths(after.effective_target_temperature_c) ||
        before.steam_mode != after.steam_mode ||
        before.steam_mode_known != after.steam_mode_known ||
        before.steam_mode_source != after.steam_mode_source ||
        before.display_geometry_generation !=
            after.display_geometry_generation ||
        before.heater_percent != after.heater_percent ||
        before.timer_state != after.timer_state ||
        before.timer_seconds != after.timer_seconds ||
        before.cleaning_flush_count != after.cleaning_flush_count ||
        before.cleaning_flush_count_uncertain !=
            after.cleaning_flush_count_uncertain ||
        before.graph_count != after.graph_count) {
        return true;
    }
    return memcmp(before.graph_tenths, after.graph_tenths,
                  after.graph_count * sizeof(after.graph_tenths[0])) != 0 ||
           memcmp(before.heater_graph_percent, after.heater_graph_percent,
                  after.graph_count * sizeof(after.heater_graph_percent[0])) != 0;
}