//! Use the same plain command and snapshot declarations on both sides of
//! the board boundary. Only fixed-width values, nested records and constant
//! arrays are supported. Pointers, bitfields and conditional layouts fail.
use std::{collections::BTreeMap, env, fmt::Write, fs, path::PathBuf};

const HEADERS: &[&str] = &[
    "brew_owner",
    "boot_resources",
    "client_commands",
    "generated_commands",
    "bookoo_scale",
    "scale_manager",
    "pump_strength_status",
    "pump_worker",
    "pump_commands",
    "pump_flow_debug",
    "touch_event_ring",
    "pressure_sensor",
    "recipe_profile",
    "brew_runtime",
    "brew_pid",
    "coffee_ble",
    "data_plane",
    "recipe_book",
    "telemetry_meter",
    "builtin_protocol",
    "telemetry_frames",
    "shot_store",
    "temperature_learning",
    "recorder_commands",
    "storage_commands",
    "coffee_usb_bulk_read",
    "coffee_usb_wire",
    "usb_ota_poc",
    "update_commands",
    "ota_display",
    "transport_core",
    "uart_worker",
    "coffee_profile_metrics",
    "display_geometry",
    "display_ui_contract",
    "display_palette",
    "display_model",
    "display_projection",
];

const RECORDS: &[(&str, &str)] = &[
    ("meter_view", "MeterView"),
    ("rx_frame", "RxFrame"),
    ("meter_turn", "MeterTurn"),
    ("command_receipt", "CommandReceipt"),
    ("brew_command", "Command"),
    ("brew_revocation", "Revocation"),
    ("brew_pid_config", "Config"),
    ("brew_status", "Status"),
    ("brew_last_stop", "LastStop"),
    ("brew_loading", "Loading"),
    ("brew_input", "Signals"),
    ("cleaning_state", "Cleaning"),
    ("cycle", "Cycle"),
    ("machine_snapshot", "MachineSnapshot"),
    ("capture_turn", "CaptureTurn"),
    ("brew_runtime_snapshot", "Snapshot"),
    ("brew_request_snapshot", "Request"),
    ("brew_pump_measurements", "Measurements"),
    ("brew_pump_recipe", "PumpRecipe"),
    ("brew_pump_decision_status", "PumpDecision"),
    ("temperature_learning_runtime_status", "Learning"),
    ("pressure_event", "PressureEvent"),
    ("pressure_i2c_diagnostics", "PressureDiagnostics"),
    ("pressure_status", "PressureStatus"),
    ("scale_raw_frame", "RawFrame"),
    ("tare_input", "TareInput"),
    ("tare_view", "TareView"),
    ("radio_config", "RadioConfig"),
    ("radio_link", "RadioLink"),
    ("radio_source", "RadioSource"),
    ("radio_handles", "RadioHandles"),
    ("touch_turn", "TouchTurn"),
    ("touch_event", "TouchEvent"),
    ("touch_event_batch", "TouchBatch"),
    ("radio_request", "RadioRequest"),
    ("radio_turn", "RadioTurn"),
    ("pump_flow_debug_snapshot", "DebugSnapshot"),
    ("pump_flow_debug_status", "DebugStatus"),
    ("pump_flow_debug_slot", "DebugSlot"),
    ("pump_flow_debug_snapshot_wire", "SnapshotWire"),
    ("pump_flow_debug_decision_wire", "DecisionWire"),
    ("pump_flow_debug_command_wire", "CommandWire"),
    ("pump_flow_debug_page_record", "DebugRow"),
    ("pump_flow_debug_page", "DebugPage"),
    ("pump_flow_debug_command", "PumpReceipt"),
    ("pump_flow_debug_decision", "PumpDebug"),
    ("pump_turn", "PumpTurn"),
    ("drive_effects", "DriveEffects"),
    ("drive_view", "DriveView"),
    ("drive_inlet", "Inlet"),
    ("pump_strength_status", "PumpStatus"),
    ("drive_request", "DriveRequest"),
    ("drive_stop", "DriveStop"),
    ("drive_run", "DriveRun"),
    ("drive_telemetry", "DriveTelemetry"),
    ("pump_power", "PumpPower"),
    ("pump_link_status", "Link"),
    ("shot_scale_event", "ScaleEvent"),
    ("shot_stop_scale_sample", "StopSample"),
    ("profile_trace_entry", "TraceEntry"),
    ("shot_start", "Start"),
    ("shot_event", "ShotEvent"),
    ("shot_loss", "ShotLoss"),
    ("uart_transfer", "UartTransfer"),
    ("rx_to_tx_histogram", "Latency"),
    ("uart_traffic", "UartTraffic"),
    ("shot_scale_metrics", "Metrics"),
    ("thermal_reading", "ThermalReading"),
    ("shot_thermal_observation", "ThermalObservation"),
    ("shot_thermal_sample", "ThermalSample"),
    ("log_request", "LogRequest"),
    ("log_file", "LogFile"),
    ("data_plane_status", "DataPlaneStatus"),
    ("capture_storage_failure", "CaptureFailure"),
    ("shot_store_storage_failure", "DatabaseFailure"),
    ("storage_failure_diagnostics", "StorageFailures"),
    ("shot_live_summary", "Live"),
    ("shot_backlog", "Backlog"),
    ("shot_preinfusion", "Preinfusion"),
    ("shot_review_stats", "Review"),
    ("shot_completed_summary", "Completed"),
    ("stop_input_snapshot", "StopInput"),
    ("stop_input_cache", "StopCache"),
    ("observation_changes", "Changes"),
    ("observation_run", "StopRun"),
    ("ble_output_stop_snapshot", "Scale"),
    ("shot_recipe", "Recipe"),
    ("stop_learning_runtime_status", "StopStatus"),
    ("stop_learning_state", "StopLearning"),
    ("stop_learning_update", "StopUpdate"),
    ("temperature_learning_state", "TemperatureLearning"),
    ("temperature_model_fit", "ModelFit"),
    ("shot_record", "ShotRecord"),
    ("shot_review", "ShotReview"),
    ("shot_page", "ShotPage"),
    ("shot_statistics_record", "StatisticsRecord"),
    ("shot_statistics_page", "StatisticsPage"),
    ("shot_statistics_page_request", "StatisticsRequest"),
    ("data_job", "Job"),
    ("job_delivery", "JobDelivery"),
    ("shot_sample", "ShotSample"),
    ("shot_thermal_record", "ThermalRecord"),
    ("shot_sample_page", "SamplePage"),
    ("shot_scale_record", "ScaleRecord"),
    ("shot_pressure_record", "PressureRecord"),
    ("shot_scale_page", "ScalePage"),
    ("shot_pressure_page", "PressurePage"),
    ("shot_recipe_page", "RecipePage"),
    ("shot_recipe_input", "RecipeFields"),
    ("recipe_slot", "RecipeSlot"),
    ("recipe_status", "RecipeStatus"),
    ("recipe_event", "RecipeEvent"),
    ("recipe_progress", "Progress"),
    ("ota_upload_status", "UploadStatus"),
    ("update_request", "UpdateRequest"),
    ("usb_bulk_read_stats", "UsbBulkReadStats"),
    ("usb_wire_io", "UsbWireIo"),
    ("usb_ota_poc_receive_stats", "ReceiveStats"),
    ("usb_ota_poc_recovery_profile", "RecoveryProfile"),
    ("usb_ota_poc_diagnostics", "UpdateDiagnostics"),
    ("display_ui_graph", "Graph"),
    ("display_ui_command", "UiCommand"),
    ("display_layout", "DisplayLayout"),
    ("display_cursor", "Cursor"),
    ("display_statistics", "Statistics"),
    ("display_plan", "PlanPage"),
    ("display_goal", "Goal"),
    ("display_stage_labels", "StageLabels"),
    ("display_frame", "Frame"),
    ("display_observation", "Observation"),
    ("display_window", "Window"),
    ("display_model", "Model"),
    ("display_profile", "DisplayProfile"),
    ("display_projection", "DisplayProjection"),
    ("display_transition", "DisplayTransition"),
];

fn field_type(c: &str) -> &str {
    match c {
        "char" | "uint8_t" | "bool" => "u8",
        "uint16_t" => "u16",
        "uint32_t" => "u32",
        "uint64_t" => "u64",
        "int8_t" => "i8",
        "int16_t" => "i16",
        "int32_t" => "i32",
        "int64_t" => "i64",
        "float" => "f32",
        "double" => "f64",
        "coffee_profile_stage_t" => "crate::brew::profile::Stage",
        "coffee_profile_program_t" => "crate::brew::profile::Program",
        "coffee_pump_flow_model_t" => "crate::pump::Model",
        "coffee_pump_flow_settings_t" => "crate::pump::Settings",
        "coffee_pump_flow_learning_state_t" => "crate::pump::learn::Learning",
        "coffee_display_ui_payload_t" => "UiPayload",
        "coffee_temperature_learning_control_state_t" => "Learning",
        _ => {
            RECORDS
                .iter()
                .find(|(kind, _)| c == format!("coffee_{kind}_t"))
                .unwrap_or_else(|| panic!("unsupported wire type {c}"))
                .1
        }
    }
}

fn palette(source: &str) -> String {
    let mut colors = String::new();
    for line in source.lines() {
        if let Some(definition) = line.trim().strip_prefix("static const uint16_t kDisplay") {
            let (name, value) = definition.split_once(" = ").unwrap();
            let rgb = u16::from_str_radix(value.trim_end_matches(';').trim_start_matches("0x"), 16)
                .unwrap();
            writeln!(
                colors,
                "pub const {}: u16 = {rgb};",
                name.to_ascii_uppercase()
            )
            .unwrap();
        }
    }
    let rows = source
        .split_once("kDisplayStages[] = {")
        .unwrap()
        .1
        .split_once("};")
        .unwrap()
        .0;
    let stages: Vec<[u16; 4]> = rows
        .lines()
        .filter(|row| !row.trim().is_empty())
        .map(|row| {
            row.trim()
                .strip_prefix('{')
                .unwrap()
                .strip_suffix("},")
                .unwrap()
                .split(',')
                .map(|s| u16::from_str_radix(s.trim().trim_start_matches("0x"), 16).unwrap())
                .collect::<Vec<_>>()
                .try_into()
                .unwrap()
        })
        .collect();
    writeln!(
        colors,
        "pub const STAGES: [[u16;4]; {}] = {stages:?};",
        stages.len()
    )
    .unwrap();
    colors
}

fn main() {
    let mut source = String::new();
    for header in HEADERS {
        let path = format!("firmware/native_transport/{header}.h");
        println!("cargo:rerun-if-changed={path}");
        let text = fs::read_to_string(path).unwrap();
        let text = text
            .lines()
            .map(|line| line.split("//").next().unwrap())
            .collect::<Vec<_>>()
            .join("\n");
        let mut rest = text.as_str();
        while let Some((before, comment)) = rest.split_once("/*") {
            source.push_str(before);
            rest = comment.split_once("*/").unwrap().1;
        }
        source.push_str(rest);
        source.push('\n');
    }
    let mut sizes = BTreeMap::new();
    for line in source.lines() {
        let words: Vec<_> = line.split_whitespace().collect();
        if let ["#define", name, value] = words.as_slice() {
            if let Ok(n) = value.trim_end_matches(['U', 'L']).parse::<usize>() {
                sizes.insert(*name, n);
            }
        }
    }
    let output = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let mut constants = String::new();
    for suffix in ["MAX_TEXT", "TEXT_CHUNK", "V1_SIZE", "V1_VERSION", "VERSION"] {
        writeln!(
            constants,
            "pub(super) const {suffix}: usize = {};",
            sizes[format!("COFFEE_RECIPE_PROFILE_{suffix}").as_str()]
        )
        .unwrap();
    }
    fs::write(output.join("recipe_constants.rs"), constants).unwrap();
    let mut updates = format!(
        "pub(super) const WORK_BYTES: usize = {};\n",
        sizes["COFFEE_UPDATE_WORK_BYTES"]
    );
    let states = source
        .split_once("enum State : uint8_t {")
        .unwrap()
        .1
        .split_once("};")
        .unwrap()
        .0;
    for (prefix, items) in [
        ("k", states),
        ("constexpr uint8_t kOtaCommand", source.as_str()),
    ] {
        for line in items.lines() {
            if let Some(item) = line.trim().strip_prefix(prefix) {
                let (tag, value) = item.trim_end_matches([',', ';']).split_once(" = ").unwrap();
                let name = if matches!(tag, "PocProvision" | "PocActivate") {
                    format!("SLOT_{}", tag[3..].to_ascii_uppercase())
                } else if tag == "PocReceiveHttpStream" {
                    "RECEIVE_STREAM".into()
                } else if let Some(kind) = tag.strip_prefix("PocReceive") {
                    format!("RECEIVE_{}", kind.to_ascii_uppercase())
                } else if tag == "CandidateRestore" {
                    "RESTORE".into()
                } else {
                    tag.to_ascii_uppercase()
                };
                let number = value.parse::<u8>().unwrap();
                writeln!(updates, "pub(super) const {name}:u8={number};").unwrap();
            }
        }
    }
    fs::write(output.join("update_codes.rs"), updates).unwrap();
    let mut requests = String::new();
    let tags = source
        .split_once("} coffee_shot_request_kind_t;")
        .unwrap()
        .0
        .rsplit_once("typedef enum {")
        .unwrap()
        .1;
    for (i, tag) in tags
        .split_terminator(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .enumerate()
    {
        let name = tag.strip_prefix("COFFEE_SHOT_REQUEST_").unwrap();
        let name = if i == 0 {
            name.strip_suffix(" = 1").unwrap()
        } else {
            name
        };
        writeln!(requests, "pub(super) const {name}:u8 = {};", i + 1).unwrap();
    }
    for key in [
        "LOG_PAGE_MAX",
        "RECIPE_PAGE_MAX",
        "SHOT_PAGE_MAX",
        "SHOT_STATISTICS_PAGE_MAX",
        "SHOT_SAMPLE_PAGE_MAX",
        "SHOT_SCALE_EVENT_PAGE_MAX",
        "SHOT_PRESSURE_EVENT_PAGE_MAX",
        "SHOT_RECORDING_PAGE_MAX",
        "SHOT_RECORDING_COLUMNS_PAGE_MAX",
    ] {
        let ty = if key == "LOG_PAGE_MAX" {
            requests.push_str("#[cfg(any(target_arch=\"xtensa\",feature=\"machine-host\"))]\n");
            "usize"
        } else {
            "u16"
        };
        writeln!(
            requests,
            "pub(super) const {key}:{ty} = {};",
            sizes[format!("COFFEE_{key}").as_str()]
        )
        .unwrap();
    }
    fs::write(output.join("query_codes.rs"), requests).unwrap();
    let mut learning = String::new();
    let mut calibration = format!(
        "pub(super) const QUERY_BYTES:usize={};\n",
        sizes["COFFEE_SHOT_QUERY_BYTES"]
    );
    for suffix in ["SEED_GAIN_MICRO_C_S", "SEED_DELAY_MS"] {
        writeln!(
            learning,
            "pub(super) const {suffix}: u32 = {};",
            sizes[format!("COFFEE_THERMAL_MODEL_{suffix}").as_str()]
        )
        .unwrap();
    }
    let key = source
        .lines()
        .find_map(|line| line.strip_prefix("#define COFFEE_THERMAL_MODEL_PROFILE_KEY "))
        .unwrap();
    writeln!(learning, "const MODEL_KEY: &[u8] = b{key};").unwrap();
    for name in [
        "ACCEPTED",
        "DELAY_UNIDENTIFIABLE",
        "MODE_PREEMPTED",
        "STORAGE_ERROR",
    ] {
        let marker = format!("COFFEE_THERMAL_FIT_{name} = ");
        let number = source
            .split_once(&marker)
            .unwrap()
            .1
            .split_once(',')
            .unwrap()
            .0
            .parse::<u8>()
            .unwrap();
        let owner = match name {
            "MODE_PREEMPTED" | "STORAGE_ERROR" => &mut calibration,
            _ => &mut learning,
        };
        writeln!(owner, "pub(super) const {name}: u8 = {number};").unwrap();
    }
    fs::write(output.join("learning_constants.rs"), learning).unwrap();
    fs::write(output.join("calibration_constants.rs"), calibration).unwrap();
    fs::write(output.join("palette.rs"), palette(&source)).unwrap();
    // The binding names are also used by the MicroPython layout parser.
    let fields = source
        .split_once("#define COFFEE_DISPLAY_FIELDS(X)")
        .unwrap()
        .1
        .split_once("typedef enum")
        .unwrap()
        .0;
    let mut constants = String::new();
    let mut count = 1;
    for field in fields.split("X(").skip(1) {
        let name = field.split_once(')').unwrap().0;
        writeln!(
            constants,
            "pub const {}: usize = {count};",
            name.to_ascii_uppercase()
        )
        .unwrap();
        count += 1;
    }
    sizes.insert("COFFEE_DISPLAY_FIELD_COUNT", count);
    let stages = sizes["COFFEE_RECIPE_PROFILE_STAGES"];
    assert!(source.contains("(COFFEE_RECIPE_PROFILE_STAGES + 2U)"));
    sizes.insert("COFFEE_RECIPE_PROFILE_TRACE_ENTRIES", stages + 2);
    let bins = sizes["COFFEE_DISPLAY_UI_GRAPH_BINS"];
    assert!(source.contains("(COFFEE_DISPLAY_UI_GRAPH_BINS * 4)"));
    sizes.insert("COFFEE_DISPLAY_UI_GRAPH_TRACE_BYTES", bins * 4);
    fs::write(output.join("display_fields.rs"), constants).unwrap();
    let mut geometry = String::new();
    for field in [
        "DEFAULT_ROTATION",
        "ROTATION_COUNT",
        "ROTATION_ERROR_CANVAS",
        "PORTRAIT_WIDTH",
        "PORTRAIT_HEIGHT",
        "LANDSCAPE_WIDTH",
        "LANDSCAPE_HEIGHT",
    ] {
        let ty = if field.ends_with("WIDTH") || field.ends_with("HEIGHT") {
            "u16"
        } else {
            "u8"
        };
        let value = sizes[format!("COFFEE_DISPLAY_{field}").as_str()];
        writeln!(geometry, "const {field}: {ty} = {value};").unwrap();
    }
    writeln!(
        geometry,
        "const PAUSED: u8 = {};",
        sizes["COFFEE_TOUCH_IO_PAUSED"]
    )
    .unwrap();
    fs::write(output.join("display_geometry.rs"), geometry).unwrap();
    for (prefix, filename) in [
        ("COFFEE_RECORD_", "recorder_commands.rs"),
        ("COFFEE_RX_", "rx_commands.rs"),
        ("COFFEE_METER_", "meter_commands.rs"),
        ("COFFEE_STEAM_MODE_SOURCE_", "steam_sources.rs"),
        ("COFFEE_TOUCH_IO_", "touch_commands.rs"),
        ("COFFEE_RADIO_", "radio_commands.rs"),
        ("COFFEE_TARE_CMD_", "tare_commands.rs"),
        ("COFFEE_DRIVE_", "drive_commands.rs"),
        ("COFFEE_DIMMER_", "dimmer_commands.rs"),
        ("COFFEE_PAIR_", "pair_commands.rs"),
        ("COFFEE_WORKER_IO_", "worker_commands.rs"),
        ("COFFEE_UART_HEALTH_", "uart_health.rs"),
        ("COFFEE_SQL_", "storage_commands.rs"),
        ("COFFEE_DB_", "database_commands.rs"),
        ("COFFEE_WIRE_", "wire.rs"),
        ("COFFEE_DRAIN_", "drain.rs"),
        ("COFFEE_LAUNCH_", "brew_launch.rs"),
        ("COFFEE_BOOT_", "boot_resources.rs"),
        ("COFFEE_CLIENT_", "client_commands.rs"),
        ("COFFEE_ISSUE_", "command_admission.rs"),
        ("COFFEE_BOOK_", "recipe_commands.rs"),
    ] {
        let mut commands = String::new();
        if prefix == "COFFEE_TOUCH_IO_" {
            writeln!(
                commands,
                "const CAPACITY: usize = {};",
                sizes["COFFEE_TOUCH_EVENT_CAPACITY"]
            )
            .unwrap();
        }
        for (name, value) in &sizes {
            if let Some(key) = name.strip_prefix(prefix) {
                let ty = if key == "STORAGE_BYTES" {
                    "usize"
                } else {
                    "u8"
                };
                let access = if prefix == "COFFEE_WIRE_" {
                    "pub(in crate::ota) "
                } else if matches!(
                    prefix,
                    "COFFEE_DRIVE_"
                        | "COFFEE_DIMMER_"
                        | "COFFEE_DB_"
                        | "COFFEE_ISSUE_"
                        | "COFFEE_WORKER_IO_"
                ) {
                    "pub(super) "
                } else {
                    ""
                };
                if (prefix == "COFFEE_RECORD_" && key != "STORAGE_BYTES")
                    || (prefix == "COFFEE_METER_" && matches!(key, "GRAPH_RESET" | "POINT"))
                    || prefix == "COFFEE_DRIVE_"
                        && matches!(
                            key,
                            "PREEMPT"
                                | "BEGIN"
                                | "END"
                                | "BLOOM"
                                | "SET_BLOOM_DRIVE"
                                | "CHANGE_INTERFACE"
                        )
                {
                    writeln!(commands, "#[cfg(not(target_arch=\"xtensa\"))]").unwrap();
                }
                writeln!(commands, "{access}const {key}: {ty} = {value};").unwrap();
            }
        }
        if prefix == "COFFEE_CLIENT_" {
            writeln!(
                commands,
                "pub(crate) const BREW_WAIT_MS: u32 = {};",
                sizes["COFFEE_BREW_COMMAND_WAIT_MS"]
            )
            .unwrap();
        }
        if prefix == "COFFEE_BOOK_" {
            writeln!(
                commands,
                "const ID_BYTES: usize = {};",
                sizes["COFFEE_SHOT_ID_BYTES"]
            )
            .unwrap();
            writeln!(
                commands,
                "#[cfg(any(target_arch = \"xtensa\", feature = \"record-host\"))]\nconst DEFAULT_PERCENT: u8 = {};",
                sizes["COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT"]
            )
            .unwrap();
            assert!(source.contains("COFFEE_RECIPE_VICTORIA,\n    COFFEE_RECIPE_STAGES,"));
            writeln!(commands, "const STAGES: u8 = 1;").unwrap();
            for name in [
                "COMPLETE",
                "INTERRUPTED",
                "THERMAL_CLOSE_NONE",
                "THERMAL_CLOSE_OWNER_REVOKED",
            ] {
                let pattern = format!("COFFEE_SHOT_{name} = ");
                let code = source
                    .split_once(&pattern)
                    .unwrap()
                    .1
                    .split(',')
                    .next()
                    .unwrap()
                    .trim()
                    .parse::<u8>()
                    .unwrap();
                writeln!(commands, "const {name}: u8 = {code};").unwrap();
            }
            let kinds = source
                .split_once("} coffee_brew_lifecycle_kind_t;")
                .unwrap()
                .0
                .rsplit_once("typedef enum {")
                .unwrap()
                .1;
            for entry in kinds.split(',').map(str::trim).filter(|s| !s.is_empty()) {
                let (key, value) = entry.split_once('=').unwrap();
                let name = key.trim().strip_prefix("COFFEE_BREW_LIFECYCLE_").unwrap();
                let code = value.trim().parse::<u8>().unwrap();
                writeln!(commands, "pub(crate) const {name}: u8 = {code};").unwrap();
            }
        }
        if prefix == "COFFEE_RX_" {
            writeln!(
                commands,
                "const MAX_CHUNK: usize = {};",
                sizes["COFFEE_TRANSPORT_CHUNK_BYTES"]
            )
            .unwrap();
        }
        if prefix == "COFFEE_SQL_" {
            writeln!(
                commands,
                "#[cfg(any(target_arch=\"xtensa\",feature=\"sqlite-host\"))] pub(super) const ID_BYTES: usize = {};",
                sizes["COFFEE_SHOT_ID_BYTES"]
            )
            .unwrap();
            writeln!(
                commands,
                "const MINIMUM_DURATION_US: u64 = {};",
                sizes["COFFEE_SHOT_MINIMUM_DURATION_US"]
            )
            .unwrap();
        }
        fs::write(output.join(filename), commands).unwrap();
    }
    let opcodes = source
        .split_once("} coffee_display_ui_opcode_t;")
        .unwrap()
        .0
        .rsplit_once("typedef enum {")
        .unwrap()
        .1;
    let mut ops = String::new();
    for entry in opcodes.split(',').map(str::trim).filter(|s| !s.is_empty()) {
        let (key, value) = entry.split_once('=').unwrap();
        let name = key.trim().strip_prefix("COFFEE_DISPLAY_UI_").unwrap();
        let code = value.trim().parse::<u8>().unwrap();
        writeln!(ops, "pub const {name}: u8 = {code};").unwrap();
    }
    let fonts = source
        .split_once("COFFEE_DISPLAY_UI_FONT_COUNT")
        .unwrap()
        .0
        .rsplit_once("typedef enum {")
        .unwrap()
        .1;
    let font_count = fonts.matches("COFFEE_DISPLAY_UI_FONT_").count();
    let maximum = sizes["COFFEE_DISPLAY_UI_MAX_COMMANDS"];
    assert!(maximum < i16::MAX as usize && font_count > 0);
    writeln!(ops, "pub const MAX_COMMANDS: usize = {maximum};").unwrap();
    writeln!(ops, "pub const FONT_COUNT: u8 = {font_count};").unwrap();
    fs::write(output.join("display_ops.rs"), ops).unwrap();
    // A command payload is always fully initialized. Decode graph words
    // from the same raw bytes as the text without reading a union in Rust.
    let mut out = format!(
        "pub type UiPayload = [u8; {}];\n",
        sizes["COFFEE_DISPLAY_UI_TEXT_BYTES"]
    );
    for suffix in ["PAGE_MAX", "CAPTURE_MAX_FILES", "RESOURCE_MAX_FILES"] {
        let n = sizes[format!("COFFEE_LOG_{suffix}").as_str()];
        writeln!(out, "pub(crate) const LOG_{suffix}:usize = {n};").unwrap();
    }
    writeln!(
        out,
        "pub const SHOT_JOB_RESULT_MAX:usize={};",
        sizes["COFFEE_SHOT_JOB_RESULT_MAX"]
    )
    .unwrap();
    writeln!(
        out,
        "pub const TELEMETRY_CAPACITY:u32={};",
        sizes["COFFEE_TELEMETRY_CAPACITY"]
    )
    .unwrap();
    writeln!(
        out,
        "pub const TELEMETRY_FRESH_MS:u32={};",
        sizes["COFFEE_TELEMETRY_FRESH_MS"]
    )
    .unwrap();
    for key in [
        "BREW_OWNER_ID",
        "BREW_BUTTON_OWNER_ID",
        "BREW_OUTPUT_OWNER_ID",
    ] {
        let prefix = format!("#define COFFEE_{key} 0x");
        let value = source
            .lines()
            .find_map(|s| s.strip_prefix(&prefix))
            .unwrap();
        let value = u32::from_str_radix(value.trim_end_matches('U'), 16).unwrap();
        writeln!(out, "pub const {key}:u32={value};").unwrap();
    }
    for (name, rust) in RECORDS {
        let end = format!("}} coffee_{name}_t;");
        let (prefix, _) = source
            .split_once(&end)
            .unwrap_or_else(|| panic!("missing {name}"));
        let tag = if *name == "pump_flow_debug_slot" {
            "typedef struct coffee_pump_flow_debug_slot {"
        } else if *name == "pump_flow_debug_page" {
            "typedef struct coffee_pump_flow_debug_page {"
        } else {
            "typedef struct {"
        };
        let (_, fields) = prefix.rsplit_once(tag).unwrap();
        let layout = if name.ends_with("_wire") {
            let since = prefix.rsplit_once("#pragma pack(push, 1)").unwrap().1;
            assert!(!since.contains("#pragma pack(pop)"));
            "C, packed"
        } else {
            "C"
        };
        let derive = if matches!(*rust, "DebugSlot" | "DisplayLayout" | "DisplayProjection") {
            ""
        } else if matches!(*rust, "UiCommand" | "Graph" | "Statistics" | "PlanPage") {
            "#[derive(Clone, Copy, PartialEq, Eq)]"
        } else {
            "#[derive(Clone, Copy)]"
        };
        writeln!(out, "{derive} #[repr({layout})] pub struct {rust} {{").unwrap();
        // A queue message can contain anonymous wire unions.
        // Generate them from the C declaration. They never hold owner state.
        let mut unions = String::new();
        // The profile is a separate, synchronous loan. Only the numeric
        // prefix of a recipe request may cross into the storage owner.
        let mut rest = if *name == "shot_recipe_input" {
            fields
                .trim_end()
                .strip_suffix("const coffee_profile_write_t *profile;")
                .unwrap()
        } else {
            fields
        };
        let mut count = 0;
        while let Some((before, union)) = rest.split_once("union {") {
            let (members, after) = union.split_once("};").unwrap();
            write_fields(&mut out, before, &sizes);
            let field = match *name {
                "shot_event" => ["payload", "detail"][count],
                "display_frame" if count == 0 => "page",
                _ => panic!("unexpected wire union in {name}"),
            };
            writeln!(out, "pub {field}: {rust}Data{count},").unwrap();
            writeln!(
                unions,
                "#[derive(Clone, Copy)] #[repr(C)] pub union {rust}Data{count} {{"
            )
            .unwrap();
            write_fields(&mut unions, members, &sizes);
            writeln!(unions, "}}").unwrap();
            rest = after;
            count += 1;
        }
        write_fields(&mut out, rest, &sizes);
        writeln!(out, "}}").unwrap();
        out.push_str(&unions);
        // All generated members are numbers or arrays of the same. In
        // particular no references, enum tags, bools or niches are allowed.
        writeln!(
            out,
            "impl {rust} {{ pub const EMPTY: Self = unsafe {{ core::mem::zeroed() }}; }}"
        )
        .unwrap();
    }
    fs::write(output.join("snapshots.rs"), out).unwrap();
}

fn write_fields(out: &mut String, fields: &str, sizes: &BTreeMap<&str, usize>) {
    if fields.trim().is_empty() {
        return;
    }
    for field in fields.trim().strip_suffix(';').unwrap().split(';') {
        let (ty, names) = field.trim().split_once(char::is_whitespace).unwrap();
        let ty = field_type(ty);
        for name in names.split(',').map(str::trim) {
            let mut fields = name.split('[');
            let name = fields.next().unwrap();
            let mut ty = ty.to_owned();
            for size in fields.rev() {
                let size = size.strip_suffix(']').unwrap().trim();
                let n = if let Some(value) = size
                    .strip_prefix("sizeof(\"")
                    .and_then(|v| v.strip_suffix("\")"))
                {
                    assert!(value.bytes().all(|b| b.is_ascii_alphanumeric()));
                    value.len() + 1
                } else {
                    size.parse::<usize>().unwrap_or_else(|_| sizes[size])
                };
                assert!(n > 0);
                ty = format!("[{ty}; {n}]");
            }
            assert!(name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_'));
            let name = if name == "type" { "kind" } else { name };
            writeln!(out, "pub {name}: {ty},").unwrap();
        }
    }
}
