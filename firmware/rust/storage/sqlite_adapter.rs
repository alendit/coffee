//! A ticket is the only persistent statement representation in the SQL
//! driver. Any raw loan ends at the immediately following SQLite operation.
use super::database::{Handle, Session};
#[unsafe(no_mangle)]
extern "C" fn coffee_db_attach(s: &mut Session, op: u8, value: Handle) -> bool {
    s.attach(op, value)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_db_resource(s: &mut Session, op: u8) -> Handle {
    s.resource(op)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_db_event(s: &mut Session, op: u8, code: i32, rollback: i32) -> bool {
    s.event(op, code, rollback)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_db_register(s: &mut Session, statement: Handle) -> u32 {
    statement.and_then(|ptr| s.register(ptr)).unwrap_or(0)
}
#[unsafe(no_mangle)]
extern "C" fn coffee_db_borrow(s: &Session, ticket: u32) -> Handle {
    s.borrow(ticket).map(|stmt| stmt.driver())
}
#[unsafe(no_mangle)]
extern "C" fn coffee_db_retire(s: &mut Session, ticket: u32) -> Handle {
    s.retire(ticket)
}
