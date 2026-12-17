// Apply the detached publication before waking the UI. The storage
// task owns the arena through completion, including the payload copy.
__attribute__((noinline))
void process_shot_request(ShotStorage &storage, const coffee_shot_request_t &request) {
    coffee_query_reply_t reply = {};
    const int rc = coffee_db_query(&storage.db, &request, &storage.query,
        sizeof(storage.query), storage.json, kShotJobJsonBytes, &reply);
    if (rc != SQLITE_OK) {
        const char *error = rc == -1 ? "shot database is unavailable" :
            storage.db.error[0] ? storage.db.error : "shot storage operation failed";
        if (reply.publication == COFFEE_QUERY_STOP) set_stop_learning_error(error);
        if (reply.publication == COFFEE_QUERY_TEMPERATURE) set_temperature_learning_error(error);
        set_job(request.job_id, 3, error);
        if (reply.retry_at_us) {
            set_shot_store_health(2, error);
            storage.retry_at_us = reply.retry_at_us;
        }
    } else {
        auto &q = storage.query;
        switch (reply.publication) {
            case COFFEE_QUERY_RECIPE:
                publish_selected_recipe(q.selection.recipe, q.selection.program);
                break;
            case COFFEE_QUERY_STOP:
                finish_stop_learning_request(&q.stop_learning, true, nullptr);
                break;
            case COFFEE_QUERY_TEMPERATURE:
                finish_temperature_learning_request(&q.temperature_learning, true, true, nullptr);
                break;
        }
        complete_json_job(request.job_id, storage.json, reply.length,
            reply.next_offset, reply.eof != 0, reply.queue_us, reply.sqlite_us,
            reply.json_us, reply.capacity);
    }
    coffee_data_plane_control_owner_wake_ui();
}
