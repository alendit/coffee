//! Connection setup, discovery and optional probe replies. Neither the
//! callback queue nor the status bridge receives a reference to Gatt.
use super::super::gatt::*;
use super::*;
use crate::snapshots::{RadioConfig, RadioLink};

const MIN_MTU: u16 = 23;

impl Manager<'_> {
    #[inline(never)]
    fn report_reset(&mut self) {
        use crate::recorder::constants::SCALE_REASON_HOST_FAILURE;
        let status = self.turn.link.status;
        let mut event = Event {
            kind: SCALE_QUALITY,
            reason: SCALE_REASON_HOST_FAILURE,
            quality_flags: super::super::quality::flags(SCALE_REASON_HOST_FAILURE),
            received_us: self.turn.link.received_us,
            scale_sequence: self.turn.sequence,
            count: 1,
            detail_status: status,
            ..Event::EMPTY
        };
        // Preserve the old identity for the recorder before invalidating it.
        with_lifecycle(|owner| {
            let radio = owner.link_view();
            owner
                .probe
                .disconnect(radio.handle, radio.generation, status);
            owner.probe_clear(false);
            event.generation = radio.generation;
            owner.peer(&mut event.address_type, &mut event.address);
        });
        if event.received_us == 0 {
            self.io(CLOCK);
            event.received_us = self.turn.now_us;
        }
        self.record(&event);
        self.lose_tare(status);
    }

    #[inline(never)]
    pub(super) fn lose_tare(&mut self, status: i32) {
        use crate::recorder::constants::SCALE_REASON_TARE_UNKNOWN;
        if let Some(view) = super::super::tare::adapter::observe(|tare, _| tare.lost(status)) {
            self.io(CLOCK);
            self.record(&publication::tare_event(
                &view,
                SCALE_REASON_TARE_UNKNOWN,
                self.turn.now_us,
            ));
        }
    }

    pub(super) fn link(&mut self) {
        let kind = self.turn.link.kind;
        if kind == 0 {
            return;
        }
        if kind == LINK_HOST_RESET {
            self.report_reset();
            let status = self.turn.link.status;
            with_lifecycle(|owner| owner.fail(super::super::lifecycle::SYNC_STAGE, status));
            self.gatt = Gatt::new(&self.turn.config);
            return;
        }
        let cfg = &self.turn.config;
        if matches!(kind, LINK_BEGIN | LINK_DISCONNECT) {
            self.gatt = Gatt::new(cfg);
            if kind == LINK_DISCONNECT {
                return;
            }
        }
        let event = &self.turn.link;
        let ops = Some(&self.driver.gatt);
        let g = &mut self.gatt;
        if matches!(kind, PROBE_BEGIN | PROBE_DESCRIPTOR | PROBE_SUBSCRIBE) {
            self.turn.result = match kind {
                PROBE_BEGIN => {
                    coffee_scale_gatt_command_probe_begin(Some(g), event.request_id, ops)
                }
                PROBE_DESCRIPTOR => coffee_scale_gatt_command_probe_descriptor_event(
                    Some(g),
                    event.status,
                    cfg.done,
                    event.source,
                    event.uuid,
                    event.value,
                    event.request_id,
                    ops,
                ),
                _ => {
                    let ok = coffee_scale_gatt_command_probe_subscription_result(
                        Some(g),
                        event.request_id,
                        event.status,
                    );
                    if !ok && event.status == 0 {
                        -1
                    } else {
                        event.status
                    }
                }
            };
            if kind != PROBE_BEGIN || self.turn.result != 0 {
                g.publish(&mut self.turn.handles);
                self.io(PROBE_RESULT);
            }
            return;
        }

        let result = match kind {
            LINK_BEGIN => {
                if event.mtu != 0 {
                    let evidence = evidence(cfg, event);
                    coffee_scale_gatt_setup_begin_peer_mtu(
                        Some(g),
                        event.connection,
                        event.generation,
                        self.turn.now_us,
                        cfg.timeout_us,
                        Some(&evidence),
                        cfg.cid,
                        MIN_MTU,
                        cfg.invalid,
                        cfg.timeout,
                        ops,
                    )
                } else {
                    coffee_scale_gatt_setup_begin_wait_peer_mtu(
                        Some(g),
                        event.connection,
                        event.generation,
                        self.turn.now_us,
                        cfg.timeout_us,
                        cfg.already,
                        ops,
                    )
                }
            }
            LINK_MTU | LINK_PEER => {
                let setup = if kind == LINK_MTU {
                    coffee_scale_gatt_setup_mtu_result(
                        Some(g),
                        event.connection,
                        event.generation,
                        event.received_us,
                        event.status,
                        event.mtu,
                        MIN_MTU,
                        cfg.invalid,
                        cfg.timeout,
                        ops,
                    )
                } else {
                    let seen = evidence(cfg, event);
                    coffee_scale_gatt_setup_peer_mtu_result(
                        Some(g),
                        event.connection,
                        event.generation,
                        Some(&seen),
                        cfg.cid,
                        MIN_MTU,
                        cfg.invalid,
                        cfg.timeout,
                        ops,
                    )
                };
                if setup == STALE {
                    return;
                }
                if setup == ERROR { g.error() } else { 0 }
            }
            LINK_SERVICE => coffee_scale_gatt_service_event(
                Some(g),
                event.status,
                cfg.done,
                event.uuid,
                event.start,
                event.end,
                ops,
            ),
            LINK_CHARACTERISTIC => coffee_scale_gatt_characteristic_event(
                Some(g),
                event.status,
                cfg.done,
                event.uuid,
                event.definition,
                event.value,
                event.properties,
                cfg.notify_flag,
                cfg.write_flag,
                ops,
            ),
            LINK_DESCRIPTOR => coffee_scale_gatt_descriptor_event(
                Some(g),
                event.status,
                cfg.done,
                event.source,
                event.uuid,
                event.value,
                ops,
            ),
            LINK_SUBSCRIBE => {
                let valid = coffee_scale_gatt_subscription_result(Some(g), event.status);
                self.turn.result = event.status;
                self.io(if valid { READY } else { RETRY });
                return;
            }
            _ => return,
        };
        self.turn.result = result;
        if result == 0 || matches!(kind, LINK_MTU | LINK_PEER) {
            g.publish(&mut self.turn.handles);
            self.io(HANDLES);
        }
        if result != 0 {
            self.io(RETRY);
        }
    }

    pub(super) fn expire(&mut self) {
        self.io(CLOCK);
        if coffee_scale_gatt_setup_expire(
            Some(&mut self.gatt),
            self.turn.now_us,
            self.turn.config.timeout,
        ) {
            self.turn.result = self.gatt.error();
            self.io(RETRY);
        }
        self.io(TIMEOUTS);
    }
}

fn evidence(cfg: &RadioConfig, link: &RadioLink) -> Evidence {
    Evidence::att(
        link.connection,
        link.generation,
        cfg.cid,
        link.mtu,
        link.observed_us,
    )
}
