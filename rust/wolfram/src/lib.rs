//! Safe Rust wrapper over libwolfram, the C AT Protocol SDK.
//!
//! This crate is a thin layer: every function calls libwolfram, and every
//! `wf_status` other than `WF_OK` becomes an [`Error`] named after the status.
//! It does no protocol work of its own. The raw declarations live in the
//! `wolfram-sys` crate.
//!
//! Wrapped so far: TIDs, the update contract, XRPC queries and procedures
//! (`xrpc`), sessions (`session`), and the offline OAuth pieces (`oauth`:
//! PKCE and callback validation), and the network OAuth steps (`oauth_net`:
//! discovery, PAR, code exchange).
//! Each is checked by the shared vectors in `test/vectors/`, run through this
//! crate in `tests/`.

pub mod dpop;
pub mod error;
pub mod oauth;
pub mod oauth_net;
pub mod session;
pub mod tid;
pub mod update;
pub mod xrpc;

#[cfg(test)]
mod test_transport;

pub use error::Error;
