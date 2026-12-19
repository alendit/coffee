//! A handle can be reused after disconnect. Match both identities before
//! allowing a delivery to affect a subscription, timer or tare operation.
use super::*;

impl Manager<'_> {
    #[inline(never)]
    pub(super) fn callback(&mut self) {
        use super::super::lifecycle::{FAILED, SYNC_STAGE};
        self.io(CLOCK);
        let kind = self.turn.link.kind;
        let config = &self.turn.config;
        if with_lifecycle(|owner| {
            owner.expire(self.turn.now_us, config.timeout);
            owner.view.status.state == FAILED
        }) {
            self.turn.link.kind = 0;
            return;
        }
        let event = &mut self.turn.link;
        match kind {
            LINK_SYNC | LINK_HOST_RESET | LINK_ADVERTISEMENT | LINK_SCAN_COMPLETE | LINK_BEGIN
            | LINK_DISCONNECT | LINK_TERM_FAILURE | PROBE_MTU_COMPLETE => return,
            RX_SETUP | RX_PEER | RX_SERVICE | RX_CHARACTERISTIC | RX_DESCRIPTOR | RX_WRITE => {}
            _ => {
                event.kind = 0;
                with_lifecycle(|owner| owner.fail(SYNC_STAGE, config.invalid_argument));
                return;
            }
        }
        event.kind = 0;
        // Write receipts validate identity while committing the result.
        match (kind, event.subkind) {
            (RX_WRITE, TIMER_RECEIPT) => {
                return super::super::lifecycle_adapter::timer_reply(event);
            }
            (RX_WRITE, TARE_WRITE) => {
                if let Some(receipt) = super::super::lifecycle_adapter::tare_reply(event) {
                    self.record(&receipt);
                }
                return;
            }
            _ => {}
        }
        let cid = self.turn.config.cid;
        let accepted = with_lifecycle(|owner| {
            if !owner.accepts_reply(event) {
                return false;
            }
            match (kind, event.subkind) {
                (RX_DESCRIPTOR, PROBE_DESC) | (RX_WRITE, PROBE_WRITE) => owner.probe_event(
                    super::super::probe::COMMAND,
                    event.request_id,
                    event.connection,
                    event.generation,
                ),
                (RX_PEER, _) => {
                    let (mtu, observed) =
                        owner.link.peer_mtu(event.connection, event.generation, cid);
                    self.turn.observed_us = observed;
                    event.status == 0 && event.channel == cid && mtu >= 23 && mtu == event.mtu
                }
                _ => true,
            }
        });
        if !accepted {
            return;
        }
        event.kind = match (kind, event.subkind) {
            (RX_SETUP, _) => LINK_MTU,
            (RX_PEER, _) => LINK_PEER,
            (RX_SERVICE, _) => LINK_SERVICE,
            (RX_CHARACTERISTIC, _) => LINK_CHARACTERISTIC,
            (RX_DESCRIPTOR, PROBE_DESC) => PROBE_DESCRIPTOR,
            (RX_DESCRIPTOR, _) => LINK_DESCRIPTOR,
            (RX_WRITE, SUBSCRIBE_WRITE) => LINK_SUBSCRIBE,
            (RX_WRITE, PROBE_WRITE) => PROBE_SUBSCRIBE,
            _ => return,
        };
    }
}
