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
}

impl Canned {
    pub(crate) fn new(status: i64, body: &str) -> Self {
        Canned {
            status,
            body: body.to_owned(),
            seen_urls: Vec::new(),
            seen_bodies: Vec::new(),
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
