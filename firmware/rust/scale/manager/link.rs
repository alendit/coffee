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

    #[inline(never)]
    fn report_disconnect(&mut self) {
        use crate::recorder::constants::SCALE_REASON_DISCONNECT;
        let status = self.turn.link.status;
        // The lifecycle accepted this exact generation and disconnected
        // it. Report the detached identity before starting another attempt.
        self.record(&Event {
            kind: SCALE_QUALITY,
            reason: SCALE_REASON_DISCONNECT,
            quality_flags: super::super::quality::flags(SCALE_REASON_DISCONNECT),
            received_us: self.turn.link.received_us,
            generation: self.turn.link.generation,
            scale_sequence: self.turn.sequence,
            address_type: self.turn.link.address_type,
            address: self.turn.link.address,
            count: 1,
            detail_status: status,
            ..Event::EMPTY
        });
        self.lose_tare(status);
    }

    #[inline(never)]
    fn scan(&mut self) {
        let mut result = self.io(ADDRESS);
        if result == 0 {
            let Some((generation, duration)) = with_lifecycle(|owner| owner.start_scan()) else {
                return;
            };
            self.turn.own_address_type = self.turn.address_type;
            self.turn.generation = generation;
            self.turn.scan_ms = duration;
            result = self.io(SCAN);
        }
        if result != 0 {
            self.io(CLOCK);
            with_lifecycle(|owner| owner.scan_error(result, self.turn.now_us));
        }
    }

    #[inline(never)]
    fn discover(&mut self, kind: u8) {
        use super::super::lifecycle::{
            SYNC_STAGE,
            discovery::{Action, Peer},
        };
        self.io(CLOCK);
        let now = self.turn.now_us;
        let mut peer = Peer::default();
        let action = with_lifecycle(|owner| match kind {
            LINK_SYNC if owner.sync(now) => Action::Scan,
            LINK_SYNC => {
                owner.fail(SYNC_STAGE, self.turn.config.invalid_state);
                Action::Idle
            }
            LINK_DISCOVERY => {
                let action = owner.next_discovery(now, &mut peer);
                if matches!(action, Action::StopForScan | Action::StopForSelection) {
                    let radio = owner.link_view();
                    self.turn.link.connection = radio.handle;
                    self.turn.link.generation = radio.generation;
                }
                action
            }
            LINK_DISCONNECT => owner.resume(now, &mut peer),
            LINK_SCAN_COMPLETE
                if owner.finish_scan(
                    self.turn.link.generation,
                    self.turn.link.status,
                    now,
                    &mut peer,
                ) =>
            {
                Action::Connect
            }
            _ => Action::Idle,
        });
        match action {
            Action::Scan => self.scan(),
            Action::StopForScan | Action::StopForSelection => {
                use super::super::lifecycle::{CONNECT_STAGE, SCAN_STAGE};
                let (command, stage) = if matches!(action, Action::StopForScan) {
                    (STOP_SCAN, SCAN_STAGE)
                } else {
                    (STOP_SELECT, CONNECT_STAGE)
                };
                let result = self.io(command);
                if result != 0 {
                    with_lifecycle(|owner| owner.fail(stage, result));
                }
            }
            Action::Connect => {
                self.turn.address_type = peer.kind;
                self.turn.address = peer.bytes;
                self.turn.dial = 1;
            }
            _ => {}
        }
    }

    #[inline(never)]
    fn retry(&mut self) {
        self.io(CLOCK);
        if let Some((handle, generation)) = super::super::lifecycle_adapter::recover(
            self.turn.result,
            self.turn.now_us,
            self.turn.config.invalid_state,
        ) {
            self.turn.link.connection = handle;
            self.turn.link.generation = generation;
            let status = self.io(TERMINATE);
            if status != 0 {
                with_lifecycle(|owner| owner.fail(super::super::lifecycle::CONNECT_STAGE, status));
            }
        }
    }

    fn connection_failure(&mut self, stage: u32, status: i32) {
        self.turn.result = status;
        self.retry();
        with_lifecycle(|owner| owner.report(stage, status));
    }

    pub(super) fn dial(&mut self) {
        use super::super::lifecycle::{CONNECT_CALL, discovery::Peer};
        let generation = self.processor.new_generation();
        if !with_lifecycle(|owner| owner.begin_attempt(generation)) {
            return;
        }
        self.turn.generation = generation;
        let peer = Peer {
            kind: self.turn.address_type,
            bytes: self.turn.address,
        };
        let status = self.io(CONNECT);
        if status == 0 {
            with_lifecycle(|owner| owner.dial_started(generation, peer));
        } else if with_lifecycle(|owner| owner.finish_connection(u16::MAX, generation, false)) {
            self.connection_failure(CONNECT_CALL, status);
        }
    }

    fn connected(&mut self) -> bool {
        use super::super::lifecycle::{CONNECT_EVENT, DISCOVERING, MTU_EXCHANGE};
        let status = self.turn.link.status;
        let handle = self.turn.link.connection;
        let generation = self.turn.link.generation;
        self.io(CLOCK);
        let accepted = with_lifecycle(|owner| {
            if !owner.finish_connection(handle, generation, status == 0) {
                return false;
            }
            if status != 0 {
                return true;
            }
            if !owner.transition(DISCOVERING, MTU_EXCHANGE, self.turn.now_us) {
                return false;
            }
            (self.turn.link.mtu, self.turn.observed_us) =
                owner
                    .link
                    .peer_mtu(handle, generation, self.turn.config.cid);
            true
        });
        if accepted && status != 0 {
            self.connection_failure(CONNECT_EVENT, status);
        }
        accepted && status == 0
    }

    #[inline(never)]
    fn stream_ready(&mut self) {
        use super::super::lifecycle::{READY, SUBSCRIBE};
        use crate::recorder::constants::SCALE_REASON_STREAM_READY;
        let mut event = Event {
            kind: SCALE_QUALITY,
            reason: SCALE_REASON_STREAM_READY,
            quality_flags: super::super::quality::flags(SCALE_REASON_STREAM_READY),
            count: 1,
            ..Event::EMPTY
        };
        self.io(CLOCK);
        if !with_lifecycle(|owner| {
            if !owner.transition(READY, SUBSCRIBE, self.turn.now_us) {
                return false;
            }
            let radio = owner.link_view();
            event.generation = radio.generation;
            event.scale_sequence = radio.sequence;
            owner.peer(&mut event.address_type, &mut event.address);
            self.turn.handles.cccd = owner.link.stream_ready(self.turn.link.received_us);
            true
        }) {
            return;
        }
        self.io(CLOCK);
        event.received_us = self.turn.now_us;
        self.record(&event);
        self.io(READBACK);
    }

    #[inline(never)]
    pub(super) fn submit_tare(&mut self) {
        use crate::recorder::constants::{
            SCALE_REASON_TARE_REQUEST, SCALE_REASON_TARE_SUBMITTED, SCALE_TARE_AT_SHOT_START,
        };
        self.io(CLOCK);
        let Some(view) = super::super::lifecycle_adapter::submit_tare(self.turn) else {
            self.lose_tare(self.turn.config.invalid_state);
            return;
        };
        let automatic = self.turn.request.automatic != 0;
        if automatic {
            let mut request =
                publication::tare_event(&view, SCALE_REASON_TARE_REQUEST, self.turn.now_us);
            request.detail_status = view.acknowledged as i32;
            self.record(&request);
        }
        let mut submitted =
            publication::tare_event(&view, SCALE_REASON_TARE_SUBMITTED, self.turn.now_us);
        submitted.detail_status = if automatic {
            i32::from(SCALE_TARE_AT_SHOT_START)
        } else {
            0
        };
        self.record(&submitted);
        let result = self.io(WRITE_TARE);
        if result != 0 {
            self.lose_tare(result);
        }
    }

    // Only this task removes queue entries. A blocked request keeps its
    // position until the timer receipt or deadline wakes the manager.
    #[inline(never)]
    pub(super) fn request(&mut self) -> bool {
        use super::super::{lifecycle::FAILED, lifecycle_adapter, probe};
        if matches!(self.turn.request.kind, LINK_TARE | LINK_PROBE)
            && lifecycle_adapter::write_pending()
        {
            return false;
        }
        if self.io(DEQUEUE) != 1 {
            return false;
        }
        let request = &self.turn.request;
        let error = self.turn.config.invalid_state;
        if with_lifecycle(|owner| {
            if owner.view.status.state != FAILED {
                return false;
            }
            if request.kind == LINK_PROBE {
                owner.probe.reject(request.id, error);
            }
            true
        }) {
            return true;
        }
        self.turn.link.request_id = request.id;
        self.turn.link.kind = match request.kind {
            LINK_TARE | LINK_DISCOVERY => request.kind,
            LINK_PROBE => {
                let kind = u32::from(request.probe_kind);
                let Some(radio) = lifecycle_adapter::start_probe(kind, request.id, error) else {
                    return true;
                };
                self.turn.link.connection = radio.handle;
                self.turn.link.generation = radio.generation;
                if kind == probe::COMMAND {
                    PROBE_BEGIN
                } else {
                    let result = self.io(EXCHANGE_PROBE);
                    if result != 0 {
                        self.finish_probe(result, 0);
                    }
                    0
                }
            }
            _ => 0,
        };
        true
    }

    fn finish_probe(&self, status: i32, value: u16) {
        use super::super::probe;
        let link = &self.turn.link;
        with_lifecycle(|owner| {
            if link.kind == PROBE_MTU_COMPLETE
                && !owner.probe_event(
                    probe::MTU,
                    link.request_id,
                    link.connection,
                    link.generation,
                )
            {
                return;
            }
            if link.kind == PROBE_DESCRIPTOR && status == 0 {
                owner.probe_descriptor(link.request_id, link.connection, link.generation, value);
            } else {
                owner.probe.finish(
                    link.request_id,
                    link.connection,
                    link.generation,
                    status,
                    value,
                );
            }
        });
    }

    // Release the candidate and name buffers before a GATT retry can run.
    #[inline(never)]
    fn advertisement(&self) {
        if let Some(row) =
            super::super::lifecycle::discovery::Candidate::from_report(&self.turn.link)
        {
            with_lifecycle(|owner| owner.observe(self.turn.link.generation, &row));
        }
    }

    pub(super) fn link(&mut self) {
        let kind = self.turn.link.kind;
        if kind == 0 {
            return;
        }
        if kind == LINK_ADVERTISEMENT {
            return self.advertisement();
        }
        if matches!(kind, LINK_SYNC | LINK_SCAN_COMPLETE | LINK_DISCOVERY) {
            self.discover(kind);
            return;
        }
        if kind == PROBE_MTU_COMPLETE {
            self.finish_probe(self.turn.link.status, self.turn.link.value);
            return;
        }
        if kind == LINK_TARE {
            self.submit_tare();
            return;
        }
        if kind == LINK_HOST_RESET {
            self.report_reset();
            let status = self.turn.link.status;
            with_lifecycle(|owner| owner.fail(super::super::lifecycle::SYNC_STAGE, status));
            self.gatt = Gatt::new(&self.turn.config);
            return;
        }
        if kind == LINK_TERM_FAILURE {
            #[cfg(any(feature = "ble-diagnostics", feature = "scale-host"))]
            super::super::lifecycle_adapter::termination_failed(&self.turn.link);
            return;
        }
        if kind == LINK_DISCONNECT {
            if !super::super::lifecycle_adapter::disconnect(&self.turn.link) {
                return;
            }
            let status = self.turn.link.status;
            self.gatt = Gatt::new(&self.turn.config);
            self.report_disconnect();
            self.io(CLOCK);
            let waiting = with_lifecycle(|owner| {
                let waiting = owner.waiting();
                owner.recover_link(status, self.turn.now_us, !waiting);
                waiting
            });
            if waiting {
                self.discover(kind);
            }
            return;
        }
        if kind == LINK_BEGIN && !self.connected() {
            return;
        }
        self.gatt_event(kind);
    }

    // Keep GATT negotiation scratch off the stack during recovery.
    #[inline(never)]
    fn gatt_event(&mut self, kind: u8) {
        let cfg = &self.turn.config;
        if kind == LINK_BEGIN {
            self.gatt = Gatt::new(cfg);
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
                self.finish_probe(self.turn.result, self.turn.handles.command_cccd);
            }
            return;
        }

        let result = match kind {
            LINK_BEGIN => {
                if event.mtu != 0 {
                    let evidence = evidence(cfg, event, self.turn.observed_us);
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
                    let seen = evidence(cfg, event, self.turn.observed_us);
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
                if valid {
                    self.stream_ready();
                } else {
                    self.retry();
                }
                return;
            }
            _ => return,
        };
        self.turn.result = result;
        if result == 0 || matches!(kind, LINK_MTU | LINK_PEER) {
            g.publish(&mut self.turn.handles);
            with_lifecycle(|owner| owner.update_handles(&self.turn.handles));
        }
        if result != 0 {
            self.retry();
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
            self.retry();
        }
        if super::super::lifecycle_adapter::timer_expired(self.turn.now_us) {
            self.turn.result = self.turn.config.timeout;
            self.retry();
        }
        if super::super::lifecycle_adapter::scan_due(self.turn.now_us) {
            self.scan();
        }
    }
}

fn evidence(cfg: &RadioConfig, link: &RadioLink, observed_us: u64) -> Evidence {
    Evidence::att(
        link.connection,
        link.generation,
        cfg.cid,
        link.mtu,
        observed_us,
    )
}
