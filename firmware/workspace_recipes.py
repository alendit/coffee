"""Published recipe and shot recording workspace areas."""

try:
    from .workspace_framework import PublishedArea
except ImportError:
    from workspace_framework import PublishedArea


def build_recipe_shot_areas(native):
    """Build recipe and shot areas bound to this runtime's native owner."""
    recipes = PublishedArea(
        "recipes", "Shot recipes",
        "Revisioned recipe snapshots used when a machine shot starts. Script-authored profiles compile into native-owned plans for the next selected revision.",
        operations={
            "selected": {"signature": "()", "summary":
                         "Read the prepared committed recipe selection.",
                         "callable": native.recipe_selected},
            "page": {"signature": "(offset=0, limit=8, include_archived=False)",
                     "summary": "Queue a bounded recipe page read.",
                     "callable": native.recipe_page},
            "detail": {"signature": "(recipe_id, revision=0)",
                       "summary": "Queue an exact or current recipe revision read.",
                       "callable": native.recipe_detail},
            "create": {"signature": "(recipe_id, name, coffee_kind, coffee_beans, coffee_weight_g, grind_number, grind_letter, target_time_s, target_output_g, target_temperature_c=None, pump_strength_percent=100, preinfusion_enabled=False, preinfusion_start_percent=30, preinfusion_target_pressure_mbar=3000, bloom_duration_s=5.0, pressurized_bloom_duration_s=0.0)",
                       "summary": "Queue an ordinary recipe creation using caller-supplied identity.",
                       "callable": native.recipe_create},
            "revise": {"signature": "(recipe_id, expected_revision, name, coffee_kind, coffee_beans, coffee_weight_g, grind_number, grind_letter, target_time_s, target_output_g, target_temperature_c=None, pump_strength_percent=100, preinfusion_enabled=False, preinfusion_start_percent=30, preinfusion_target_pressure_mbar=3000, bloom_duration_s=5.0, pressurized_bloom_duration_s=0.0)",
                       "summary": "Queue a compare-and-revise operation that preserves prior revisions.",
                       "callable": native.recipe_revise},
            "profile_save": {"signature": "(recipe_id, revision, name, coffee_weight_g, target_output_g, target_time_s, target_temperature_c, profile)",
                             "summary": "Compile a script-authored staged profile and queue a normal recipe create or compare-and-revise operation.",
                             "callable": getattr(native, "recipe_profile_save", None)},
            "archive": {"signature": "(recipe_id, expected_revision)",
                        "summary": "Queue an archive operation without deleting history.",
                        "callable": native.recipe_archive},
            "select": {"signature": "(recipe_id, revision)",
                       "summary": "Queue a committed selection for future shot starts.",
                       "callable": native.recipe_select},
            "job": {"signature": "(job_id)", "summary":
                    "Read a recipe operation receipt and decoded result.",
                    "callable": native.shot_job},
        },
        examples=[
            "workspace.area('recipes').selected()",
            "job = workspace.area('recipes').create('espresso-a', 'Morning', 'espresso', 'House blend', 18, 9, 'E', 28, 36, 94, 100, True, 30, 3000, 5.0)",
            "workspace.area('recipes').job(job['job_id'])",
            """def pressure_bloom(pressure_bar=3.0, bloom_s=4.0):
    return {
        'origin': 'workspace-script',
        'definition': {
            'version': 1, 'finish': [],
            'stages': [
                {'name': 'Pressure acquisition',
                 'pump': {'target': 'pressure', 'end': pressure_bar},
                 'exits': [{'axis': 'pressure', 'op': 'gte',
                            'value': pressure_bar, 'action': 'advance'}]},
                {'name': 'Bloom', 'pump': {'target': 'off', 'end': 0},
                 'exits': [{'axis': 'stage_time', 'op': 'gte',
                            'value': bloom_s, 'action': 'advance'}]},
                {'name': 'Extraction', 'pump': {'target': 'drive', 'end': 55},
                 'exits': [{'axis': 'stage_time', 'op': 'gte',
                            'value': 20, 'action': 'finish'}]},
            ],
        },
    }

recipes = workspace.area('recipes')
save_job = recipes.profile_save(
    'pressure-bloom', 0, 'Pressure bloom', 18, 36, 25, 94,
    pressure_bloom())
print(save_job['job_id'])"""],
        constraints=[
            "Recipe pages contain at most eight entries and every mutation returns an asynchronous job id.",
            "Ordinary recipes require all requested fields; Sette number is 1..31 and letter is A..I.",
            "Pump strength is an integer percent from 0 to 100; older recipes default to 100.",
            "Optional preinfusion is disabled by default. Its start pump target is 1..100%, target pressure 100..11000 mbar, and bloom duration 0.1..30.0 s; target_time_s is measured from normal brew start when enabled.",
            "profile_save accepts the recipe_profiles profile document. revision=0 creates a recipe; a positive revision compare-and-revises that exact version. Drafts remain non-executable until their profile is accepted and compiled.",
            "A committed revision must be selected for a future shot. The shot snapshots the selected revision, and native code executes its compiled plan after the defining script returns; manual stop remains with the native running owner.",
            "The Unspecified recipe retains unknown fields as null; recipe revisions remain immutable."],
        source_refs=["workspace.py", "workspace_recipes.py", "recipe_profiles.py",
                     "native_transport.py", "native_transport_core.py",
                     "native_transport_recipes.py",
                     "connection_routes_machine.py"])

    shots = PublishedArea(
        "shots", "Shot recordings",
        "Durable machine shots with separate bounded machine-sample, scale-event and pressure-event pages.",
        operations={
            "page": {"signature": "(offset=0, limit=8)",
                     "summary": "Queue a bounded shot list page.",
                     "callable": native.shot_page},
            "detail": {"signature": "(shot_id)", "summary":
                       "Queue shot metadata with its captured recipe revision.",
                       "callable": native.shot_detail},
            "samples": {"signature": "(shot_id, offset=0, limit=16)",
                        "summary": "Queue one bounded machine-sample page, including the requested pump target at sample close when it is known.",
                        "callable": native.shot_samples},
            "scale_events": {"signature": "(shot_id, offset=0, limit=16)",
                             "summary": "Queue one bounded scale sample and quality-event page.",
                             "callable": native.shot_scale_events},
            "pressure_events": {"signature": "(shot_id, offset=0, limit=16)",
                                "summary": "Queue one bounded pressure sample and quality-event page for this machine interval.",
                                "callable": getattr(native, "shot_pressure_events", None)},
            "flow_debug_page": {"signature": "(shot_id, offset=0, limit=4)",
                                 "summary": "Read one bounded page of optional shot-linked controller diagnostics.",
                                 "callable": getattr(native, "shot_flow_debug_page", None)},
            "job": {"signature": "(job_id)", "summary":
                    "Read a shot query receipt and decoded result.",
                    "callable": native.shot_job},
            "health": {"signature": "()", "summary":
                       "Read recording-store readiness and bounded machine, scale and pressure queue depth, high-water and loss counters.",
                       "callable": native.shot_health},
            "live_summary": {"signature": "()", "summary":
                             "Read the native live shot/tail phase, machine and cup onset times, and latest eligible scale delta without querying SQLite.",
                             "callable": native.shot_live_summary},
        },
        examples=[
            "job = workspace.area('shots').page(0, 8)",
            "workspace.area('shots').job(job['job_id'])",
            "workspace.area('shots').samples(shot_id, 0, 16)",
            "workspace.area('shots').scale_events(shot_id, 0, 16)",
            "workspace.area('shots').pressure_events(shot_id, 0, 16)",
            "workspace.area('shots').live_summary()"],
        constraints=[
            "Pages contain at most eight shots or sixteen machine samples, scale events or pressure events.",
            "Each sample represents five qualified machine cycles; heat is the observed FIFO-admitted request percentage, not heater power.",
            "pump_strength_percent is the requested target at sample emission, not a device readback; legacy or unmatched samples remain null.",
            "Scale events retain native receive timestamps, connection generation and sequence; scale quality stays separate from machine quality.",
            "Pressure events retain monotonic receive time, raw ADC evidence, calibration version and pressure quality; old shots have no pressure rows.",
            "Unknown scale timing or yield remains null; interrupted or incomplete machine status is preserved."],
        source_refs=["workspace.py", "workspace_recipes.py", "native_transport.py",
                     "native_transport_core.py", "native_transport_recipes.py",
                     "connection_shots.py", "connection_routes_shots.py"])
    return recipes, shots
