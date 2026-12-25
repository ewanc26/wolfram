//! Sessions (`include/wolfram/session.h`): PDS login, restore of saved
//! credentials, and the JSON form libwolfram persists them in.
//!
//! The session owns its XRPC client and frees it with the session. Its
//! queries and procedures carry the session's access token.

use std::ffi::{CStr, CString};
use std::mem::ManuallyDrop;
use std::ptr::NonNull;

use wolfram_sys as sys;

use crate::error::{check, Error};
use crate::xrpc::{to_cstring, Response, XrpcClient};

extern "C" {
    // `wf_session_data_to_json` output is freed with libc `free`, per session.h.
    fn free(ptr: *mut std::os::raw::c_void);
}

/// The credentials that resume a session: the two JWTs, handle, DID and the
/// PDS URL when the server gave one. Holds live tokens; never log it.
#[derive(Clone, PartialEq, Eq)]
pub struct SessionData {
    pub access_jwt: String,
    pub refresh_jwt: String,
    pub handle: String,
    pub did: String,
    pub pds_url: Option<String>,
}

// Hand-written so a token cannot reach a log through `{:?}`.
impl std::fmt::Debug for SessionData {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("SessionData")
            .field("handle", &self.handle)
            .field("did", &self.did)
            .field("pds_url", &self.pds_url)
            .field("tokens", &"<redacted>")
            .finish()
    }
}

impl SessionData {
    /// Serialises the credentials as libwolfram's single-line JSON. The result
    /// contains live tokens.
    pub fn to_json(&self) -> Result<String, Error> {
        let access = to_cstring(&self.access_jwt)?;
        let refresh = to_cstring(&self.refresh_jwt)?;
        let handle = to_cstring(&self.handle)?;
        let did = to_cstring(&self.did)?;
        let pds = self.pds_url.as_deref().map(to_cstring).transpose()?;
        let c = self.as_c(&access, &refresh, &handle, &did, pds.as_ref());

        let mut out: *mut std::os::raw::c_char = std::ptr::null_mut();
        check(unsafe { sys::wf_session_data_to_json(&c, &mut out) })?;
        let owned = NonNull::new(out).ok_or_else(|| Error::from_status(sys::WF_ERR_INTERNAL))?;
        let json = unsafe { CStr::from_ptr(owned.as_ptr()) }
            .to_str()
            .map(str::to_owned)
            .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL));
        unsafe { free(owned.as_ptr().cast()) };
        json
    }

    /// Parses the JSON that [`SessionData::to_json`] writes.
    pub fn from_json(json: &str) -> Result<Self, Error> {
        let mut c: sys::wf_session_data = unsafe { std::mem::zeroed() };
        check(unsafe { sys::wf_session_data_from_json(json.as_ptr().cast(), json.len(), &mut c) })?;
        let data = SessionData::from_c(&c);
        unsafe { sys::wf_agent_session_data_free(&mut c) };
        data
    }

    /// Builds the C struct. Optional fields the Rust type does not carry are
    /// left NULL, and the `-1` "unknown" markers are set as session.h documents.
    fn as_c(
        &self,
        access: &CString,
        refresh: &CString,
        handle: &CString,
        did: &CString,
        pds: Option<&CString>,
    ) -> sys::wf_session_data {
        sys::wf_session_data {
            access_jwt: access.as_ptr() as *mut _,
            refresh_jwt: refresh.as_ptr() as *mut _,
            handle: handle.as_ptr() as *mut _,
            did: did.as_ptr() as *mut _,
            email: std::ptr::null_mut(),
            email_confirmed: -1,
            email_auth_factor: -1,
            active: -1,
            status: std::ptr::null_mut(),
            pds_url: pds.map_or(std::ptr::null_mut(), |p| p.as_ptr() as *mut _),
        }
    }

    fn from_c(c: &sys::wf_session_data) -> Result<Self, Error> {
        Ok(SessionData {
            access_jwt: c_field(c.access_jwt)?,
            refresh_jwt: c_field(c.refresh_jwt)?,
            handle: c_field(c.handle)?,
            did: c_field(c.did)?,
            pds_url: c_opt(c.pds_url)?,
        })
    }
}

/// A PDS session. Frees its XRPC client and the C session on drop.
///
/// Not `Send` or `Sync`, like the client it owns.
pub struct Session {
    raw: NonNull<sys::wf_session>,
}

impl Session {
    /// Creates a session for a service base URL, e.g. `https://bsky.social`.
    pub fn new(service_base_url: &str) -> Result<Self, Error> {
        let url = to_cstring(service_base_url)?;
        let raw = unsafe { sys::wf_session_new(url.as_ptr()) };
        NonNull::new(raw)
            .map(|raw| Session { raw })
            .ok_or_else(|| Error::from_status(sys::WF_ERR_ALLOC))
    }

    /// Logs in with an identifier (handle or DID) and password. On success the
    /// access token is installed on the session's client.
    pub fn login(&mut self, identifier: &str, password: &str) -> Result<(), Error> {
        let id = to_cstring(identifier)?;
        let pw = to_cstring(password)?;
        check(unsafe { sys::wf_session_login(self.raw.as_ptr(), id.as_ptr(), pw.as_ptr()) })
    }

    /// Resumes saved credentials without rotating the refresh token: the access
    /// JWT is checked with `getSession` and refreshed only if the server refuses it.
    pub fn restore(&mut self, data: &SessionData) -> Result<(), Error> {
        let access = to_cstring(&data.access_jwt)?;
        let refresh = to_cstring(&data.refresh_jwt)?;
        let handle = to_cstring(&data.handle)?;
        let did = to_cstring(&data.did)?;
        let pds = data.pds_url.as_deref().map(to_cstring).transpose()?;
        let c = data.as_c(&access, &refresh, &handle, &did, pds.as_ref());
        check(unsafe { sys::wf_session_restore(self.raw.as_ptr(), &c) })
    }

    /// Exchanges the refresh token for new credentials; save [`Session::data`]
    /// again afterwards, because the old refresh token is spent. A refresh the
    /// server refuses drops the session; a rate limit or other server error
    /// keeps it, so the call can be retried.
    pub fn refresh(&mut self) -> Result<(), Error> {
        check(unsafe { sys::wf_session_refresh(self.raw.as_ptr()) })
    }

    /// The session's credentials, or `None` when it has no session (before a
    /// successful login or restore).
    pub fn data(&self) -> Result<Option<SessionData>, Error> {
        let raw = unsafe { self.raw.as_ref() };
        if raw.has_session == 0 {
            return Ok(None);
        }
        SessionData::from_c(&raw.data).map(Some)
    }

    /// `xrpc/{nsid}` query with the session's access token.
    pub fn query(&mut self, nsid: &str, params: &[(&str, &str)]) -> Result<Response, Error> {
        self.client()?.query(nsid, params)
    }

    /// `xrpc/{nsid}` POST with the session's access token.
    pub fn procedure(&mut self, nsid: &str, json_body: Option<&str>) -> Result<Response, Error> {
        self.client()?.procedure(nsid, json_body)
    }

    /// Borrows the session's client. The session still owns it: `ManuallyDrop`
    /// keeps the borrow from freeing it.
    fn client(&mut self) -> Result<ManuallyDrop<XrpcClient>, Error> {
        let raw = unsafe { self.raw.as_ref() }.client;
        let raw = NonNull::new(raw).ok_or_else(|| Error::from_status(sys::WF_ERR_STATE))?;
        Ok(ManuallyDrop::new(XrpcClient::from_raw(raw)))
    }

    #[cfg(test)]
    pub(crate) fn client_ptr(&self) -> *mut sys::wf_xrpc_client {
        unsafe { self.raw.as_ref() }.client
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        unsafe { sys::wf_session_free(self.raw.as_ptr()) };
    }
}

fn c_field(p: *mut std::os::raw::c_char) -> Result<String, Error> {
    c_opt(p)?.ok_or_else(|| Error::from_status(sys::WF_ERR_STATE))
}

fn c_opt(p: *mut std::os::raw::c_char) -> Result<Option<String>, Error> {
    if p.is_null() {
        return Ok(None);
    }
    unsafe { CStr::from_ptr(p) }
        .to_str()
        .map(|s| Some(s.to_owned()))
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_transport::{install, uninstall, Canned};

    fn sample() -> SessionData {
        SessionData {
            access_jwt: "access.jwt.value".into(),
            refresh_jwt: "refresh.jwt.value".into(),
            handle: "example.test".into(),
            did: "did:plc:abc123".into(),
            pds_url: Some("https://pds.example.test".into()),
        }
    }

    #[test]
    fn json_round_trips_the_credentials() {
        let data = sample();
        let json = data.to_json().unwrap();
        assert!(json.contains("did:plc:abc123"), "{json}");
        assert_eq!(SessionData::from_json(&json).unwrap(), data);
    }

    #[test]
    fn json_without_a_pds_url_round_trips() {
        let mut data = sample();
        data.pds_url = None;
        let json = data.to_json().unwrap();
        assert_eq!(SessionData::from_json(&json).unwrap(), data);
    }

    #[test]
    fn json_missing_a_required_field_is_a_parse_error() {
        let err = SessionData::from_json(r#"{"handle":"example.test"}"#).unwrap_err();
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn debug_never_prints_a_token() {
        let shown = format!("{:?}", sample());
        assert!(!shown.contains("access.jwt.value"), "{shown}");
        assert!(!shown.contains("refresh.jwt.value"), "{shown}");
        assert!(shown.contains("example.test"));
    }

    #[test]
    fn a_new_session_has_no_credentials() {
        let session = Session::new("https://example.test").unwrap();
        assert_eq!(session.data().unwrap(), None);
    }

    #[test]
    fn login_stores_the_credentials_the_server_returns() {
        let body = r#"{"accessJwt":"access.jwt.value","refreshJwt":"refresh.jwt.value","handle":"example.test","did":"did:plc:abc123"}"#;
        let mut canned = Canned::new(200, body);
        let mut session = Session::new("https://example.test").unwrap();
        install(session.client_ptr(), &mut canned);
        let result = session.login("example.test", "pw");
        uninstall(session.client_ptr());
        result.unwrap();

        assert!(canned.seen_urls[0].contains("com.atproto.server.createSession"));
        assert!(canned.seen_bodies[0].contains("example.test"));
        let data = session.data().unwrap().expect("logged in");
        assert_eq!(data.did, "did:plc:abc123");
        assert_eq!(data.access_jwt, "access.jwt.value");
    }

    #[test]
    fn a_rejected_login_is_an_auth_error() {
        let mut canned = Canned::new(401, r#"{"error":"AuthenticationRequired"}"#);
        let mut session = Session::new("https://example.test").unwrap();
        install(session.client_ptr(), &mut canned);
        let err = session.login("example.test", "wrong").unwrap_err();
        uninstall(session.client_ptr());
        assert_eq!(err.code(), "WF_ERR_AUTH");
        assert_eq!(session.data().unwrap(), None);
    }

    #[test]
    fn restore_checks_the_saved_credentials_with_get_session() {
        let body = r#"{"accessJwt":"access.jwt.value","refreshJwt":"refresh.jwt.value","handle":"example.test","did":"did:plc:abc123","email":"x"}"#;
        let mut canned = Canned::new(200, body);
        let mut session = Session::new("https://example.test").unwrap();
        install(session.client_ptr(), &mut canned);
        let result = session.restore(&sample());
        uninstall(session.client_ptr());
        result.unwrap();

        assert!(canned.seen_urls[0].contains("com.atproto.server.getSession"));
        assert_eq!(session.data().unwrap().unwrap().handle, "example.test");
    }

    #[test]
    fn session_procedure_goes_through_the_session_client() {
        let mut canned = Canned::new(200, r#"{"uri":"at://x"}"#);
        let mut session = Session::new("https://example.test").unwrap();
        install(session.client_ptr(), &mut canned);
        let res = session.procedure("com.example.createThing", Some("{}"));
        uninstall(session.client_ptr());
        assert_eq!(res.unwrap().body, br#"{"uri":"at://x"}"#);
        assert!(canned.seen_urls[0].contains("com.example.createThing"));
    }
}
