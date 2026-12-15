//! Owner storage shared with control_core.h. C enum tags remain raw integers
//! so untrusted operation and action codes can be rejected before use.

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
pub struct Plan {
    pub enabled: [bool; 2],
    pub descriptors: [Descriptor; 2],
    pub rule_count: [u8; 2],
    pub rules: [[Rule; 8]; 2],
    pub generation: u32,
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
pub struct ProgramStep {
    pub duration_frames: u32,
    pub values: [u8; 64],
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

const _: () = {
    assert!(size_of::<RequestLedger>() == 1096);
    assert!(size_of::<RequestReceipt>() == 64);
    assert!(size_of::<Descriptor>() == 76);
    assert!(size_of::<Rule>() == 336);
    assert!(size_of::<Plan>() == 5540);
    assert!(size_of::<ProgramStep>() == 68);
    assert!(size_of::<ServiceRequest>() == 896);
};
