extern "C" void coffee_record_random(uint8_t *bytes) { esp_fill_random(bytes, 16); }

// Synchronous copies under the same lock as the recipe snapshot.
extern "C" void coffee_record_identity(coffee_shot_start_t *start) {
    coffee_text_copy(start->runtime_id, sizeof(start->runtime_id), s_runtime_id);
    coffee_text_copy(start->firmware_revision, sizeof(start->firmware_revision),
                     s_firmware_revision);
    coffee_text_copy(start->profile_revision, sizeof(start->profile_revision),
                     s_profile_revision);
}

extern "C" uint64_t coffee_record_clock() { return now_us(); }

extern "C" bool coffee_record_wall(int64_t *seconds, int32_t *micros) {
    struct timeval wall = {};
    if (gettimeofday(&wall, nullptr) != 0) return false;
    *seconds = wall.tv_sec;
    *micros = wall.tv_usec;
    return true;
}
