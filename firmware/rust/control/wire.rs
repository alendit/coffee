use super::{Descriptor, MaybeUninit, PATCH, Plan, REPLACE, ServiceRequest};

struct Reader<'a>(&'a [u8]);

impl Reader<'_> {
    fn byte(&mut self) -> Option<u8> {
        let (&first, rest) = self.0.split_first()?;
        self.0 = rest;
        Some(first)
    }

    fn flag(&mut self) -> Option<bool> {
        match self.byte()? {
            0 => Some(false),
            1 => Some(true),
            _ => None,
        }
    }

    fn word(&mut self) -> Option<u32> {
        let (word, rest) = self.0.split_first_chunk::<4>()?;
        self.0 = rest;
        Some(u32::from_le_bytes(*word))
    }

    fn nonzero(&mut self) -> Option<u32> {
        self.word().filter(|&value| value != 0)
    }

    fn fill(&mut self, out: &mut [u8], length: u8) -> Option<()> {
        let n = length as usize;
        let (bytes, rest) = self.0.split_at_checked(n)?;
        out.get_mut(..n)?.copy_from_slice(bytes);
        self.0 = rest;
        Some(())
    }

    fn descriptor(&mut self, desc: &mut Descriptor) -> Option<u8> {
        desc.length = self.byte()?;
        desc.header = self.byte()?;
        desc.checksum_start = self.byte()?;
        desc.checksum_end = self.byte()?;
        desc.checksum_offset = self.byte()?;
        desc.checksum_mask = self.byte()?;
        desc.hold_us = self.word()?;
        self.fill(&mut desc.editable_mask, desc.length)?;
        desc.valid().then_some(desc.length)
    }

    fn plan(&mut self, plan: &mut Plan) -> Option<()> {
        for d in 0..2 {
            plan.enabled[d] = self.flag()?;
            if !plan.enabled[d] {
                continue;
            }
            let n = self.descriptor(&mut plan.descriptors[d])?;
            plan.rule_count[d] = self.byte()?;
            for rule in plan.rules[d].get_mut(..plan.rule_count[d] as usize)? {
                rule.id = self.word()?;
                rule.action = self.byte()?.into();
                rule.max_applications = self.byte()?;
                self.fill(&mut rule.match_mask, n)?;
                self.fill(&mut rule.match_value, n)?;
                rule.direction = d as u32;
                match rule.action {
                    PATCH => {
                        self.fill(&mut rule.edit_mask, n)?;
                        self.fill(&mut rule.edit_value, n)?;
                    }
                    REPLACE => self.fill(&mut rule.replacement, n)?,
                    _ => {}
                }
            }
        }
        (self.0.is_empty() && plan.valid()).then_some(())
    }

    fn program(&mut self, r: &mut ServiceRequest) -> Option<()> {
        r.direction = self.byte()?;
        let d = r.direction as usize;
        r.after_frames = self.word()?;
        let flags = self.byte()?;
        if flags & !7 != 0 {
            return None;
        }
        r.step_count = self.byte()?;
        if r.step_count == 0 {
            return None;
        }
        let n = self.descriptor(r.descriptors.get_mut(d)?)?;
        *r.enabled.get_mut(d)? = true;
        r.repeat = flags & 1 != 0;
        r.hold = flags & 2 != 0;
        r.auto_stop = flags & 4 != 0;
        for step in r.steps.get_mut(..r.step_count as usize)? {
            step.duration_frames = self.word()?;
            self.fill(&mut step.values, n)?;
        }
        if r.auto_stop {
            r.auto_stop_run_generation = self.nonzero()?;
            r.auto_stop_lifecycle_epoch = self.nonzero()?;
            let len = self.byte()?;
            if !(1..=32).contains(&len) {
                return None;
            }
            self.fill(&mut r.auto_stop_shot_id, len)?;
            if !r
                .auto_stop_shot_id
                .iter()
                .take(len as usize)
                .all(u8::is_ascii_graphic)
            {
                return None;
            }
        }
        Some(())
    }

    fn service(&mut self, r: &mut ServiceRequest) -> Option<()> {
        r.operation = self.byte()?.into();
        r.owner_id = self.nonzero()?;
        match r.operation {
            1 => {
                r.lease_ms = self.word()?;
                for d in 0..2 {
                    r.enabled[d] = self.flag()?;
                    if r.enabled[d] {
                        let n = self.descriptor(&mut r.descriptors[d])?;
                        self.fill(&mut r.masks[d], n)?;
                    }
                }
            }
            2 => self.program(r)?,
            3 | 5 => {}
            4 => r.lease_ms = self.word()?,
            _ => return None,
        }
        self.0.is_empty().then_some(())
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_decode_plan(
    bytes: *const u8,
    len: usize,
    out: Option<&mut MaybeUninit<Plan>>,
) -> bool {
    let Some(out) = out else { return false };
    if bytes.is_null() || !(4..=4608).contains(&len) {
        return false;
    }
    let input = unsafe { core::slice::from_raw_parts(bytes, len) };
    let Some(payload) = input.strip_prefix(b"CCP1") else {
        return false;
    };
    // All-zero is a valid, empty plan. Never place the 5.5 kB bank on this stack.
    let plan = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    Reader(payload).plan(plan).is_some()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn coffee_control_decode_service_request(
    bytes: *const u8,
    len: usize,
    out: Option<&mut MaybeUninit<ServiceRequest>>,
) -> bool {
    let Some(out) = out else { return false };
    if bytes.is_null() || !(9..=1024).contains(&len) {
        return false;
    }
    let input = unsafe { core::slice::from_raw_parts(bytes, len) };
    let Some(payload) = input.strip_prefix(b"CSG1") else {
        return false;
    };
    // The operation is stored as the C integer value, including the initial zero.
    let request = unsafe {
        out.as_mut_ptr().write_bytes(0, 1);
        out.assume_init_mut()
    };
    Reader(payload).service(request).is_some()
}
