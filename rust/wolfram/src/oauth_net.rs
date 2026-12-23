//! Network OAuth steps for a public client (`include/wolfram/oauth/`):
//! discovery, pushed authorization requests (PAR) and the authorization-code
//! exchange. Each call goes through the XRPC client's transport, so a test can
//! answer it offline with `wf_xrpc_set_handler`.
//!
//! Only the public-client (`none`) path is wrapped. `private_key_jwt` client
//! authentication is not, so the binding cannot yet act as a confidential
//! client.

use std::ffi::{CStr, CString};
use std::os::raw::c_char;

use wolfram_sys as sys;

use crate::dpop::DpopKey;
use crate::error::{check, Error};
use crate::xrpc::{to_cstring, XrpcClient};

/// Copies a borrowed, NUL-terminated field. Returns `None` for NULL.
unsafe fn copy_field(p: *const c_char) -> Result<Option<String>, Error> {
    if p.is_null() {
        return Ok(None);
    }
    CStr::from_ptr(p)
        .to_str()
        .map(|s| Some(s.to_owned()))
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))
}

/// Copies a borrowed string list. A NULL item is an error, not a gap.
unsafe fn copy_list(list: &sys::wf_oauth_string_list) -> Result<Vec<String>, Error> {
    if list.count == 0 {
        return Ok(Vec::new());
    }
    if list.items.is_null() {
        return Err(Error::from_status(sys::WF_ERR_INTERNAL));
    }
    let items = std::slice::from_raw_parts(list.items, list.count);
    items
        .iter()
        .map(|&p| copy_field(p)?.ok_or_else(|| Error::from_status(sys::WF_ERR_INTERNAL)))
        .collect()
}

/// Protected-resource metadata (RFC 9728), owned by the wrapper.
pub struct ResourceMetadata {
    raw: sys::wf_oauth_resource_metadata,
}

impl ResourceMetadata {
    /// The resource identifier the document describes.
    pub fn resource(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.resource) }
    }

    /// The authorization servers that protect this resource, in document order.
    pub fn authorization_servers(&self) -> Result<Vec<String>, Error> {
        unsafe { copy_list(&self.raw.authorization_servers) }
    }
}

impl Drop for ResourceMetadata {
    fn drop(&mut self) {
        unsafe { sys::wf_oauth_resource_metadata_free(&mut self.raw) };
    }
}

/// Authorization-server metadata (the atproto profile of RFC 8414), owned by
/// the wrapper.
pub struct ServerMetadata {
    raw: sys::wf_oauth_server_metadata,
}

impl ServerMetadata {
    pub fn issuer(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.issuer) }
    }

    pub fn authorization_endpoint(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.authorization_endpoint) }
    }

    pub fn token_endpoint(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.token_endpoint) }
    }

    pub fn pushed_authorization_request_endpoint(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.pushed_authorization_request_endpoint) }
    }

    pub fn scopes_supported(&self) -> Result<Vec<String>, Error> {
        unsafe { copy_list(&self.raw.scopes_supported) }
    }
}

impl Drop for ServerMetadata {
    fn drop(&mut self) {
        unsafe { sys::wf_oauth_server_metadata_free(&mut self.raw) };
    }
}

/// Discovers the protected resource and its authorization server, and
/// cross-checks them. Both documents are returned owned.
pub fn discover(
    client: &mut XrpcClient,
    resource: &str,
) -> Result<(ResourceMetadata, ServerMetadata), Error> {
    let resource = to_cstring(resource)?;
    let mut resource_out: sys::wf_oauth_resource_metadata = unsafe { std::mem::zeroed() };
    let mut server_out: sys::wf_oauth_server_metadata = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_discover(
            client.as_raw(),
            resource.as_ptr(),
            &mut resource_out,
            &mut server_out,
        )
    };
    // The C side fills outputs on failure too, so free them before reporting.
    if status != sys::WF_OK {
        unsafe {
            sys::wf_oauth_resource_metadata_free(&mut resource_out);
            sys::wf_oauth_server_metadata_free(&mut server_out);
        }
    }
    check(status)?;
    Ok((
        ResourceMetadata { raw: resource_out },
        ServerMetadata { raw: server_out },
    ))
}

/// What a PAR request asks for. Borrowed for the duration of the call.
#[derive(Debug, Clone, Copy)]
pub struct ParRequest<'a> {
    pub client_id: &'a str,
    pub redirect_uri: &'a str,
    pub scope: &'a str,
    pub state: &'a str,
    pub code_challenge: &'a str,
    /// Optional `login_hint`.
    pub login_hint: Option<&'a str>,
}

/// The PAR endpoint's answer. Owned by the wrapper.
pub struct ParResponse {
    raw: sys::wf_oauth_par_response,
}

impl ParResponse {
    /// The `request_uri` to pass to the authorization endpoint.
    pub fn request_uri(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.request_uri) }
    }

    pub fn expires_in(&self) -> i64 {
        self.raw.expires_in
    }
}

impl Drop for ParResponse {
    fn drop(&mut self) {
        unsafe { sys::wf_oauth_par_response_free(&mut self.raw) };
    }
}

/// Pushes an authorization request to `endpoint` with a DPoP proof. Public
/// clients only; a 2xx answer with a `request_uri` is required.
pub fn par(
    client: &mut XrpcClient,
    endpoint: &str,
    key: &DpopKey,
    request: &ParRequest<'_>,
) -> Result<ParResponse, Error> {
    let endpoint = to_cstring(endpoint)?;
    let client_id = to_cstring(request.client_id)?;
    let redirect_uri = to_cstring(request.redirect_uri)?;
    let scope = to_cstring(request.scope)?;
    let state = to_cstring(request.state)?;
    let code_challenge = to_cstring(request.code_challenge)?;
    let login_hint = request.login_hint.map(to_cstring).transpose()?;

    let c_request = sys::wf_oauth_par_request {
        client_id: client_id.as_ptr(),
        redirect_uri: redirect_uri.as_ptr(),
        scope: scope.as_ptr(),
        state: state.as_ptr(),
        code_challenge: code_challenge.as_ptr(),
        login_hint: login_hint
            .as_ref()
            .map_or(std::ptr::null(), |h| h.as_ptr()),
        response_mode: std::ptr::null(),
    };
    let mut out: sys::wf_oauth_par_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_par(
            client.as_raw(),
            endpoint.as_ptr(),
            key.as_raw(),
            &c_request,
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_par_response_free(&mut out) };
    }
    check(status)?;
    Ok(ParResponse { raw: out })
}

/// A token endpoint answer. Owned by the wrapper; the token strings are
/// secrets, so `Debug` redacts them.
pub struct TokenResponse {
    raw: sys::wf_oauth_token_response,
}

impl TokenResponse {
    pub fn access_token(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.access_token) }
    }

    pub fn refresh_token(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.refresh_token) }
    }

    /// The AT Protocol account DID this token is bound to.
    pub fn sub(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.sub) }
    }

    pub fn token_type(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.token_type) }
    }

    pub fn scope(&self) -> Result<Option<String>, Error> {
        unsafe { copy_field(self.raw.scope) }
    }

    pub fn expires_in(&self) -> i64 {
        self.raw.expires_in
    }
}

impl std::fmt::Debug for TokenResponse {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("TokenResponse")
            .field("access_token", &"<redacted>")
            .field("refresh_token", &"<redacted>")
            .field("sub", &self.sub().ok().flatten())
            .field("expires_in", &self.raw.expires_in)
            .finish()
    }
}

impl Drop for TokenResponse {
    fn drop(&mut self) {
        unsafe { sys::wf_oauth_token_response_free(&mut self.raw) };
    }
}

/// Exchanges an authorization code for tokens at `token_endpoint`, with the
/// PKCE verifier and a DPoP proof. Public clients only.
pub fn exchange_code(
    client: &mut XrpcClient,
    token_endpoint: &str,
    key: &DpopKey,
    client_id: &str,
    code: &str,
    redirect_uri: &str,
    code_verifier: &str,
) -> Result<TokenResponse, Error> {
    let token_endpoint = to_cstring(token_endpoint)?;
    let client_id = to_cstring(client_id)?;
    let code = to_cstring(code)?;
    let redirect_uri = to_cstring(redirect_uri)?;
    let code_verifier = to_cstring(code_verifier)?;
    let mut out: sys::wf_oauth_token_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_exchange_code(
            client.as_raw(),
            token_endpoint.as_ptr(),
            key.as_raw(),
            client_id.as_ptr(),
            code.as_ptr(),
            redirect_uri.as_ptr(),
            code_verifier.as_ptr(),
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_token_response_free(&mut out) };
    }
    check(status)?;
    Ok(TokenResponse { raw: out })
}

/// How a confidential client authenticates at the token and PAR endpoints.
/// Without a `signing_key` the client is public (`none`).
pub struct ClientAuth<'a> {
    pub client_id: &'a str,
    /// Required with `signing_key` (the `iss`/`aud` of the client assertion).
    pub authorization_server_issuer: Option<&'a str>,
    pub signing_key: Option<&'a DpopKey>,
    /// Required with `signing_key`: the `kid` the assertion names.
    pub key_id: Option<&'a str>,
}

/// Owns the C strings and the borrowed `wf_oauth_client_auth` built from a
/// `ClientAuth`. The C struct borrows both, so they must live until the call
/// returns.
struct CAuth {
    client_id: CString,
    issuer: Option<CString>,
    key_id: Option<CString>,
}

impl CAuth {
    fn new(auth: &ClientAuth<'_>) -> Result<Self, Error> {
        Ok(CAuth {
            client_id: to_cstring(auth.client_id)?,
            issuer: auth.authorization_server_issuer.map(to_cstring).transpose()?,
            key_id: auth.key_id.map(to_cstring).transpose()?,
        })
    }

    fn as_c(&self, auth: &ClientAuth<'_>) -> sys::wf_oauth_client_auth {
        sys::wf_oauth_client_auth {
            client_id: self.client_id.as_ptr(),
            authorization_server_issuer: self
                .issuer
                .as_ref()
                .map_or(std::ptr::null(), |s| s.as_ptr()),
            signing_key: auth
                .signing_key
                .map_or(std::ptr::null(), |k| k.as_raw()),
            key_id: self.key_id.as_ref().map_or(std::ptr::null(), |s| s.as_ptr()),
        }
    }
}

/// Refreshes a public client's tokens. The new subject must match `expected_sub`.
pub fn refresh(
    client: &mut XrpcClient,
    token_endpoint: &str,
    key: &DpopKey,
    client_id: &str,
    refresh_token: &str,
    expected_sub: &str,
) -> Result<TokenResponse, Error> {
    let token_endpoint = to_cstring(token_endpoint)?;
    let client_id = to_cstring(client_id)?;
    let refresh_token = to_cstring(refresh_token)?;
    let expected_sub = to_cstring(expected_sub)?;
    let mut out: sys::wf_oauth_token_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_refresh(
            client.as_raw(),
            token_endpoint.as_ptr(),
            key.as_raw(),
            client_id.as_ptr(),
            refresh_token.as_ptr(),
            expected_sub.as_ptr(),
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_token_response_free(&mut out) };
    }
    check(status)?;
    Ok(TokenResponse { raw: out })
}

/// PAR with client authentication. A confidential client signs a
/// `private_key_jwt` assertion with `auth.signing_key`.
pub fn par_with_auth(
    client: &mut XrpcClient,
    endpoint: &str,
    key: &DpopKey,
    auth: &ClientAuth<'_>,
    request: &ParRequest<'_>,
) -> Result<ParResponse, Error> {
    let endpoint = to_cstring(endpoint)?;
    let owned = CAuth::new(auth)?;
    let c_auth = owned.as_c(auth);
    let client_id = to_cstring(request.client_id)?;
    let redirect_uri = to_cstring(request.redirect_uri)?;
    let scope = to_cstring(request.scope)?;
    let state = to_cstring(request.state)?;
    let code_challenge = to_cstring(request.code_challenge)?;
    let login_hint = request.login_hint.map(to_cstring).transpose()?;
    let c_request = sys::wf_oauth_par_request {
        client_id: client_id.as_ptr(),
        redirect_uri: redirect_uri.as_ptr(),
        scope: scope.as_ptr(),
        state: state.as_ptr(),
        code_challenge: code_challenge.as_ptr(),
        login_hint: login_hint.as_ref().map_or(std::ptr::null(), |h| h.as_ptr()),
        response_mode: std::ptr::null(),
    };
    let mut out: sys::wf_oauth_par_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_par_with_auth(
            client.as_raw(),
            endpoint.as_ptr(),
            key.as_raw(),
            &c_auth,
            &c_request,
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_par_response_free(&mut out) };
    }
    check(status)?;
    Ok(ParResponse { raw: out })
}

/// Exchanges an authorization code with client authentication, for a
/// confidential client. `auth.signing_key` signs the `private_key_jwt` assertion.
pub fn exchange_code_with_auth(
    client: &mut XrpcClient,
    token_endpoint: &str,
    key: &DpopKey,
    auth: &ClientAuth<'_>,
    code: &str,
    redirect_uri: &str,
    code_verifier: &str,
) -> Result<TokenResponse, Error> {
    let token_endpoint = to_cstring(token_endpoint)?;
    let owned = CAuth::new(auth)?;
    let c_auth = owned.as_c(auth);
    let code = to_cstring(code)?;
    let redirect_uri = to_cstring(redirect_uri)?;
    let code_verifier = to_cstring(code_verifier)?;
    let mut out: sys::wf_oauth_token_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_exchange_code_with_auth(
            client.as_raw(),
            token_endpoint.as_ptr(),
            key.as_raw(),
            &c_auth,
            code.as_ptr(),
            redirect_uri.as_ptr(),
            code_verifier.as_ptr(),
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_token_response_free(&mut out) };
    }
    check(status)?;
    Ok(TokenResponse { raw: out })
}

/// Refreshes tokens with client authentication, for a confidential client.
/// The new subject must match `expected_sub`.
pub fn refresh_with_auth(
    client: &mut XrpcClient,
    token_endpoint: &str,
    key: &DpopKey,
    auth: &ClientAuth<'_>,
    refresh_token: &str,
    expected_sub: &str,
) -> Result<TokenResponse, Error> {
    let token_endpoint = to_cstring(token_endpoint)?;
    let owned = CAuth::new(auth)?;
    let c_auth = owned.as_c(auth);
    let refresh_token = to_cstring(refresh_token)?;
    let expected_sub = to_cstring(expected_sub)?;
    let mut out: sys::wf_oauth_token_response = unsafe { std::mem::zeroed() };
    let status = unsafe {
        sys::wf_oauth_refresh_with_auth(
            client.as_raw(),
            token_endpoint.as_ptr(),
            key.as_raw(),
            &c_auth,
            refresh_token.as_ptr(),
            expected_sub.as_ptr(),
            &mut out,
        )
    };
    if status != sys::WF_OK {
        unsafe { sys::wf_oauth_token_response_free(&mut out) };
    }
    check(status)?;
    Ok(TokenResponse { raw: out })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_transport::{self, Canned};

    const PDS: &str = "https://pds.example";

    const RESOURCE_JSON: &str = r#"{
        "resource": "https://pds.example",
        "authorization_servers": ["https://pds.example"],
        "scopes_supported": ["atproto"]
    }"#;

    const SERVER_JSON: &str = r#"{
        "issuer": "https://pds.example",
        "authorization_endpoint": "https://pds.example/oauth/authorize",
        "token_endpoint": "https://pds.example/oauth/token",
        "pushed_authorization_request_endpoint": "https://pds.example/oauth/par",
        "response_types_supported": ["code"],
        "grant_types_supported": ["authorization_code", "refresh_token"],
        "code_challenge_methods_supported": ["S256"],
        "token_endpoint_auth_methods_supported": ["none", "private_key_jwt"],
        "token_endpoint_auth_signing_alg_values_supported": ["ES256"],
        "scopes_supported": ["atproto", "transition:generic"],
        "dpop_signing_alg_values_supported": ["ES256"],
        "protected_resources": ["https://pds.example"],
        "authorization_response_iss_parameter_supported": true,
        "require_pushed_authorization_requests": true,
        "client_id_metadata_document_supported": true
    }"#;

    const PAR_JSON: &str =
        r#"{"request_uri": "urn:ietf:params:oauth:request_uri:abc", "expires_in": 60}"#;

    const TOKEN_JSON: &str = r#"{
        "access_token": "secret-access",
        "token_type": "DPoP",
        "sub": "did:plc:abc234",
        "scope": "atproto transition:generic",
        "refresh_token": "secret-refresh",
        "expires_in": 300
    }"#;

    fn client() -> XrpcClient {
        XrpcClient::new(PDS).expect("client")
    }

    fn request() -> ParRequest<'static> {
        ParRequest {
            client_id: "https://app.example/client-metadata.json",
            redirect_uri: "https://app.example/callback",
            scope: "atproto transition:generic",
            state: "state-1",
            code_challenge: "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM",
            login_hint: None,
        }
    }

    #[test]
    fn discovers_resource_and_server() {
        let mut client = client();
        let mut canned = Canned::new(404, "{}");
        canned.routes = vec![
            (
                "/.well-known/oauth-protected-resource".into(),
                200,
                RESOURCE_JSON.into(),
            ),
            (
                "/.well-known/oauth-authorization-server".into(),
                200,
                SERVER_JSON.into(),
            ),
        ];
        test_transport::install(client.as_raw(), &mut canned);
        let (resource, server) = discover(&mut client, PDS).expect("discover");
        test_transport::uninstall(client.as_raw());

        assert_eq!(resource.resource().unwrap().as_deref(), Some(PDS));
        assert_eq!(
            resource.authorization_servers().unwrap(),
            vec![PDS.to_string()]
        );
        assert_eq!(server.issuer().unwrap().as_deref(), Some(PDS));
        assert_eq!(
            server.token_endpoint().unwrap().as_deref(),
            Some("https://pds.example/oauth/token")
        );
        assert_eq!(
            server.pushed_authorization_request_endpoint().unwrap().as_deref(),
            Some("https://pds.example/oauth/par")
        );
        assert!(server
            .scopes_supported()
            .unwrap()
            .contains(&"atproto".to_string()));
        assert!(canned
            .seen_urls
            .iter()
            .any(|u| u.ends_with("/.well-known/oauth-protected-resource")));
    }

    #[test]
    fn discovery_rejects_a_server_with_the_wrong_issuer() {
        let mut client = client();
        let mut canned = Canned::new(404, "{}");
        canned.routes = vec![
            (
                "/.well-known/oauth-protected-resource".into(),
                200,
                RESOURCE_JSON.into(),
            ),
            (
                "/.well-known/oauth-authorization-server".into(),
                200,
                SERVER_JSON.replace("\"issuer\": \"https://pds.example\"", "\"issuer\": \"https://evil.example\""),
            ),
        ];
        test_transport::install(client.as_raw(), &mut canned);
        let err = discover(&mut client, PDS).err().expect("must fail");
        test_transport::uninstall(client.as_raw());
        assert_eq!(err.code(), "WF_ERR_PARSE");
    }

    #[test]
    fn par_posts_the_request_and_returns_a_request_uri() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(201, PAR_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let par = par(&mut client, "https://pds.example/oauth/par", &key, &request())
            .expect("par");
        test_transport::uninstall(client.as_raw());

        assert_eq!(
            par.request_uri().unwrap().as_deref(),
            Some("urn:ietf:params:oauth:request_uri:abc")
        );
        assert_eq!(par.expires_in(), 60);
        assert_eq!(canned.seen_urls, vec!["https://pds.example/oauth/par"]);
        let body = &canned.seen_bodies[0];
        assert!(body.contains("client_id="), "body: {body}");
        assert!(body.contains("code_challenge=E9Melhoa"), "body: {body}");
        assert!(body.contains("state=state-1"), "body: {body}");
    }

    #[test]
    fn par_error_status_is_an_http_error() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(400, r#"{"error":"invalid_request"}"#);
        test_transport::install(client.as_raw(), &mut canned);
        let err = par(&mut client, "https://pds.example/oauth/par", &key, &request())
            .err()
            .expect("must fail");
        test_transport::uninstall(client.as_raw());
        assert_eq!(err.code(), "WF_ERR_HTTP");
    }

    #[test]
    fn exchange_code_returns_tokens_bound_to_the_subject() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(200, TOKEN_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let tokens = exchange_code(
            &mut client,
            "https://pds.example/oauth/token",
            &key,
            "https://app.example/client-metadata.json",
            "code-1",
            "https://app.example/callback",
            "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
        )
        .expect("exchange");
        test_transport::uninstall(client.as_raw());

        assert_eq!(tokens.access_token().unwrap().as_deref(), Some("secret-access"));
        assert_eq!(tokens.refresh_token().unwrap().as_deref(), Some("secret-refresh"));
        assert_eq!(tokens.sub().unwrap().as_deref(), Some("did:plc:abc234"));
        assert_eq!(tokens.expires_in(), 300);
        let body = &canned.seen_bodies[0];
        assert!(body.contains("grant_type=authorization_code"), "body: {body}");
        assert!(body.contains("code_verifier=dBjftJeZ4"), "body: {body}");

        let debug = format!("{tokens:?}");
        assert!(!debug.contains("secret-access"));
        assert!(!debug.contains("secret-refresh"));
    }

    #[test]
    fn refresh_returns_tokens_for_the_expected_subject() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(200, TOKEN_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let tokens = refresh(
            &mut client,
            "https://pds.example/oauth/token",
            &key,
            "https://app.example/client-metadata.json",
            "old-refresh",
            "did:plc:abc234",
        )
        .expect("refresh");
        test_transport::uninstall(client.as_raw());

        assert_eq!(tokens.sub().unwrap().as_deref(), Some("did:plc:abc234"));
        let body = &canned.seen_bodies[0];
        assert!(body.contains("grant_type=refresh_token"), "body: {body}");
        assert!(body.contains("refresh_token=old-refresh"), "body: {body}");
    }

    #[test]
    fn refresh_rejects_a_token_for_another_subject() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(200, TOKEN_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let result = refresh(
            &mut client,
            "https://pds.example/oauth/token",
            &key,
            "https://app.example/client-metadata.json",
            "old-refresh",
            "did:plc:someone-else",
        );
        test_transport::uninstall(client.as_raw());
        assert!(result.is_err(), "a token for another DID must be refused");
    }

    #[test]
    fn par_with_a_private_key_sends_a_client_assertion() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let signing = DpopKey::generate().expect("signing key");
        let auth = ClientAuth {
            client_id: "https://app.example/client-metadata.json",
            authorization_server_issuer: Some(PDS),
            signing_key: Some(&signing),
            key_id: Some("key-1"),
        };
        let mut canned = Canned::new(201, PAR_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let par = par_with_auth(
            &mut client,
            "https://pds.example/oauth/par",
            &key,
            &auth,
            &request(),
        )
        .expect("par");
        test_transport::uninstall(client.as_raw());

        assert_eq!(par.expires_in(), 60);
        let body = &canned.seen_bodies[0];
        assert!(
            body.contains("client_assertion_type="),
            "body: {body}"
        );
        assert!(body.contains("client_assertion="), "body: {body}");
    }

    #[test]
    fn par_retries_once_with_the_server_dpop_nonce() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let mut canned = Canned::new(201, PAR_JSON);
        canned.queue = vec![
            (
                400,
                r#"{"error":"use_dpop_nonce"}"#.into(),
                Some("server-nonce-1".into()),
            ),
            (201, PAR_JSON.into(), None),
        ];
        test_transport::install(client.as_raw(), &mut canned);
        let par = par(&mut client, "https://pds.example/oauth/par", &key, &request())
            .expect("par after nonce retry");
        test_transport::uninstall(client.as_raw());

        assert_eq!(par.expires_in(), 60);
        assert_eq!(canned.seen_urls.len(), 2, "exactly one retry");
    }

    #[test]
    fn exchange_with_a_private_key_sends_a_client_assertion() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let signing = DpopKey::generate().expect("signing key");
        let auth = ClientAuth {
            client_id: "https://app.example/client-metadata.json",
            authorization_server_issuer: Some(PDS),
            signing_key: Some(&signing),
            key_id: Some("key-1"),
        };
        let mut canned = Canned::new(200, TOKEN_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let tokens = exchange_code_with_auth(
            &mut client,
            "https://pds.example/oauth/token",
            &key,
            &auth,
            "code-1",
            "https://app.example/callback",
            "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk",
        )
        .expect("exchange");
        test_transport::uninstall(client.as_raw());

        assert_eq!(tokens.sub().unwrap().as_deref(), Some("did:plc:abc234"));
        let body = &canned.seen_bodies[0];
        assert!(body.contains("client_assertion="), "body: {body}");
        assert!(body.contains("code_verifier=dBjftJeZ4"), "body: {body}");
    }

    #[test]
    fn refresh_with_a_private_key_sends_a_client_assertion() {
        let mut client = client();
        let key = DpopKey::generate().expect("key");
        let signing = DpopKey::generate().expect("signing key");
        let auth = ClientAuth {
            client_id: "https://app.example/client-metadata.json",
            authorization_server_issuer: Some(PDS),
            signing_key: Some(&signing),
            key_id: Some("key-1"),
        };
        let mut canned = Canned::new(200, TOKEN_JSON);
        test_transport::install(client.as_raw(), &mut canned);
        let tokens = refresh_with_auth(
            &mut client,
            "https://pds.example/oauth/token",
            &key,
            &auth,
            "old-refresh",
            "did:plc:abc234",
        )
        .expect("refresh");
        test_transport::uninstall(client.as_raw());

        assert_eq!(tokens.sub().unwrap().as_deref(), Some("did:plc:abc234"));
        let body = &canned.seen_bodies[0];
        assert!(body.contains("client_assertion="), "body: {body}");
        assert!(body.contains("grant_type=refresh_token"), "body: {body}");
    }
}
