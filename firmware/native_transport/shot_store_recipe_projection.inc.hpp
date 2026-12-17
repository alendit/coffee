// Reads that return a full recipe supply the joined recipe (r) and revision (rr).
// The caller chooses the revision in its JOIN or WHERE clause.
#define COFFEE_RECIPE_FIELDS \
    "r.id,rr.revision,rr.name,rr.coffee_kind,rr.coffee_beans," \
    "r.is_unspecified,r.archived,rr.coffee_weight_g,rr.grind_number," \
    "rr.grind_letter,rr.target_time_s,rr.target_output_g," \
    "rr.target_temperature_c,rr.pump_strength_percent," \
    "rr.preinfusion_enabled,rr.preinfusion_start_percent," \
    "rr.preinfusion_target_pressure_mbar,rr.bloom_duration_s," \
    "rr.profile_kind,rr.stage_count,rr.pressurized_bloom_duration_s"
