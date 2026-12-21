//! OAuth pieces that work offline (`include/wolfram/oauth/pkce.h` and
//! `callback.h`): PKCE verifiers and challenges, and the validation of the
//! authorization callback against the one-time state and the issuer.
//!
//! The network parts of the flow (discovery, PAR, token exchange, DPoP
//! proofs) are not wrapped yet.

use std::ffi::{CStr, CString};
use std::os::raw::c_char;

use wolfram_sys as sys;

use crate::error::{check, Error};

/// A PKCE verifier (RFC 7636) and its S256 challenge.
#[derive(Clone, PartialEq, Eq)]
pub struct Pkce {
    pub verifier: String,
    pub challenge: String,
}

// The verifier is a secret until the code is exchanged, so keep it out of logs.
impl std::fmt::Debug for Pkce {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Pkce")
            .field("verifier", &"<redacted>")
            .field("challenge", &self.challenge)
            .finish()
    }
}

impl Pkce {
    /// A fresh 32-octet verifier and its challenge.
    pub fn generate() -> Result<Self, Error> {
        let mut out: sys::wf_oauth_pkce = unsafe { std::mem::zeroed() };
        check(unsafe { sys::wf_oauth_pkce_generate(&mut out) })?;
        Ok(Pkce::from_c(&out))
    }

    /// Validates a caller-provided RFC 7636 verifier and derives its challenge.
    pub fn from_verifier(verifier: &str) -> Result<Self, Error> {
        let v = CString::new(verifier).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))?;
        let mut out: sys::wf_oauth_pkce = unsafe { std::mem::zeroed() };
        check(unsafe { sys::wf_oauth_pkce_from_verifier(v.as_ptr(), &mut out) })?;
        Ok(Pkce::from_c(&out))
    }

    fn from_c(c: &sys::wf_oauth_pkce) -> Self {
        Pkce {
            verifier: c_array_str(&c.verifier),
            challenge: c_array_str(&c.challenge),
        }
    }
}

/// The parameters the redirect URI carried, as the client received them.
#[derive(Debug, Default, Clone, Copy)]
pub struct CallbackParams<'a> {
    /// A JARM `response` parameter. Unsupported: its presence is an error.
    pub response: Option<&'a str>,
    pub state: Option<&'a str>,
    pub code: Option<&'a str>,
    /// The `iss` parameter.
    pub issuer: Option<&'a str>,
    pub error: Option<&'a str>,
    pub error_description: Option<&'a str>,
}

/// A validated callback. Exactly one of `code` and `error` is set.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CallbackResult {
    pub state: String,
    pub code: Option<String>,
    pub issuer: Option<String>,
    pub error: Option<String>,
    pub error_description: Option<String>,
}

/// Checks a callback against the one-time `expected_state` and the
/// `expected_issuer`. Every failure is `WF_ERR_PARSE`, as in C.
///
/// Callers must consume `expected_state` atomically from storage before they
/// use a successful result, so a callback cannot be replayed.
pub fn validate_callback(
    params: &CallbackParams<'_>,
    expected_state: &str,
    expected_issuer: &str,
    issuer_parameter_required: bool,
) -> Result<CallbackResult, Error> {
    let owned = OwnedParams::new(params)?;
    let c = owned.as_c();
    let state = to_cstring(expected_state)?;
    let issuer = to_cstring(expected_issuer)?;

    let mut out: sys::wf_oauth_callback_result = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_callback_validate(
            &c,
            state.as_ptr(),
            issuer.as_ptr(),
            issuer_parameter_required as i32,
            &mut out,
        )
    };
    // C frees nothing on failure except what it allocated; on success we copy
    // and free every owned string below.
    let result = if status == sys::WF_OK {
        Ok(CallbackResult {
            state: c_opt(out.state).unwrap_or_default(),
            code: c_opt(out.code),
            issuer: c_opt(out.issuer),
            error: c_opt(out.error),
            error_description: c_opt(out.error_description),
        })
    } else {
        Err(Error::from_status(status))
    };
    unsafe { sys::wf_oauth_callback_result_free(&mut out) };
    result
}

/// The CStrings behind a `wf_oauth_callback_params`, kept alive for the call.
struct OwnedParams {
    response: Option<CString>,
    state: Option<CString>,
    code: Option<CString>,
    issuer: Option<CString>,
    error: Option<CString>,
    error_description: Option<CString>,
}

impl OwnedParams {
    fn new(p: &CallbackParams<'_>) -> Result<Self, Error> {
        Ok(OwnedParams {
            response: p.response.map(to_cstring).transpose()?,
            state: p.state.map(to_cstring).transpose()?,
            code: p.code.map(to_cstring).transpose()?,
            issuer: p.issuer.map(to_cstring).transpose()?,
            error: p.error.map(to_cstring).transpose()?,
            error_description: p.error_description.map(to_cstring).transpose()?,
        })
    }

    fn as_c(&self) -> sys::wf_oauth_callback_params {
        let ptr = |c: &Option<CString>| c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr());
        sys::wf_oauth_callback_params {
            response: ptr(&self.response),
            state: ptr(&self.state),
            code: ptr(&self.code),
            issuer: ptr(&self.issuer),
            error: ptr(&self.error),
            error_description: ptr(&self.error_description),
        }
    }
}

fn to_cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

/// Reads a NUL-terminated field from a fixed C char array.
fn c_array_str(field: &[c_char]) -> String {
    let bytes: &[u8] = unsafe { std::slice::from_raw_parts(field.as_ptr().cast(), field.len()) };
    CStr::from_bytes_until_nul(bytes)
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default()
}

/// Copies an owned C string (the caller frees the original).
fn c_opt(p: *mut c_char) -> Option<String> {
    if p.is_null() {
        None
    } else {
        Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // RFC 7636 Appendix B: the verifier and challenge are the spec's own
    // example, so the expected value does not come from this library.
    const RFC7636_VERIFIER: &str = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
    const RFC7636_CHALLENGE: &str = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";

    #[test]
    fn pkce_from_verifier_matches_the_rfc_7636_example() {
        let pkce = Pkce::from_verifier(RFC7636_VERIFIER).unwrap();
        assert_eq!(pkce.challenge, RFC7636_CHALLENGE);
        assert_eq!(pkce.verifier, RFC7636_VERIFIER);
    }

    #[test]
    fn generated_pkce_has_the_right_shape_and_is_fresh() {
        let a = Pkce::generate().unwrap();
        let b = Pkce::generate().unwrap();
        // 32 random octets encode to 43 unpadded base64url characters.
        assert_eq!(a.verifier.len(), 43);
        assert_eq!(a.challenge.len(), 43);
        assert!(a
            .verifier
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || c == b'-' || c == b'_'));
        assert_ne!(a.verifier, b.verifier, "verifiers must be random");
        // RFC 7636 S256: challenge = BASE64URL-NOPAD(SHA256(verifier)). Checked
        // against the SHA-256 in this crate, not against from_verifier.
        let digest = crate::update::sha256(a.verifier.as_bytes());
        assert_eq!(base64url_nopad(&digest), a.challenge);
    }

    fn base64url_nopad(bytes: &[u8]) -> String {
        const ALPHABET: &[u8; 64] =
            b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        let mut out = String::new();
        for chunk in bytes.chunks(3) {
            let b = [
                chunk[0],
                *chunk.get(1).unwrap_or(&0),
                *chunk.get(2).unwrap_or(&0),
            ];
            let n = ((b[0] as u32) << 16) | ((b[1] as u32) << 8) | b[2] as u32;
            for i in 0..=chunk.len() {
                out.push(ALPHABET[((n >> (18 - 6 * i)) & 63) as usize] as char);
            }
        }
        out
    }

    #[test]
    fn pkce_rejects_a_verifier_outside_the_rfc_grammar() {
        // Too short: RFC 7636 requires 43 to 128 characters.
        assert!(Pkce::from_verifier("short").is_err());
        // A character outside the unreserved set.
        let bad = format!("{}!", "a".repeat(50));
        assert!(Pkce::from_verifier(&bad).is_err());
    }

    fn good<'a>() -> CallbackParams<'a> {
        CallbackParams {
            response: None,
            state: Some("state-123"),
            code: Some("auth-code"),
            issuer: Some("https://issuer.example.test"),
            error: None,
            error_description: None,
        }
    }

    #[test]
    fn a_matching_callback_yields_its_code() {
        let r =
            validate_callback(&good(), "state-123", "https://issuer.example.test", true).unwrap();
        assert_eq!(r.state, "state-123");
        assert_eq!(r.code.as_deref(), Some("auth-code"));
        assert_eq!(r.error, None);
        assert_eq!(r.issuer.as_deref(), Some("https://issuer.example.test"));
    }

    #[test]
    fn a_state_mismatch_is_rejected() {
        let err = validate_callback(&good(), "other-state", "https://issuer.example.test", true)
            .unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn an_issuer_mismatch_is_rejected() {
        let err =
            validate_callback(&good(), "state-123", "https://evil.example.test", true).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn a_missing_issuer_is_rejected_only_when_required() {
        let mut p = good();
        p.issuer = None;
        assert_eq!(
            validate_callback(&p, "state-123", "https://issuer.example.test", true)
                .unwrap_err()
                .code(),
            "WF_ERR_PARSE"
        );
        assert!(validate_callback(&p, "state-123", "https://issuer.example.test", false).is_ok());
    }

    #[test]
    fn a_jarm_response_parameter_is_unsupported() {
        let mut p = good();
        p.response = Some("jwt");
        let err =
            validate_callback(&p, "state-123", "https://issuer.example.test", true).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn code_and_error_together_are_rejected() {
        let mut p = good();
        p.error = Some("access_denied");
        let err =
            validate_callback(&p, "state-123", "https://issuer.example.test", true).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn an_error_callback_carries_the_error() {
        let p = CallbackParams {
            response: None,
            state: Some("state-123"),
            code: None,
            issuer: Some("https://issuer.example.test"),
            error: Some("access_denied"),
            error_description: Some("the user said no"),
        };
        let r = validate_callback(&p, "state-123", "https://issuer.example.test", true).unwrap();
        assert_eq!(r.code, None);
        assert_eq!(r.error.as_deref(), Some("access_denied"));
        assert_eq!(r.error_description.as_deref(), Some("the user said no"));
    }

    #[test]
    fn a_missing_state_is_rejected() {
        let mut p = good();
        p.state = None;
        let err =
            validate_callback(&p, "state-123", "https://issuer.example.test", true).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }
}
