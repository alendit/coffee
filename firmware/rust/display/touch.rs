//! The touch task consumes a press that wakes the screen until all fingers
//! lift. A rotation in the middle of a gesture has the same release fence.
use crate::snapshots::{TouchBatch, TouchEvent, TouchRing, TouchTurn};
use core::mem::MaybeUninit;

include!(concat!(env!("OUT_DIR"), "/touch_commands.rs"));

type Service = extern "C" fn(u8, &mut TouchTurn) -> i32;

#[repr(C)]
pub struct Driver {
    service: Service,
}

#[inline(never)]
extern "C" fn invoke(service: Service, command: u8, turn: &mut TouchTurn) -> i32 {
    service(command, turn)
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_touch_task(driver: &Driver) {
    let mut turn = TouchTurn::EMPTY;
    let service = driver.service;
    invoke(service, OPEN, &mut turn);
    let mut first = true;
    let mut contact = false;
    let mut suppress = false;
    loop {
        match invoke(service, WAIT, &mut turn) {
            n if n < 0 => return,
            0 => continue,
            n if n == i32::from(PAUSED) => {
                suppress |= contact;
                while invoke(service, PAUSE, &mut turn) > 0 {}
                continue;
            }
            _ => {}
        }
        invoke(service, SAMPLE, &mut turn);
        if first {
            first = false;
            invoke(service, FIRST, &mut turn);
        }
        contact = turn.event.touch_count != 0;
        let wake = super::handoff::sleeping() && contact && turn.event.was_pressed != 0;
        if wake || turn.event.center_button != 0 {
            super::handoff::press();
        }
        suppress |= wake;
        if !contact {
            suppress = false;
        } else if !suppress
            && (turn.event.touch_count > 1
                || turn.event.pressed != 0
                || turn.event.was_released != 0)
        {
            invoke(service, COMMIT, &mut turn);
        }
    }
}

impl TouchRing {
    fn push(&mut self, event: &TouchEvent) -> bool {
        if matches!(self.next_sequence, 0 | u32::MAX) {
            return false;
        }
        let capacity = self.events.len();
        if self.count as usize == capacity {
            self.head = ((self.head as usize + 1) % capacity) as u8;
            self.count -= 1;
            self.overwritten = self.overwritten.wrapping_add(1);
        }
        let index = (self.head as usize + self.count as usize) % capacity;
        self.events[index] = *event;
        self.events[index].sequence = self.next_sequence;
        self.next_sequence += 1;
        self.count += 1;
        true
    }

    fn read(&self, after: u32, limit: u8, out: &mut MaybeUninit<TouchBatch>) -> bool {
        // Initialize the caller's batch in place. The wire record contains
        // only integers and fixed arrays, so zero initializes every field.
        let batch = unsafe {
            out.as_mut_ptr().write_bytes(0, 1);
            out.assume_init_mut()
        };
        let Some(slots) = batch
            .events
            .get_mut(..limit as usize)
            .filter(|s| !s.is_empty())
        else {
            return false;
        };
        batch.newest_sequence = self.next_sequence.wrapping_sub(1);
        let capacity = self.events.len();
        if self.count != 0 {
            let oldest = self.events[self.head as usize % capacity].sequence;
            batch.lost = oldest.saturating_sub(after).saturating_sub(1);
        }
        let mut next = slots.iter_mut();
        for offset in 0..(self.count as usize).min(capacity) {
            let event = &self.events[(self.head as usize + offset) % capacity];
            if event.sequence > after {
                let Some(slot) = next.next() else {
                    break;
                };
                *slot = *event;
                batch.count += 1;
            }
        }
        true
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn coffee_touch_history(
    slot: Option<&mut MaybeUninit<TouchRing>>,
    op: u8,
    event: Option<&TouchEvent>,
    after: u32,
    limit: u8,
    batch: Option<&mut MaybeUninit<TouchBatch>>,
) -> bool {
    let Some(slot) = slot else {
        return false;
    };
    if op == CLEAR {
        // All fields are fixed-width integers. Never materialize the full
        // ring on the startup stack.
        unsafe {
            slot.as_mut_ptr().write_bytes(0, 1);
        }
    }
    // SAFETY: the owner clears the ring before publishing it. Every other
    // operation borrows an initialized ring under the same geometry lock.
    let ring = unsafe { slot.assume_init_mut() };
    match op {
        CLEAR => {
            ring.next_sequence = 1;
            true
        }
        DISCARD => {
            ring.head = 0;
            ring.count = 0;
            true
        }
        COMMIT => event.is_some_and(|e| ring.push(e)),
        READ => batch.is_some_and(|out| ring.read(after, limit, out)),
        _ => false,
    }
}
