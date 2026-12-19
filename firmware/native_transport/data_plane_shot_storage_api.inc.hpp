extern "C" bool coffee_log_available() { return s_log_queue != nullptr; }
extern "C" bool coffee_log_send(const coffee_log_request_t *request) {
    return xQueueSend(s_log_queue, request, 0) == pdTRUE;
}
extern "C" bool coffee_log_receive(coffee_log_request_t *request) {
    return s_log_queue && xQueueReceive(s_log_queue, request, 0) == pdTRUE;
}

extern "C" bool coffee_query_available() { return s_shot_job_queue != nullptr; }

extern "C" bool coffee_query_send(const coffee_shot_request_t *request) {
    return xQueueSend(s_shot_job_queue, request, 0) == pdTRUE;
}
