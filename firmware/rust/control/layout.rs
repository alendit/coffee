#[repr(C)]
#[derive(Clone, Copy)]
pub struct Descriptor {
    pub length: u8,
    pub header: u8,
    pub checksum_start: u8,
    pub checksum_end: u8,
    pub checksum_offset: u8,
    pub checksum_mask: u8,
    pub hold_us: u32,
    pub editable_mask: [u8; 64],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Rule {
    pub id: u32,
    pub direction: u32,
    pub action: u32,
    pub max_applications: u8,
    pub applied_count: u8,
    pub match_mask: [u8; 64],
    pub match_value: [u8; 64],
    pub edit_mask: [u8; 64],
    pub edit_value: [u8; 64],
    pub replacement: [u8; 64],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Plan {
    pub enabled: [bool; 2],
    pub descriptors: [Descriptor; 2],
    pub rule_count: [u8; 2],
    pub rules: [[Rule; 8]; 2],
    pub generation: u32,
}

#[repr(C)]
pub struct PlanBank {
    pub plan: Plan,
    pub references: u16,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ConsumedId {
    pub used: bool,
    pub direction: u8,
    pub applied_count: u8,
    pub rule_id: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct RequestReceipt {
    pub valid: bool,
    pub duplicate: bool,
    pub operation: u8,
    pub state: u8,
    pub error: u8,
    pub control_result: u8,
    pub direction: u8,
    pub request_id: u32,
    pub fingerprint: [u8; 32],
    pub generation: u32,
    pub boundary_frame_id: u32,
    pub bytes_enqueued: u16,
    pub lease_expires_us: u64,
}

#[repr(C)]
pub struct RequestLedger {
    pub session_id: [u8; 64],
    pub watermark: u32,
    pub next: u8,
    pub receipts: [RequestReceipt; 16],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Observation {
    pub sequence: u32,
    pub frame_id: u32,
    pub generation: u32,
    pub rule_id: u32,
    pub direction: u8,
    pub action: u8,
    pub length: u8,
    pub rx_us: u64,
    pub original: [u8; 64],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Contribution {
    pub owner_id: u32,
    pub owner_token: u32,
    pub cancel_generation: u32,
    pub program_generation: u32,
    pub startup_prime: u8,
    pub startup_prime_generation: u32,
    pub masks: [u8; 64],
    pub values: [u8; 64],
}

#[repr(C)]
pub struct PendingService {
    pub valid: bool,
    pub frame_id: u32,
    pub count: u8,
    pub startup_prime: u8,
    pub startup_prime_generation: u32,
    pub startup_prime_on: u8,
    pub contributions: [Contribution; 8],
}

#[repr(C)]
pub struct SteamWater {
    pub active: bool,
    pub water_held: bool,
    pub generation: u32,
    pub lease_expires_us: u64,
    pub water_rx_us: u64,
    pub descriptors: [Descriptor; 2],
    pub masks: [[u8; 64]; 2],
}

#[repr(C)]
pub struct Preinfusion {
    pub active: bool,
    pub pump_enabled: bool,
    pub stop_pending: bool,
    pub stop_attempted: bool,
    pub stop_latched: bool,
    pub original_path_seen: bool,
    pub generation: u32,
    pub path_owner_id: u32,
    pub shot_id: [u8; 33],
    pub enabled: [bool; 2],
    pub descriptors: [Descriptor; 2],
}

#[repr(C)]
pub struct Event {
    pub ready: bool,
    pub control_action: bool,
    pub dropped: bool,
    pub service_action: bool,
    pub service_owner_count: u8,
    pub service_owner_ids: [u32; 8],
    pub direction: u8,
    pub length: u8,
    pub output_length: u8,
    pub action: u8,
    pub output_flags: u8,
    pub frame_id: u32,
    pub generation: u32,
    pub rule_id: u32,
    pub request_id: u32,
    pub injection: bool,
    pub startup_prime: bool,
    pub startup_prime_off: bool,
    pub steam_water_generation: u32,
    pub preinfusion_frame: bool,
    pub preinfusion_stop: bool,
    pub preinfusion_generation: u32,
    pub preinfusion_shot_id: [u8; 33],
    pub tx_succeeded: bool,
    pub startup_prime_generation: u32,
    pub rx_us: u64,
    pub frame_ready_us: u64,
    pub rule_processed_us: u64,
    pub tx_lock_wait_us: u64,
    pub tx_fifo_enqueued_us: u64,
    pub timing_flags: u8,
    pub descriptor: Descriptor,
    pub original: [u8; 64],
    pub output: [u8; 64],
    pub session_id: [u8; 64],
}

#[repr(C)]
pub struct Injection {
    pub pending: bool,
    pub request_id: u32,
    pub boundary_frame_id: u32,
    pub deadline_us: u64,
    pub state: u8,
    pub error: u8,
    pub length: u8,
    pub enqueued: u16,
    pub bytes: [u8; 64],
}

#[repr(C)]
pub struct Candidate {
    pub bytes: [u8; 64],
    pub times_index: [u8; 64],
    pub times: [u64; 64],
    pub count: u8,
    pub plan_bank: u8,
    pub sequence: u32,
    pub service_generation: u32,
    pub pinned: bool,
    pub uses_plan: bool,
    pub uses_steam_water: bool,
    pub uses_preinfusion: bool,
    pub steam_water_generation: u32,
    pub preinfusion_generation: u32,
    pub deadline_us: u64,
    pub descriptor: Descriptor,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ProgramStep {
    pub duration_frames: u32,
    pub values: [u8; 64],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Sequence {
    pub step_count: u8,
    pub step_index: u8,
    pub frames_remaining: u32,
    pub steps: [ProgramStep; 8],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Window {
    pub origin_us: u64,
    pub period_us: u32,
    pub on_us: u32,
    pub value_offset: u8,
    pub on_value: u8,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub union ProgramData {
    pub sequence: Sequence,
    pub window: Window,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Program {
    pub active: bool,
    pub repeat: bool,
    pub hold: bool,
    pub kind: u8,
    pub generation: u32,
    pub first_candidate_sequence: u32,
    pub frames_to_skip: u32,
    pub data: ProgramData,
}

#[repr(C)]
pub struct Owner {
    pub active: bool,
    pub owner_id: u32,
    pub token: u32,
    pub cancel_generation: [u32; 2],
    pub lease_expires_us: u64,
    pub enabled: [bool; 2],
    pub descriptors: [Descriptor; 2],
    pub masks: [[u8; 64]; 2],
    pub programs: [Program; 2],
}

#[repr(C)]
pub struct ServiceRequest {
    pub operation: u32,
    pub owner_id: u32,
    pub lease_ms: u32,
    pub after_frames: u32,
    pub enabled: [bool; 2],
    pub descriptors: [Descriptor; 2],
    pub masks: [[u8; 64]; 2],
    pub direction: u8,
    pub repeat: bool,
    pub hold: bool,
    pub step_count: u8,
    pub steps: [ProgramStep; 8],
    pub auto_stop: bool,
    pub auto_stop_run_generation: u32,
    pub auto_stop_lifecycle_epoch: u32,
    pub auto_stop_shot_id: [u8; 33],
}

#[repr(C)]
pub struct Rescan {
    pub bytes: [u8; 64],
    pub times: [u64; 64],
    pub count: u8,
    pub index: u8,
    pub uses_plan: bool,
}

#[repr(C)]
pub struct Framer {
    pub candidate: Candidate,
    pub rescan: Rescan,
    pub malformed: u32,
    pub hold_expired: u32,
    pub matches: u32,
    pub edits: u32,
    pub drops: u32,
}

#[repr(C)]
pub struct Session {
    pub active: bool,
    pub expired: bool,
    pub service_session: bool,
    pub run_generation: u32,
    pub lease_expires_us: u64,
    pub expiry_service_delay_us: u64,
    pub session_id: [u8; 64],
    pub runtime_id: [u8; 65],
    pub profile_revision: [u8; 65],
}

#[repr(C)]
pub struct StartupPrime {
    pub active: bool,
    pub programmed: bool,
    pub last_forwarded_valid: bool,
    pub safe_off_pending: bool,
    pub generation: u32,
    pub safe_off_generation: u32,
    pub safe_off_after_frame_id: u32,
    pub first_candidate_sequence: u32,
    pub setup_deadline_us: u64,
    pub pulse_started_us: u64,
    pub lease_expires_us: u64,
    pub descriptor: Descriptor,
    pub gicar_descriptor: Descriptor,
    pub last_forwarded_length: u8,
    pub last_forwarded: [u8; 64],
    pub safe_off_frame: [u8; 64],
}

#[repr(C)]
pub struct Core {
    pub banks: [PlanBank; 2],
    pub consumed_ids: [ConsumedId; 64],
    pub consumed_id_count: u8,
    pub active_bank: u8,
    pub session: Session,
    pub startup_prime: StartupPrime,
    pub preinfusion: Preinfusion,
    pub owners: [Owner; 8],
    pub pending_service: [PendingService; 2],
    pub service_descriptors: [Descriptor; 2],
    pub service_descriptor_set: [bool; 2],
    pub validated_frames: [u32; 2],
    pub candidate_sequence: [u32; 2],
    pub service_generation: u32,
    pub next_owner_token: u32,
    pub service_mode: bool,
    pub steam_water: SteamWater,
    pub session_descriptors: [Descriptor; 2],
    pub session_descriptor_set: [bool; 2],
    pub framers: [Framer; 2],
    pub injections: [Injection; 2],
    pub adopted_generation: [u32; 2],
    pub expiry_service_delay_us: [u64; 2],
    pub observations: [Observation; 32],
    pub observation_head: u8,
    pub observation_count: u8,
    pub observation_sequence: u32,
    pub observation_lost: u32,
    pub frame_sequence: u32,
    pub executor_faults: u32,
}

#[repr(C)]
pub struct Poll {
    pub count: u8,
    pub lost: u32,
    pub records: [Observation; 16],
}

const _: () = {
    assert!(size_of::<RequestLedger>() == 1096);
    assert!(size_of::<RequestReceipt>() == 64);
    assert!(size_of::<Descriptor>() == 76);
    assert!(size_of::<Rule>() == 336);
    assert!(size_of::<Plan>() == 5540);
    assert!(size_of::<ProgramStep>() == 68);
    assert!(size_of::<ServiceRequest>() == 896);
    assert!(size_of::<Owner>() == 1456);
    assert!(size_of::<Event>() == 432);
    assert!(size_of::<Poll>() == 1544);
    assert!(size_of::<Core>() == 33176);
};

// Only C records made up of integers, booleans, and their arrays/unions
// admit an all-zero representation. Initialize the caller's storage in place.
pub trait Reset: Sized {
    fn clear(&mut self);
}
macro_rules! reset {
    ($($ty:ty),+) => {$(
        impl Reset for $ty {
            fn clear(&mut self) {
                unsafe { core::ptr::write_bytes(self, 0, 1) }
            }
        }
    )+};
}
reset!(
    Core,
    Session,
    Injection,
    SteamWater,
    Preinfusion,
    StartupPrime,
    Owner,
    Program,
    Event,
    Candidate,
    Rescan,
    PendingService,
    Contribution,
    Observation,
    [Owner; 8],
    [Descriptor; 2],
    [PlanBank; 2],
    [ConsumedId; 64],
    [Injection; 2],
    [Observation; 32]
);
