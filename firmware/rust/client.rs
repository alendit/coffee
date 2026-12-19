//! Fixed-size identities shared by workspace and control admission.
#![forbid(unsafe_code)]
#[cfg(any(target_arch = "xtensa", feature = "workspace-host"))]
pub(crate) mod workspace;

pub(super) type Id = [u8; 65];
pub(crate) type Session = [u8; 64];

pub(crate) fn session_id(session: &Session) -> Option<&[u8]> {
    let end = session.iter().position(|&b| b == 0)?;
    let id = &session[..end];
    (!id.is_empty()
        && id
            .iter()
            .all(|&b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b':')))
    .then_some(id)
}
