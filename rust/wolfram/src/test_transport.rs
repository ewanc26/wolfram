//! Offline XRPC transport for the crate's tests. It installs a canned handler
//! with `wf_xrpc_set_handler`, the test seam libwolfram provides, so no test
//! opens a connection. Compiled only under `cargo test`.

use std::ffi::{c_void, CStr};
use std::os::raw::c_char;

use wolfram_sys as sys;

extern "C" {
    // libwolfram frees response bodies with `free`, so the canned body must
    // come from the same allocator.
    fn malloc(size: usize) -> *mut c_void;
}

/// What the canned transport answers with, and what it recorded.
pub(crate) struct Canned {
    pub status: i64,
    pub body: String,
    /// Every request URL, in order.
    pub seen_urls: Vec<String>,
    /// Every request body, in order (empty for a body-less request).
    pub seen_bodies: Vec<String>,
    /// Per-URL answers: a request whose URL ends with the path gets that
    /// status and body instead of `status`/`body`. Lets a multi-request flow
    /// (discovery) answer each document differently.
    pub routes: Vec<(String, i64, String)>,
    /// Answers taken in order before `routes`, for a flow that asks the same
    /// URL twice (a DPoP nonce retry). Each carries an optional `DPoP-Nonce`.
    pub queue: Vec<(i64, String, Option<String>)>,
}

impl Canned {
    pub(crate) fn new(status: i64, body: &str) -> Self {
        Canned {
            status,
            body: body.to_owned(),
            seen_urls: Vec::new(),
            seen_bodies: Vec::new(),
            routes: Vec::new(),
            queue: Vec::new(),
        }
    }
}

unsafe extern "C" fn handler(
    userdata: *mut c_void,
    _method: *const c_char,
    url: *const c_char,
    _content_type: *const c_char,
    body: *const c_char,
    body_len: usize,
    _headers: *const sys::wf_http_header,
    _header_count: usize,
    out: *mut sys::wf_response,
) -> sys::wf_status {
    let canned = &mut *(userdata as *mut Canned);
    canned
        .seen_urls
        .push(CStr::from_ptr(url).to_string_lossy().into_owned());
    let request_body = if body.is_null() || body_len == 0 {
        String::new()
    } else {
        String::from_utf8_lossy(std::slice::from_raw_parts(body.cast::<u8>(), body_len))
            .into_owned()
    };
    canned.seen_bodies.push(request_body);

    let url_str = CStr::from_ptr(url).to_string_lossy();
    let (status, text, nonce) = if !canned.queue.is_empty() {
        let (status, text, nonce) = canned.queue.remove(0);
        (status, text, nonce)
    } else {
        let (status, text) = canned
            .routes
            .iter()
            .find(|(path, _, _)| url_str.ends_with(path.as_str()))
            .map(|(_, status, text)| (*status, text.clone()))
            .unwrap_or((canned.status, canned.body.clone()));
        (status, text, None)
    };

    let bytes = text.as_bytes();
    let buf = malloc(bytes.len()) as *mut u8;
    std::ptr::copy_nonoverlapping(bytes.as_ptr(), buf, bytes.len());
    (*out).status = status as _;
    (*out).body = buf as *mut c_char;
    (*out).body_len = bytes.len();
    (*out).dpop_nonce = match nonce {
        Some(n) => {
            let n = n.as_bytes();
            let p = malloc(n.len() + 1) as *mut u8;
            std::ptr::copy_nonoverlapping(n.as_ptr(), p, n.len());
            *p.add(n.len()) = 0;
            p as *mut c_char
        }
        None => std::ptr::null_mut(),
    };
    if (200..300).contains(&status) {
        sys::WF_OK
    } else {
        sys::WF_ERR_HTTP
    }
}

/// Installs `canned` as the transport of `client`. The caller keeps `canned`
/// alive, and calls [`uninstall`] before dropping the client.
pub(crate) fn install(client: *mut sys::wf_xrpc_client, canned: &mut Canned) {
    unsafe {
        sys::wf_xrpc_set_handler(client, Some(handler), canned as *mut Canned as *mut c_void)
    };
}

/// Restores the real transport on `client`.
pub(crate) fn uninstall(client: *mut sys::wf_xrpc_client) {
    unsafe { sys::wf_xrpc_set_handler(client, None, std::ptr::null_mut()) };
}
