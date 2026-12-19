// Appended only to the baseline control_core.c in the parity workspace.
#include "control_probe.h"

control_probe_t upstream_control_inspect(const coffee_control_core_t *c) {
    control_probe_t view = {0};
    view.lease_expires_us = c->session.lease_expires_us;
    for (unsigned i = 0; i < 8; ++i)
        if (c->owners[i].active) view.owner_expiry[i] = c->owners[i].lease_expires_us;
    const coffee_control_program_t *p = &c->owners[0].programs[0];
    if (p->active && p->kind == COFFEE_CONTROL_PROGRAM_WINDOW)
        view.window_origin = p->data.window.origin_us;
    view.session_active = c->session.active;
    view.expired = c->session.expired;
    view.service_session = c->session.service_session;
    view.service_mode = c->service_mode;
    view.service_generation = c->service_generation;
    view.malformed = c->framers[0].malformed;
    view.hold_expired = c->framers[0].hold_expired;
    view.buffered = c->framers[0].candidate.count;
    view.validated = c->validated_frames[0];
    view.pending_count = c->pending_service[0].count;
    view.pending_valid = c->pending_service[0].valid;
    view.injection_pending = c->injections[0].pending;
    view.injection_state = c->injections[0].state;
    view.enqueued = c->injections[0].enqueued;
    view.injection_error = c->injections[0].error;
    view.observation_lost = c->observation_lost;
    view.observation_count = c->observation_count;
    view.frame_sequence = c->frame_sequence;
    view.consumed_id_count = c->consumed_id_count;
    view.last_rule = c->consumed_ids[63].rule_id;
    view.rule_id = c->banks[c->active_bank].plan.rules[0][0].id;
    view.applied_count = c->banks[c->active_bank].plan.rules[0][0].applied_count;
    view.prime_active = c->startup_prime.active;
    view.prime_programmed = c->startup_prime.programmed;
    view.off_pending = c->startup_prime.safe_off_pending;
    view.forwarded = c->startup_prime.last_forwarded_valid;
    view.last_path = c->startup_prime.last_forwarded[2];
    view.water_active = c->steam_water.active;
    view.preinfusion_active = c->preinfusion.active;
    view.pump_enabled = c->preinfusion.pump_enabled;
    view.stop_pending = c->preinfusion.stop_pending;
    view.path_seen = c->preinfusion.original_path_seen;
    view.preinfusion_generation = c->preinfusion.generation;
    view.incoming_buffered = c->framers[1].candidate.count;
    view.incoming_malformed = c->framers[1].malformed;
    view.incoming_validated = c->validated_frames[1];
    view.faults = c->executor_faults;
    view.incoming_expired = c->framers[1].hold_expired;
    return view;
}
