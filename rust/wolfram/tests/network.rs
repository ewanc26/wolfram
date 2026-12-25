//! The XRPC client and sessions over a real socket: libwolfram's own transport
//! against a server on the loopback interface, with no test handler.

use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpListener;
use std::thread::{self, JoinHandle};

use wolfram::session::Session;
use wolfram::xrpc::XrpcClient;

/// What one request carried.
struct Seen {
    line: String,
    authorization: String,
}

/// Answers one connection per reply, in order, then stops.
fn serve(replies: Vec<(u16, &'static str)>) -> (String, JoinHandle<Vec<Seen>>) {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let url = format!("http://{}", listener.local_addr().unwrap());
    let server = thread::spawn(move || {
        replies
            .into_iter()
            .map(|(status, body)| {
                let (stream, _) = listener.accept().unwrap();
                let mut reader = BufReader::new(stream);
                let mut seen = Seen {
                    line: String::new(),
                    authorization: String::new(),
                };
                reader.read_line(&mut seen.line).unwrap();
                let mut length = 0;
                loop {
                    let mut header = String::new();
                    reader.read_line(&mut header).unwrap();
                    let Some((name, value)) = header.trim_end().split_once(':') else {
                        break;
                    };
                    if name.eq_ignore_ascii_case("authorization") {
                        seen.authorization = value.trim().to_owned();
                    } else if name.eq_ignore_ascii_case("content-length") {
                        length = value.trim().parse().unwrap();
                    }
                }
                reader.read_exact(&mut vec![0; length]).unwrap();
                write!(
                    reader.get_mut(),
                    "HTTP/1.1 {status} X\r\nContent-Type: application/json\r\n\
                     Content-Length: {}\r\nConnection: close\r\n\r\n{body}",
                    body.len()
                )
                .unwrap();
                seen
            })
            .collect()
    });
    (url, server)
}

const FIRST: &str = r#"{"accessJwt":"access.one","refreshJwt":"refresh.one","handle":"example.test","did":"did:plc:abc123"}"#;
const SECOND: &str = r#"{"accessJwt":"access.two","refreshJwt":"refresh.two","handle":"example.test","did":"did:plc:abc123"}"#;

#[test]
fn a_query_reaches_the_server() {
    let (url, server) = serve(vec![(200, r#"{"ok":true}"#)]);
    let mut client = XrpcClient::new(&url).unwrap();
    client.query("io.example.ping", &[("msg", "a b")]).unwrap();
    let seen = server.join().unwrap();
    assert!(
        seen[0]
            .line
            .starts_with("GET /xrpc/io.example.ping?msg=a%20b "),
        "{}",
        seen[0].line
    );
}

#[test]
fn login_then_refresh_rotates_both_tokens() {
    let (url, server) = serve(vec![(200, FIRST), (200, SECOND), (200, "{}")]);
    let mut session = Session::new(&url).unwrap();
    session.login("example.test", "pw").unwrap();
    session.refresh().unwrap();
    let data = session.data().unwrap().unwrap();
    assert_eq!(data.access_jwt, "access.two");
    assert_eq!(data.refresh_jwt, "refresh.two");
    session.query("io.example.ping", &[]).unwrap();

    let seen = server.join().unwrap();
    assert!(seen[1].line.contains("com.atproto.server.refreshSession"));
    assert_eq!(seen[1].authorization, "Bearer refresh.one");
    assert_eq!(seen[2].authorization, "Bearer access.two");
}

#[test]
fn a_refused_refresh_drops_the_session() {
    let (url, server) = serve(vec![(200, FIRST), (401, r#"{"error":"ExpiredToken"}"#)]);
    let mut session = Session::new(&url).unwrap();
    session.login("example.test", "pw").unwrap();
    assert!(session.refresh().is_err());
    assert_eq!(session.data().unwrap(), None);
    server.join().unwrap();
}
