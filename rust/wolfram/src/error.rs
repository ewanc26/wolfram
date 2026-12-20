//! Errors from libwolfram. A `wf_status` other than `WF_OK` becomes an
//! [`Error`] whose [`Error::code`] is the status name (`"WF_ERR_PARSE"`), the
//! same code the Node addon throws, so a status that changes meaning fails the
//! binding's tests rather than passing silently.

use std::fmt;

use wolfram_sys as sys;

/// A non-`WF_OK` status returned by libwolfram.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Error {
    status: u32,
}

impl Error {
    pub(crate) fn from_status(status: u32) -> Self {
        Error { status }
    }

    /// The raw `wf_status` value.
    pub fn status(&self) -> u32 {
        self.status
    }

    /// The `wf_status` name, e.g. `"WF_ERR_PARSE"`.
    pub fn code(&self) -> &'static str {
        status_name(self.status)
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "libwolfram returned {}", self.code())
    }
}

impl std::error::Error for Error {}

/// Converts a `wf_status` into `Result`. `WF_OK` is `Ok(())`.
pub(crate) fn check(status: sys::wf_status) -> Result<(), Error> {
    if status == sys::WF_OK {
        Ok(())
    } else {
        Err(Error::from_status(status))
    }
}

/// Maps a status value to its C name. Unknown values report `"WF_UNKNOWN_STATUS"`
/// rather than guessing a meaning.
fn status_name(status: u32) -> &'static str {
    match status {
        sys::WF_OK => "WF_OK",
        sys::WF_ERR_INVALID_ARG => "WF_ERR_INVALID_ARG",
        sys::WF_ERR_ALLOC => "WF_ERR_ALLOC",
        sys::WF_ERR_NETWORK => "WF_ERR_NETWORK",
        sys::WF_ERR_HTTP => "WF_ERR_HTTP",
        sys::WF_ERR_PARSE => "WF_ERR_PARSE",
        sys::WF_ERR_NOT_FOUND => "WF_ERR_NOT_FOUND",
        sys::WF_ERR_WOULD_BLOCK => "WF_ERR_WOULD_BLOCK",
        sys::WF_ERR_DID_RESOLVE => "WF_ERR_DID_RESOLVE",
        sys::WF_ERR_DID_DOCUMENT_NOT_FOUND => "WF_ERR_DID_DOCUMENT_NOT_FOUND",
        sys::WF_ERR_HANDLE_RESOLVE => "WF_ERR_HANDLE_RESOLVE",
        sys::WF_ERR_HANDLE_DOCUMENT_NOT_FOUND => "WF_ERR_HANDLE_DOCUMENT_NOT_FOUND",
        sys::WF_ERR_HANDLE_TTL_EXPIRED => "WF_ERR_HANDLE_TTL_EXPIRED",
        sys::WF_ERR_HANDLE_CACHE_KEY => "WF_ERR_HANDLE_CACHE_KEY",
        sys::WF_ERR_CRYPTO => "WF_ERR_CRYPTO",
        sys::WF_ERR_VALIDATION => "WF_ERR_VALIDATION",
        sys::WF_ERR_STATE => "WF_ERR_STATE",
        sys::WF_ERR_CONFIG => "WF_ERR_CONFIG",
        sys::WF_ERR_TIMEOUT => "WF_ERR_TIMEOUT",
        sys::WF_ERR_UNSUPPORTED => "WF_ERR_UNSUPPORTED",
        sys::WF_ERR_PERMISSION => "WF_ERR_PERMISSION",
        sys::WF_ERR_RATE_LIMIT => "WF_ERR_RATE_LIMIT",
        sys::WF_ERR_AUTH => "WF_ERR_AUTH",
        sys::WF_ERR_DUPLICATE => "WF_ERR_DUPLICATE",
        sys::WF_ERR_CONFLICT => "WF_ERR_CONFLICT",
        sys::WF_ERR_NOT_IMPLEMENTED => "WF_ERR_NOT_IMPLEMENTED",
        sys::WF_ERR_INTERNAL => "WF_ERR_INTERNAL",
        sys::WF_ERR_UNKNOWN => "WF_ERR_UNKNOWN",
        sys::WF_ERR_TLS => "WF_ERR_TLS",
        _ => "WF_UNKNOWN_STATUS",
    }
}
