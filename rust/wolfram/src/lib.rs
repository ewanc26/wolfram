//! Safe Rust wrapper over libwolfram, the C AT Protocol SDK.
//!
//! This crate is a thin layer: every function calls libwolfram, and every
//! `wf_status` other than `WF_OK` becomes an [`Error`] named after the status.
//! It does no protocol work of its own. The raw declarations live in the
//! `wolfram-sys` crate.
//!
//! Wrapped so far: TIDs, the update contract, and XRPC queries (`xrpc`).
//! Procedures, sessions and OAuth are not wrapped yet.
//! Each is checked by the shared vectors in `test/vectors/`, run through this
//! crate in `tests/`.

pub mod error;
pub mod tid;
pub mod update;
pub mod xrpc;

pub use error::Error;
