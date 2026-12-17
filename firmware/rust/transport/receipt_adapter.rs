use super::receipts::Receipts;
use crate::snapshots::CommandReceipt;

#[unsafe(no_mangle)]
extern "C" fn coffee_command_issue(
    book: &mut Receipts,
    direction: u8,
    length: u8,
    now: u64,
) -> u32 {
    book.issue(direction, length, now)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_command_submitted(
    book: &mut Receipts,
    id: u32,
    sent: bool,
    out: &mut CommandReceipt,
) {
    book.submitted(id, sent, out)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_command_finish(
    book: &mut Receipts,
    id: u32,
    result: u8,
    enqueued: u16,
    at: u64,
) -> u8 {
    book.finish(id, result, enqueued, at)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_command_read(book: &Receipts, id: u32, out: &mut CommandReceipt) {
    book.read(id, out)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_commands_clear(book: &mut Receipts) {
    book.clear()
}
