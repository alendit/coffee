//! A handle can be reused after disconnect. Match both identities before
//! allowing a delivery to affect a subscription, timer or tare operation.
use super::*;

impl Manager<'_> {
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
                if source.probe == 0 {
                    return;
                }
                PROBE_DESCRIPTOR
            }
            RX_DESCRIPTOR => LINK_DESCRIPTOR,
            RX_WRITE => match source.subkind {
                SUBSCRIBE_WRITE => LINK_SUBSCRIBE,
                PROBE_WRITE if source.probe != 0 => PROBE_SUBSCRIBE,
                TIMER_RECEIPT => {
                    self.io(TIMER_REPLY);
                    return;
                }
                TARE_WRITE => {
                    self.io(TARE_REPLY);
                    return;
                }
                _ => return,
            },
            _ => return,
        };
    }
}
