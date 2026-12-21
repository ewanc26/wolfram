//! XRPC client (`include/wolfram/xrpc.h`): a client bound to one service base
//! URL, issuing `xrpc/{nsid}` queries and procedures.

use std::ffi::CString;
use std::ptr::NonNull;

use wolfram_sys as sys;

use crate::error::{check, Error};

/// A successful XRPC response: the HTTP status and the body bytes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Response {
    pub status: i64,
    pub body: Vec<u8>,
}

/// An XRPC client. Frees the C client on drop.
///
/// Not `Send` or `Sync`: libwolfram documents a client as single-threaded, so
/// the binding does not claim otherwise.
pub struct XrpcClient {
    raw: NonNull<sys::wf_xrpc_client>,
}

impl XrpcClient {
    /// Creates a client for a service base URL, e.g. `https://bsky.social`.
    pub fn new(service_base_url: &str) -> Result<Self, Error> {
        let url = to_cstring(service_base_url)?;
        let raw = unsafe { sys::wf_xrpc_client_new(url.as_ptr()) };
        NonNull::new(raw)
            .map(|raw| XrpcClient { raw })
            .ok_or_else(|| Error::from_status(sys::WF_ERR_ALLOC))
    }

    /// Issues `xrpc/{nsid}` with unencoded name/value parameters. A non-2xx
    /// response is `Err` with code `WF_ERR_HTTP`, as in the C API.
    pub fn query(&mut self, nsid: &str, params: &[(&str, &str)]) -> Result<Response, Error> {
        let nsid = to_cstring(nsid)?;
        // The CStrings must outlive the call: the C params borrow them.
        let owned: Vec<(CString, CString)> = params
            .iter()
            .map(|(n, v)| Ok((to_cstring(n)?, to_cstring(v)?)))
            .collect::<Result<_, Error>>()?;
        let c_params: Vec<sys::wf_xrpc_param> = owned
            .iter()
            .map(|(n, v)| sys::wf_xrpc_param {
                name: n.as_ptr(),
                value: v.as_ptr(),
            })
            .collect();

        let mut out: sys::wf_response = unsafe { std::mem::zeroed() };
        let status = unsafe {
            sys::wf_xrpc_query_params(
                self.raw.as_ptr(),
                nsid.as_ptr(),
                c_params.as_ptr(),
                c_params.len(),
                &mut out,
            )
        };
        finish(status, &mut out)
    }

    /// Issues `xrpc/{nsid}` as a POST. `json_body` is an already-serialised
    /// JSON document, or `None` for an empty body. Same status rules as
    /// [`XrpcClient::query`].
    pub fn procedure(&mut self, nsid: &str, json_body: Option<&str>) -> Result<Response, Error> {
        let nsid = to_cstring(nsid)?;
        let body = json_body.map(to_cstring).transpose()?;
        let body_ptr = body.as_ref().map_or(std::ptr::null(), |b| b.as_ptr());

        let mut out: sys::wf_response = unsafe { std::mem::zeroed() };
        let status =
            unsafe { sys::wf_xrpc_procedure(self.raw.as_ptr(), nsid.as_ptr(), body_ptr, &mut out) };
        finish(status, &mut out)
    }

    /// Wraps a C client that someone else owns. The caller must not let the
    /// result drop unless it also gives up ownership (see `Session::client`).
    pub(crate) fn from_raw(raw: NonNull<sys::wf_xrpc_client>) -> Self {
        XrpcClient { raw }
    }

    /// The raw C client, for the transport seam in tests.
    #[cfg(test)]
    pub(crate) fn as_raw(&self) -> *mut sys::wf_xrpc_client {
        self.raw.as_ptr()
    }
}

impl Drop for XrpcClient {
    fn drop(&mut self) {
        unsafe { sys::wf_xrpc_client_free(self.raw.as_ptr()) };
    }
}

/// Copies the response out and frees it, on every path. libwolfram fills
/// `out` on an HTTP error too, so this runs whatever `status` is.
fn finish(status: sys::wf_status, out: &mut sys::wf_response) -> Result<Response, Error> {
    let response = copy_response(out);
    unsafe { sys::wf_response_free(out) };
    check(status)?;
    Ok(response)
}

fn copy_response(out: &sys::wf_response) -> Response {
    let body = if out.body.is_null() || out.body_len == 0 {
        Vec::new()
    } else {
        unsafe { std::slice::from_raw_parts(out.body.cast::<u8>(), out.body_len) }.to_vec()
    };
    Response {
        status: out.status,
        body,
    }
}

pub(crate) fn to_cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_transport::{install, uninstall, Canned};

    /// Runs `f` against a client whose transport is `canned`, then restores
    /// the real transport so no test leaks a handler.
    fn with_canned<R>(canned: &mut Canned, f: impl FnOnce(&mut XrpcClient) -> R) -> R {
        let mut client = XrpcClient::new("https://example.test").unwrap();
        install(client.as_raw(), canned);
        let result = f(&mut client);
        uninstall(client.as_raw());
        result
    }

    #[test]
    fn query_returns_the_status_and_body() {
        let mut canned = Canned::new(200, r#"{"handle":"example.test"}"#);
        let res = with_canned(&mut canned, |c| {
            c.query("com.example.getThing", &[("actor", "example.test")])
        })
        .unwrap();
        assert_eq!(res.status, 200);
        assert_eq!(res.body, br#"{"handle":"example.test"}"#);
        let url = &canned.seen_urls[0];
        assert!(url.contains("com.example.getThing"), "{url}");
        assert!(url.contains("actor=example.test"), "{url}");
    }

    #[test]
    fn non_2xx_is_an_http_error_not_a_response() {
        let mut canned = Canned::new(404, r#"{"error":"NotFound"}"#);
        let err = with_canned(&mut canned, |c| c.query("com.example.getThing", &[])).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_HTTP");
    }

    #[test]
    fn interior_nul_in_a_parameter_is_invalid_arg() {
        let mut client = XrpcClient::new("https://example.test").unwrap();
        let err = client
            .query("com.example.getThing", &[("actor", "a\0b")])
            .unwrap_err();
        assert_eq!(err.code(), "WF_ERR_INVALID_ARG");
    }

    #[test]
    fn procedure_sends_the_json_body_as_a_post() {
        let mut canned = Canned::new(200, r#"{"uri":"at://x"}"#);
        let res = with_canned(&mut canned, |c| {
            c.procedure("com.example.createThing", Some(r#"{"text":"hi"}"#))
        })
        .unwrap();
        assert_eq!(res.body, br#"{"uri":"at://x"}"#);
        assert_eq!(canned.seen_bodies[0], r#"{"text":"hi"}"#);
    }

    #[test]
    fn procedure_without_a_body_sends_none() {
        let mut canned = Canned::new(200, "{}");
        with_canned(&mut canned, |c| c.procedure("com.example.ping", None)).unwrap();
        assert_eq!(canned.seen_bodies[0], "");
    }
}
