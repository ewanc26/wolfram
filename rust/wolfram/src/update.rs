//! Client self-update contract (`include/wolfram/update.h`, specified in
//! `docs/update.md`): semantic-version comparison, SHA-256, manifest parsing,
//! streaming verification of the downloaded asset and the manifest's detached
//! Ed25519 signature. Wolfram holds no release key: the caller supplies it.

use std::cmp::Ordering;
use std::ffi::{CStr, CString};
use std::os::raw::c_char;

use wolfram_sys as sys;

use crate::error::{check, Error};

/// Length of a SHA-256 digest in bytes.
pub const SHA256_LEN: usize = sys::WF_SHA256_DIGEST_LEN as usize;

/// Compares two strict semantic versions (`MAJOR.MINOR.PATCH[-pre][+build]`,
/// semver 2.0.0 precedence; build metadata ignored). Malformed input is an
/// error, never `Equal`.
pub fn compare_versions(a: &str, b: &str) -> Result<Ordering, Error> {
    let ca = to_cstring(a)?;
    let cb = to_cstring(b)?;
    let mut err: i32 = 0;
    let sign = unsafe { sys::wf_update_compare_versions(ca.as_ptr(), cb.as_ptr(), &mut err) };
    if err != 0 {
        return Err(Error::from_status(sys::WF_ERR_PARSE));
    }
    Ok(sign.cmp(&0))
}

/// Whether `v` is a valid strict version.
pub fn version_valid(v: &str) -> bool {
    match CString::new(v) {
        Ok(c) => unsafe { sys::wf_update_version_valid(c.as_ptr()) != 0 },
        Err(_) => false,
    }
}

/// SHA-256 of an in-memory buffer.
pub fn sha256(data: &[u8]) -> [u8; SHA256_LEN] {
    let mut out = [0u8; SHA256_LEN];
    unsafe { sys::wf_sha256_buffer(data.as_ptr().cast(), data.len(), out.as_mut_ptr()) };
    out
}

/// Decodes a 64-character hex digest (either case) into 32 bytes.
pub fn sha256_from_hex(hex: &str) -> Result<[u8; SHA256_LEN], Error> {
    let mut out = [0u8; SHA256_LEN];
    check(unsafe { sys::wf_sha256_from_hex(hex.as_ptr().cast(), hex.len(), out.as_mut_ptr()) })?;
    Ok(out)
}

/// Length of an Ed25519 public key in bytes.
pub const PUBLIC_KEY_LEN: usize = sys::WF_UPDATE_PUBLIC_KEY_LEN as usize;

/// Checks the exact bytes of `update.json` against its detached signature, the
/// `update.json.sig` asset (128 hex characters, optionally one newline), with
/// the public key compiled into the client. Call it on the downloaded bytes
/// before parsing them, and refuse to update on any error: `WF_ERR_PARSE` for
/// signature text of the wrong shape, `WF_ERR_VALIDATION` for a signature that
/// does not verify.
pub fn verify_signature(
    manifest: &[u8],
    sig_text: &[u8],
    public_key: &[u8; PUBLIC_KEY_LEN],
) -> Result<(), Error> {
    check(unsafe {
        sys::wf_update_verify_signature(
            manifest.as_ptr().cast(),
            manifest.len(),
            sig_text.as_ptr().cast(),
            sig_text.len(),
            public_key.as_ptr(),
        )
    })
}

/// Caller-supplied constraints on a manifest. `None` leaves a field unchecked.
#[derive(Debug, Default, Clone)]
pub struct Policy {
    /// Reject assets larger than this many bytes. `None` (or 0) uses the C default, 64 MiB.
    pub max_size: Option<u64>,
    /// The manifest's `app` must equal this.
    pub app: Option<String>,
    /// The asset URL must start with this (an `https://` prefix).
    pub url_prefix: Option<String>,
}

/// The asset a manifest describes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Asset {
    pub name: String,
    pub url: String,
    pub size: u64,
    pub sha256: [u8; SHA256_LEN],
}

/// A parsed, validated update manifest.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Manifest {
    pub app: String,
    pub version: String,
    /// Empty if the manifest has no `notes`.
    pub notes: String,
    pub asset: Asset,
    /// A `signature` field was present. It is NOT verified; see the module docs.
    pub has_signature: bool,
}

/// Parses and validates a manifest document (JSON, schema 1). Rejects bad
/// JSON, malformed fields, a non-https or oversized asset, and policy mismatches
/// (`WF_ERR_VALIDATION`); see `docs/update.md`.
pub fn parse_manifest(body: &str, policy: &Policy) -> Result<Manifest, Error> {
    let app = policy.app.as_deref().map(to_cstring).transpose()?;
    let url_prefix = policy.url_prefix.as_deref().map(to_cstring).transpose()?;
    let c_policy = sys::wf_update_policy {
        max_size: policy.max_size.unwrap_or(0) as _,
        app: app.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        url_prefix: url_prefix.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
    };

    // C zeroes the output on every error; a zeroed struct is a valid start.
    let mut out: sys::wf_update_manifest = unsafe { std::mem::zeroed() };
    check(unsafe {
        sys::wf_update_parse_manifest(body.as_ptr().cast(), body.len(), &c_policy, &mut out)
    })?;

    Ok(Manifest {
        app: c_str_field(&out.app)?,
        version: c_str_field(&out.version)?,
        notes: c_str_field(&out.notes)?,
        asset: Asset {
            name: c_str_field(&out.asset.name)?,
            url: c_str_field(&out.asset.url)?,
            size: out.asset.size as u64,
            sha256: out.asset.sha256,
        },
        has_signature: out.has_signature != 0,
    })
}

/// Streaming check of a downloaded asset against its manifest entry. Feed the
/// bytes in any chunking; [`Verifier::finish`] succeeds only if exactly `size`
/// bytes arrived and the SHA-256 matches.
pub struct Verifier {
    inner: sys::wf_update_verify,
}

impl Verifier {
    pub fn new(asset: &Asset) -> Self {
        // Only `size` and `sha256` are read by `wf_update_verify_init`.
        let mut c_asset: sys::wf_update_asset = unsafe { std::mem::zeroed() };
        c_asset.size = asset.size as _;
        c_asset.sha256 = asset.sha256;
        let mut inner: sys::wf_update_verify = unsafe { std::mem::zeroed() };
        unsafe { sys::wf_update_verify_init(&mut inner, &c_asset) };
        Verifier { inner }
    }

    /// Feeds downloaded bytes. Returns `WF_ERR_VALIDATION` as soon as more than
    /// the manifest's size has arrived, so the download can stop early.
    pub fn feed(&mut self, data: &[u8]) -> Result<(), Error> {
        check(unsafe {
            sys::wf_update_verify_feed(&mut self.inner, data.as_ptr().cast(), data.len())
        })
    }

    /// Completes the check. `WF_ERR_VALIDATION` on a size or digest mismatch.
    pub fn finish(mut self) -> Result<(), Error> {
        check(unsafe { sys::wf_update_verify_final(&mut self.inner) })
    }
}

fn to_cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

/// Reads a NUL-terminated field from a fixed C char array.
fn c_str_field(field: &[c_char]) -> Result<String, Error> {
    let bytes: &[u8] = unsafe { std::slice::from_raw_parts(field.as_ptr().cast(), field.len()) };
    let s =
        CStr::from_bytes_until_nul(bytes).map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))?;
    s.to_str()
        .map(str::to_owned)
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))
}
