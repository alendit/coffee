

struct TemperatureDisplayProfile {
    float effective_target_c;
    float display_offset_c;
    bool steam_active;
};

TemperatureDisplayProfile temperature_display_profile(float configured_target_c,
                                                        float steam_target_c,
                                                        bool mode_known,
                                                        bool steam_mode) {
    const bool steam_active = mode_known && steam_mode;
    return {steam_active ? steam_target_c : configured_target_c,
            steam_active ? 0.0f : 10.0f,
            steam_active};
}

TemperatureDisplayProfile temperature_display_profile(float configured_target_c,
                                                        bool mode_known,
                                                        bool steam_mode) {
    return temperature_display_profile(configured_target_c, 140.0f,
                                       mode_known, steam_mode);
}