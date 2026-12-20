//! XRPC client (`include/wolfram/xrpc.h`): a client bound to one service base
//! URL, issuing `xrpc/{nsid}` queries.
//!
//! Only queries are wrapped so far. Procedures, blob upload and sessions are
//! follow-ups under the networked XRPC issue.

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

        // Zeroed, so a C path that fills nothing leaves nothing to free.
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
        // libwolfram fills `out` on an HTTP error too, so it is freed on every path.
        let response = copy_response(&out);
        unsafe { sys::wf_response_free(&mut out) };
        check(status)?;
        Ok(response)
    }
}

impl Drop for XrpcClient {
    fn drop(&mut self) {
        unsafe { sys::wf_xrpc_client_free(self.raw.as_ptr()) };
    }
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

fn to_cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::{c_void, CStr};
    use std::os::raw::c_char;

    // Libc `malloc`: libwolfram frees response bodies with `free`, so the test
    // must hand it memory from the same allocator.
    extern "C" {
        fn malloc(size: usize) -> *mut c_void;
    }

    /// Canned transport for `wf_xrpc_set_handler`. Its `userdata` is a
    /// `(status, body)` pair; it records the URL it was asked for.
    struct Canned {
        status: i64,
        body: &'static str,
        seen_url: Option<String>,
    }

    unsafe extern "C" fn handler(
        userdata: *mut c_void,
        _method: *const c_char,
        url: *const c_char,
        _content_type: *const c_char,
        _body: *const c_char,
        _body_len: usize,
        _headers: *const sys::wf_http_header,
        _header_count: usize,
        out: *mut sys::wf_response,
    ) -> sys::wf_status {
        let canned = &mut *(userdata as *mut Canned);
        canned.seen_url = Some(CStr::from_ptr(url).to_string_lossy().into_owned());
        let bytes = canned.body.as_bytes();
        let buf = malloc(bytes.len()) as *mut u8;
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), buf, bytes.len());
        (*out).status = canned.status as _;
        (*out).body = buf as *mut c_char;
        (*out).body_len = bytes.len();
        if (200..300).contains(&canned.status) {
            sys::WF_OK
        } else {
            sys::WF_ERR_HTTP
        }
    }

    /// Runs `f` against a client whose transport is `canned`, then restores the
    /// real transport before returning so no test leaks a handler.
    fn with_canned<R>(canned: &mut Canned, f: impl FnOnce(&mut XrpcClient) -> R) -> R {
        let mut client = XrpcClient::new("https://example.test").unwrap();
        unsafe {
            sys::wf_xrpc_set_handler(
                client.raw.as_ptr(),
                Some(handler),
                canned as *mut Canned as *mut c_void,
            )
        };
        let result = f(&mut client);
        unsafe { sys::wf_xrpc_set_handler(client.raw.as_ptr(), None, std::ptr::null_mut()) };
        result
    }

    #[test]
    fn query_returns_the_status_and_body() {
        let mut canned = Canned {
            status: 200,
            body: r#"{"handle":"example.test"}"#,
            seen_url: None,
        };
        let res = with_canned(&mut canned, |c| {
            c.query("com.example.getThing", &[("actor", "example.test")])
        })
        .unwrap();
        assert_eq!(res.status, 200);
        assert_eq!(res.body, br#"{"handle":"example.test"}"#);
        let url = canned.seen_url.expect("handler was called");
        assert!(url.contains("com.example.getThing"), "{url}");
        assert!(url.contains("actor=example.test"), "{url}");
    }

    #[test]
    fn non_2xx_is_an_http_error_not_a_response() {
        let mut canned = Canned {
            status: 404,
            body: r#"{"error":"NotFound"}"#,
            seen_url: None,
        };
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
}
