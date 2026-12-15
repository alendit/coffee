use super::*;

// This is the only decoder of the pending event's wire unions. The queue
// owns the entire initialized payload for the duration of this call.
enum Reading<'a> {
    Sample,
    Quality,
    Terminal(&'a [u8; 64], &'a Preinfusion),
    Scale(&'a ScaleEvent),
    Update,
    Pressure,
}

impl<'a> Reading<'a> {
    fn decode(e: &'a ShotEvent) -> Result<Self, Failure> {
        match e.kind {
            EVENT_SAMPLE if validation::sample(e) => Ok(Self::Sample),
            EVENT_QUALITY => Ok(Self::Quality),
            EVENT_TERMINAL => {
                let (reason, phase) = unsafe { (&e.payload.stop_reason, &e.detail.preinfusion) };
                if (COMPLETE..=INTERRUPTED).contains(&e.terminal_status)
                    && e.expected_sequence == e.sequence
                    && terminated(reason)
                    && validation::preinfusion(e, phase)
                {
                    return Ok(Self::Terminal(reason, phase));
                }
                Err(INVALID)
            }
            EVENT_SCALE => {
                let scale = unsafe { &e.payload.scale };
                validation::scale(e, scale)
                    .then_some(Self::Scale(scale))
                    .ok_or(INVALID)
            }
            EVENT_SCALE_UPDATE => Ok(Self::Update),
            EVENT_PRESSURE if validation::pressure(e) => Ok(Self::Pressure),
            _ => Err(INVALID),
        }
    }
}

// Keep the fixed-size wire scan local. The optimized slice search pulls
// in libcore's out-of-line memchr and host unwinding support.
fn terminated(bytes: &[u8]) -> bool {
    for &byte in bytes {
        if byte == 0 {
            return true;
        }
    }
    false
}

impl StagedShot {
    fn contains(&self, time: u64) -> bool {
        let scale = &self.scale_metrics;
        time >= self.start.start_monotonic_us
            && if self.has_end == 0 {
                self.status != INTERRUPTED
            } else {
                time <= self.end_us
                    || (scale.has_scale_tail_reason != 0
                        && scale.scale_tail_reason == SCALE_TAIL_OPEN)
                    || (scale.has_scale_tail_end != 0 && time <= scale.scale_tail_end_us)
            }
    }

    fn summary(&mut self, e: &ShotEvent, gap: u32) -> Result<(), Failure> {
        let m = &e.scale_metrics;
        if m.has_scale_tail_reason != 0 && m.scale_tail_reason > SCALE_TAIL_STORAGE_LOSS
            || m.has_scale_tail_end != 0 && m.has_scale_tail_reason == 0
            || m.has_final_yield != 0 && m.has_scale_tail_end == 0
            || m.has_cup_duration != 0 && m.has_cup_onset == 0
        {
            return Err(INVALID);
        }
        let prev = &self.scale_metrics;
        let old = if prev.has_scale_tail_reason != 0 {
            prev.scale_tail_reason
        } else {
            SCALE_TAIL_NONE
        };
        if self.has_end != 0 {
            if old == SCALE_TAIL_OPEN {
                if m.has_scale_tail_reason != 0
                    && m.scale_tail_reason != SCALE_TAIL_OPEN
                    && (m.has_scale_tail_end == 0 || m.scale_tail_end_us < self.end_us)
                {
                    return Err((MISUSE, Some(c"closed scale tail lacks an observed end")));
                }
            } else if m.has_scale_tail_reason == 0
                || m.scale_tail_reason != old
                || (prev.has_scale_tail_end != 0
                    && prev.scale_tail_end_us != 0
                    && m.has_scale_tail_end != 0
                    && m.scale_tail_end_us != prev.scale_tail_end_us)
            {
                return Err((CONSTRAINT, Some(c"closed scale tail state mismatch")));
            }
        } else if m.has_scale_tail_reason != 0
            && !matches!(m.scale_tail_reason, SCALE_TAIL_NONE | SCALE_TAIL_NO_STREAM)
        {
            return Err((MISUSE, Some(c"scale tail cannot precede machine end")));
        }
        self.scale_metrics = *m;
        self.scale_quality_flags |= e.scale_quality_flags | gap;
        Ok(())
    }

    fn worsen(&mut self, requested: u8, quality: u32, contiguous: bool) {
        self.status = if requested == INTERRUPTED || self.status == INTERRUPTED {
            INTERRUPTED
        } else if requested == INCOMPLETE
            || self.status == INCOMPLETE
            || quality != 0
            || !contiguous
        {
            INCOMPLETE
        } else if self.status == ACTIVE {
            requested
        } else {
            self.status
        };
        self.quality_flags |= quality;
    }

    pub(super) fn prepare(
        &mut self,
        e: &ShotEvent,
        receipt: &mut SqlReceipt,
    ) -> Result<u8, Failure> {
        let expected = e.sequence == self.last_sequence.wrapping_add(1);
        let contiguous = self.sequence_contiguous != 0 && expected;
        let gap = if expected {
            0
        } else {
            SCALE_QUALITY_INGRESS_LOSS
        };
        let mut quality = e.quality_flags | if expected { 0 } else { QUALITY_SEQUENCE_GAP };
        let action = match Reading::decode(e)? {
            Reading::Sample => {
                if self.has_end != 0 || !matches!(self.status, ACTIVE | INCOMPLETE) {
                    return Err((
                        CONSTRAINT,
                        Some(c"sample arrived after shot terminal state"),
                    ));
                }
                self.worsen(
                    if e.quality_flags == 0 {
                        self.status
                    } else {
                        INCOMPLETE
                    },
                    quality,
                    contiguous,
                );
                SAMPLE
            }
            Reading::Quality => {
                if quality == 0 {
                    quality = QUALITY_LATE_OBSERVATION;
                }
                self.worsen(INCOMPLETE, quality, contiguous);
                CORRECTION
            }
            Reading::Terminal(reason, phase) => {
                if e.terminal_status == COMPLETE && !contiguous {
                    quality |= QUALITY_SEQUENCE_GAP;
                }
                self.has_end = 1;
                self.end_us = e.event_at_us;
                self.scale_metrics = e.scale_metrics;
                self.scale_quality_flags |= e.scale_quality_flags;
                self.preinfusion = *phase;
                self.stop_reason = *reason;
                self.worsen(e.terminal_status, quality, contiguous);
                DONE
            }
            Reading::Update => {
                self.summary(e, gap)?;
                DONE
            }
            Reading::Scale(_) | Reading::Pressure if !self.contains(e.event_at_us) => {
                return Err((
                    CONSTRAINT,
                    Some(c"sensor event is outside its shot interval"),
                ));
            }
            Reading::Scale(s) => {
                receipt.flags = s.quality_flags | gap;
                self.scale_quality_flags |= receipt.flags;
                SCALE
            }
            Reading::Pressure => {
                receipt.flags = if expected {
                    0
                } else {
                    PRESSURE_QUALITY_INGRESS_LOSS
                };
                PRESSURE
            }
        };
        self.last_sequence = e.sequence;
        self.sequence_contiguous = u8::from(contiguous);
        Ok(action)
    }
}
