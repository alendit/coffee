

struct TemperatureDisplayProfile {
    float effective_target_c;
    float display_offset_c;
    bool steam_active;
};

TemperatureDisplayProfile temperature_display_profile(float configured_target_c,
                                                        float steam_target_c,
                                                        bool mode_known,
                                                        bool steam_mode) {
    TemperatureDisplayProfile profile = {};
    profile.steam_active = coffee_temperature_profile(configured_target_c,
        steam_target_c, mode_known, steam_mode, &profile.effective_target_c,
        &profile.display_offset_c);
    return profile;
}
