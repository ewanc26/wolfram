//! DPoP keys and proofs (`include/wolfram/oauth/dpop.h`, RFC 9449): an ES256
//! key pair, its RFC 7638 thumbprint and public JWK, and the signed proof JWT
//! that accompanies each token request.
//!
//! The key is a bearer-equivalent secret for the session, so it is never shown
//! by `Debug`.

use std::ffi::CStr;
use std::os::raw::c_char;
use std::ptr::NonNull;

use wolfram_sys as sys;

use crate::error::{check, Error};

/// An ES256 DPoP key pair. Frees the C key on drop.
pub struct DpopKey {
    raw: NonNull<sys::wf_oauth_dpop_key>,
}

/// Inputs to one proof. `None` leaves an optional claim out.
#[derive(Debug, Default, Clone, Copy)]
pub struct ProofOptions<'a> {
    pub http_method: &'a str,
    pub http_uri: &'a str,
    /// The server's DPoP nonce, if it sent one.
    pub nonce: Option<&'a str>,
    /// The access token, when the proof accompanies a resource request (`ath`).
    pub access_token: Option<&'a str>,
    /// A fixed `jti`, for tests. Random when `None`.
    pub jti: Option<&'a str>,
    /// Seconds since the epoch. `None` uses the current time.
    pub issued_at: Option<i64>,
}

impl DpopKey {
    /// A fresh random key.
    pub fn generate() -> Result<Self, Error> {
        let mut raw: *mut sys::wf_oauth_dpop_key = std::ptr::null_mut();
        check(unsafe { sys::wf_oauth_dpop_key_generate(&mut raw) })?;
        Self::own(raw)
    }

    /// Imports a 32-octet P-256 private scalar.
    pub fn from_private_key(private_key: &[u8; 32]) -> Result<Self, Error> {
        let mut raw: *mut sys::wf_oauth_dpop_key = std::ptr::null_mut();
        check(unsafe { sys::wf_oauth_dpop_key_import(private_key.as_ptr(), &mut raw) })?;
        Self::own(raw)
    }

    /// The 32-octet private scalar. Secret: store it only where the session's
    /// keys are kept.
    pub fn private_key(&self) -> Result<[u8; 32], Error> {
        let mut out = [0u8; 32];
        check(unsafe { sys::wf_oauth_dpop_key_export(self.raw.as_ptr(), out.as_mut_ptr()) })?;
        Ok(out)
    }

    /// The RFC 7638 base64url thumbprint (`jkt`).
    pub fn thumbprint(&self) -> Result<String, Error> {
        let mut buf = [0 as c_char; 44];
        check(unsafe { sys::wf_oauth_dpop_key_thumbprint(self.raw.as_ptr(), buf.as_mut_ptr()) })?;
        Ok(c_array_str(&buf))
    }

    /// The public JWK as libwolfram serialises it, for a `jwks` entry.
    pub fn public_jwk_json(&self) -> Result<String, Error> {
        let mut out: *mut c_char = std::ptr::null_mut();
        check(unsafe { sys::wf_oauth_dpop_jwk_json(self.raw.as_ptr(), &mut out) })?;
        take_string(out)
    }

    /// A signed DPoP proof JWT for one request.
    pub fn proof(&self, options: &ProofOptions<'_>) -> Result<String, Error> {
        let method = to_cstring(options.http_method)?;
        let uri = to_cstring(options.http_uri)?;
        let nonce = options.nonce.map(to_cstring).transpose()?;
        let ath = options.access_token.map(to_cstring).transpose()?;
        let jti = options.jti.map(to_cstring).transpose()?;
        let c = sys::wf_oauth_dpop_proof_options {
            http_method: method.as_ptr(),
            http_uri: uri.as_ptr(),
            nonce: opt_ptr(&nonce),
            access_token: opt_ptr(&ath),
            jti: opt_ptr(&jti),
            issued_at: options.issued_at.unwrap_or(0),
        };
        let mut out: *mut c_char = std::ptr::null_mut();
        check(unsafe { sys::wf_oauth_dpop_proof_create(self.raw.as_ptr(), &c, &mut out) })?;
        take_string(out)
    }

    /// The C key, borrowed for a call. The key still owns it.
    pub(crate) fn as_raw(&self) -> *const sys::wf_oauth_dpop_key {
        self.raw.as_ptr()
    }

    fn own(raw: *mut sys::wf_oauth_dpop_key) -> Result<Self, Error> {
        NonNull::new(raw)
            .map(|raw| DpopKey { raw })
            .ok_or_else(|| Error::from_status(sys::WF_ERR_ALLOC))
    }
}

impl Drop for DpopKey {
    fn drop(&mut self) {
        unsafe { sys::wf_oauth_dpop_key_free(self.raw.as_ptr()) };
    }
}

// Hand-written so the private scalar can never be printed.
impl std::fmt::Debug for DpopKey {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("DpopKey")
            .field("private_key", &"<redacted>")
            .finish()
    }
}

fn opt_ptr(c: &Option<std::ffi::CString>) -> *const c_char {
    c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr())
}

fn to_cstring(s: &str) -> Result<std::ffi::CString, Error> {
    std::ffi::CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

/// Copies an owned string out and frees it with `wf_oauth_string_free`.
fn take_string(p: *mut c_char) -> Result<String, Error> {
    let owned = NonNull::new(p).ok_or_else(|| Error::from_status(sys::WF_ERR_INTERNAL))?;
    let s = unsafe { CStr::from_ptr(owned.as_ptr()) }
        .to_str()
        .map(str::to_owned)
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL));
    unsafe { sys::wf_oauth_string_free(owned.as_ptr()) };
    s
}

fn c_array_str(field: &[c_char]) -> String {
    let bytes: &[u8] = unsafe { std::slice::from_raw_parts(field.as_ptr().cast(), field.len()) };
    CStr::from_bytes_until_nul(bytes)
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::update::sha256;

    /// RFC 4648 base64url, no padding: the encoder the tests use to check
    /// libwolfram's output against the spec definitions.
    fn b64url(bytes: &[u8]) -> String {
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

    /// Decodes unpadded base64url, for reading the JWT segments back.
    fn b64url_decode(s: &str) -> Vec<u8> {
        let val = |c: u8| -> u32 {
            match c {
                b'A'..=b'Z' => (c - b'A') as u32,
                b'a'..=b'z' => (c - b'a' + 26) as u32,
                b'0'..=b'9' => (c - b'0' + 52) as u32,
                b'-' => 62,
                b'_' => 63,
                _ => panic!("not base64url: {c}"),
            }
        };
        let bytes = s.as_bytes();
        let mut out = Vec::new();
        for chunk in bytes.chunks(4) {
            let mut n = 0u32;
            for (i, &c) in chunk.iter().enumerate() {
                n |= val(c) << (18 - 6 * i);
            }
            let produced = chunk.len() * 6 / 8;
            for i in 0..produced {
                out.push((n >> (16 - 8 * i)) as u8);
            }
        }
        out
    }

    fn jwt_parts(jwt: &str) -> (serde_json::Value, serde_json::Value, Vec<u8>) {
        let parts: Vec<&str> = jwt.split('.').collect();
        assert_eq!(parts.len(), 3, "a JWT has three segments");
        let header = serde_json::from_slice(&b64url_decode(parts[0])).unwrap();
        let claims = serde_json::from_slice(&b64url_decode(parts[1])).unwrap();
        (header, claims, b64url_decode(parts[2]))
    }

    #[test]
    fn a_generated_key_exports_and_reimports_to_the_same_thumbprint() {
        let key = DpopKey::generate().unwrap();
        let scalar = key.private_key().unwrap();
        let again = DpopKey::from_private_key(&scalar).unwrap();
        assert_eq!(again.thumbprint().unwrap(), key.thumbprint().unwrap());
        assert_eq!(again.private_key().unwrap(), scalar);
    }

    #[test]
    fn thumbprint_is_the_rfc_7638_hash_of_the_canonical_jwk() {
        // RFC 7638 §3.1: SHA-256 over the required members in lexicographic
        // order with no whitespace, base64url-encoded. The JWK here comes from
        // libwolfram, so this checks the thumbprint definition, not the curve math.
        let key = DpopKey::generate().unwrap();
        let jwk: serde_json::Value = serde_json::from_str(&key.public_jwk_json().unwrap()).unwrap();
        assert_eq!(jwk["kty"], "EC");
        assert_eq!(jwk["crv"], "P-256");
        let canonical = format!(
            r#"{{"crv":"{}","kty":"{}","x":"{}","y":"{}"}}"#,
            jwk["crv"].as_str().unwrap(),
            jwk["kty"].as_str().unwrap(),
            jwk["x"].as_str().unwrap(),
            jwk["y"].as_str().unwrap(),
        );
        let expected = b64url(&sha256(canonical.as_bytes()));
        assert_eq!(key.thumbprint().unwrap(), expected);
        assert_eq!(expected.len(), 43);
    }

    #[test]
    fn a_proof_is_an_es256_dpop_jwt_with_the_request_claims() {
        let key = DpopKey::generate().unwrap();
        let jwt = key
            .proof(&ProofOptions {
                http_method: "POST",
                http_uri: "https://pds.example.test/oauth/par",
                nonce: Some("server-nonce"),
                access_token: None,
                jti: Some("fixed-jti"),
                issued_at: Some(1_700_000_000),
            })
            .unwrap();
        let (header, claims, signature) = jwt_parts(&jwt);

        assert_eq!(header["typ"], "dpop+jwt");
        assert_eq!(header["alg"], "ES256");
        assert_eq!(header["jwk"]["kty"], "EC");
        assert_eq!(claims["htm"], "POST");
        assert_eq!(claims["htu"], "https://pds.example.test/oauth/par");
        assert_eq!(claims["iat"], 1_700_000_000);
        assert_eq!(claims["jti"], "fixed-jti");
        assert_eq!(claims["nonce"], "server-nonce");
        assert!(claims.get("ath").is_none(), "no access token, no ath claim");
        // ES256 signatures are the 64-byte r||s pair.
        assert_eq!(signature.len(), 64);
    }

    #[test]
    fn a_proof_for_a_resource_request_binds_the_access_token_hash() {
        let key = DpopKey::generate().unwrap();
        let jwt = key
            .proof(&ProofOptions {
                http_method: "GET",
                http_uri: "https://pds.example.test/xrpc/app.bsky.actor.getProfile",
                nonce: None,
                access_token: Some("the-access-token"),
                jti: Some("another-jti"),
                issued_at: Some(1_700_000_000),
            })
            .unwrap();
        let (_, claims, _) = jwt_parts(&jwt);
        // RFC 9449 §4.2: ath = base64url(SHA-256(ASCII(access token))).
        let expected = b64url(&sha256(b"the-access-token"));
        assert_eq!(claims["ath"], expected.as_str());
    }

    #[test]
    fn a_random_jti_differs_between_proofs() {
        let key = DpopKey::generate().unwrap();
        let opts = ProofOptions {
            http_method: "GET",
            http_uri: "https://pds.example.test/x",
            nonce: None,
            access_token: None,
            jti: None,
            issued_at: Some(1_700_000_000),
        };
        let (_, a, _) = jwt_parts(&key.proof(&opts).unwrap());
        let (_, b, _) = jwt_parts(&key.proof(&opts).unwrap());
        assert_ne!(a["jti"], b["jti"]);
    }

    #[test]
    fn debug_never_prints_the_private_key() {
        let key = DpopKey::generate().unwrap();
        let scalar = key.private_key().unwrap();
        let shown = format!("{key:?}");
        assert!(shown.contains("<redacted>"));
        assert!(!shown.contains(&b64url(&scalar)));
    }
}
