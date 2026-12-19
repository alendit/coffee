//! A handle can be reused after disconnect. Match both identities before
//! allowing a delivery to affect a subscription, timer or tare operation.
use super::*;

impl Manager<'_> {
    #[inline(never)]
    pub(super) fn callback(&mut self) {
        let source = &self.turn.source;
        if source.kind == 0 {
            return;
        }
        let event = &mut self.turn.link;
        event.kind = 0;
        if source.connected == 0
            || source.disconnecting != 0
            || event.connection != source.connection
            || event.generation != source.generation
        {
            return;
        }
        let current_probe = || {
            with_lifecycle(|owner| {
                owner.probe_event(
                    super::super::probe::COMMAND,
                    event.request_id,
                    event.connection,
                    event.generation,
                )
            })
        };
        event.kind = match source.kind {
            RX_SETUP => LINK_MTU,
            RX_PEER
                if event.status == 0
                    && source.channel == self.turn.config.cid
                    && source.peer_mtu >= 23
                    && source.peer_mtu == event.mtu =>
            {
                LINK_PEER
            }
            RX_SERVICE => LINK_SERVICE,
            RX_CHARACTERISTIC => LINK_CHARACTERISTIC,
            RX_DESCRIPTOR if source.subkind == PROBE_DESC => {
                if !current_probe() {
                    return;
                }
                PROBE_DESCRIPTOR
            }
            RX_DESCRIPTOR => LINK_DESCRIPTOR,
            RX_WRITE => match source.subkind {
                SUBSCRIBE_WRITE => LINK_SUBSCRIBE,
                PROBE_WRITE if current_probe() => PROBE_SUBSCRIBE,
                TIMER_RECEIPT => {
                    super::super::lifecycle_adapter::timer_reply(event);
                    return;
                }
                TARE_WRITE => {
                    if let Some(receipt) = super::super::lifecycle_adapter::tare_reply(event) {
                        self.record(&receipt);
                    }
                    return;
                }
                _ => return,
            },
            _ => return,
        };
    }
}
