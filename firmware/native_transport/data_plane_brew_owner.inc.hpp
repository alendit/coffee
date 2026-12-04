static BrewPumpDecisionScratch *s_brew_pump_decision = nullptr;

bool create_brew_pump_decision_scratch() {
    void *storage = heap_caps_malloc(sizeof(BrewPumpDecisionScratch),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (storage == nullptr) return false;
    s_brew_pump_decision = new (storage) BrewPumpDecisionScratch{};
    return true;
}

void destroy_brew_pump_decision_scratch() {
    if (s_brew_pump_decision == nullptr) return;
    s_brew_pump_decision->~BrewPumpDecisionScratch();
    heap_caps_free(s_brew_pump_decision);
    s_brew_pump_decision = nullptr;
}
