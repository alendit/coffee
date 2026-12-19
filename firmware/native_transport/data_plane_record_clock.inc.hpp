extern "C" void coffee_record_random(uint8_t *bytes) { esp_fill_random(bytes, 16); }

extern "C" uint64_t coffee_record_clock() { return now_us(); }

extern "C" bool coffee_record_wall(int64_t *seconds, int32_t *micros) {
    struct timeval wall = {};
    if (gettimeofday(&wall, nullptr) != 0) return false;
    *seconds = wall.tv_sec;
    *micros = wall.tv_usec;
    return true;
}
