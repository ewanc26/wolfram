//! The update contract run through the Rust binding against Wolfram's shared
//! vectors in `test/vectors/update/`: the same bytes the C suite, the Node
//! addon and Platinum's TypeScript port use. Expected values come from those
//! files, never from this library's own output.

use std::cmp::Ordering;
use std::fs;
use std::path::PathBuf;

use serde_json::Value;
use wolfram::update::{self, Policy, Verifier};
use wolfram::Error;

fn vectors(name: &str) -> Value {
    let path: PathBuf = [
        env!("CARGO_MANIFEST_DIR"),
        "..",
        "..",
        "test",
        "vectors",
        name,
    ]
    .iter()
    .collect();
    let text = fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    serde_json::from_str(&text).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

fn assert_status(err: Error, code: &str, what: &str) {
    assert_eq!(err.code(), code, "{what}: {err}");
}

#[test]
fn compare_versions_runs_the_semver_vectors() {
    let v = vectors("update/versions.json");
    for case in v["compare"].as_array().expect("compare") {
        let a = case["a"].as_str().unwrap();
        let b = case["b"].as_str().unwrap();
        let sign = case["sign"].as_i64().unwrap();
        let want = match sign {
            -1 => Ordering::Less,
            0 => Ordering::Equal,
            _ => Ordering::Greater,
        };
        assert_eq!(update::compare_versions(a, b).unwrap(), want, "{a} vs {b}");
        // Antisymmetry, as the C suite checks.
        assert_eq!(
            update::compare_versions(b, a).unwrap(),
            want.reverse(),
            "{b} vs {a}"
        );
        assert!(update::version_valid(a), "{a} should be valid");
    }
    for bad in v["invalid"].as_array().expect("invalid") {
        let bad = bad.as_str().unwrap();
        let err = update::compare_versions(bad, "1.0.0").expect_err(bad);
        assert_status(err, "WF_ERR_PARSE", bad);
        assert!(!update::version_valid(bad), "{bad} should be invalid");
    }
}

#[test]
fn sha256_runs_the_fips_known_answers() {
    let v = vectors("update/sha256.json");
    for case in v["vectors"].as_array().expect("vectors") {
        let name = case["name"].as_str().unwrap();
        let input: Vec<u8> = if let Some(hex) = case.get("input_hex") {
            decode_hex(hex.as_str().unwrap())
        } else {
            let rep = &case["repeat"];
            let byte = u8::from_str_radix(rep["byte_hex"].as_str().unwrap(), 16).unwrap();
            vec![byte; rep["count"].as_u64().unwrap() as usize]
        };
        let want = case["sha256"].as_str().unwrap();
        assert_eq!(hex_lower(&update::sha256(&input)), want, "{name}");
        assert_eq!(
            hex_lower(&update::sha256_from_hex(want).unwrap()),
            want,
            "{name}"
        );
    }
}

#[test]
fn sha256_from_hex_rejects_bad_digests() {
    let short = "ba7816bf";
    assert_status(
        update::sha256_from_hex(short).unwrap_err(),
        "WF_ERR_PARSE",
        "short",
    );
    let not_hex = "z".repeat(64);
    assert_status(
        update::sha256_from_hex(&not_hex).unwrap_err(),
        "WF_ERR_PARSE",
        "non-hex",
    );
}

#[test]
fn parse_manifest_runs_the_manifest_vectors() {
    let v = vectors("update/manifest.json");
    for case in v["vectors"].as_array().expect("vectors") {
        let name = case["name"].as_str().unwrap();
        let body = serde_json::to_string(&case["manifest"]).unwrap();
        let policy = policy_of(&case["policy"]);
        match case["expect"].as_str().unwrap() {
            "ok" => {
                let m = update::parse_manifest(&body, &policy)
                    .unwrap_or_else(|e| panic!("{name}: {e}"));
                let want = &case["manifest"];
                assert_eq!(m.app, want["app"].as_str().unwrap(), "{name}");
                assert_eq!(m.version, want["version"].as_str().unwrap(), "{name}");
                assert_eq!(
                    m.asset.size,
                    want["asset"]["size"].as_u64().unwrap(),
                    "{name}"
                );
                assert_eq!(
                    hex_lower(&m.asset.sha256),
                    want["asset"]["sha256"].as_str().unwrap().to_lowercase(),
                    "{name}"
                );
                let expect_sig = case
                    .get("has_signature")
                    .and_then(Value::as_bool)
                    .unwrap_or(false);
                assert_eq!(m.has_signature, expect_sig, "{name}");
            }
            "parse_error" => assert_status(
                update::parse_manifest(&body, &policy).expect_err(name),
                "WF_ERR_PARSE",
                name,
            ),
            "validation_error" => assert_status(
                update::parse_manifest(&body, &policy).expect_err(name),
                "WF_ERR_VALIDATION",
                name,
            ),
            other => panic!("{name}: unknown expect {other}"),
        }
    }
}

#[test]
fn verifier_accepts_the_asset_and_rejects_a_wrong_one() {
    // One manifest entry's digest is "abc"; the asset bytes are "abc".
    let body = r#"{
        "schema": 1, "app": "cobalt", "version": "0.6.0",
        "asset": {
            "name": "cobalt-0.6.0.wuhb",
            "url": "https://example.com/cobalt-0.6.0.wuhb",
            "size": 3,
            "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        }
    }"#;
    let m = update::parse_manifest(body, &Policy::default()).unwrap();

    let mut ok = Verifier::new(&m.asset);
    ok.feed(b"ab").unwrap();
    ok.feed(b"c").unwrap();
    ok.finish().unwrap();

    let mut wrong = Verifier::new(&m.asset);
    wrong.feed(b"abd").unwrap();
    assert_status(
        wrong.finish().unwrap_err(),
        "WF_ERR_VALIDATION",
        "wrong bytes",
    );

    let mut long = Verifier::new(&m.asset);
    assert_status(
        long.feed(b"abcd").unwrap_err(),
        "WF_ERR_VALIDATION",
        "too many bytes",
    );
}

fn policy_of(p: &Value) -> Policy {
    if p.is_null() {
        return Policy::default();
    }
    Policy {
        max_size: p.get("max_size").and_then(Value::as_u64),
        app: p.get("app").and_then(Value::as_str).map(str::to_owned),
        url_prefix: p
            .get("url_prefix")
            .and_then(Value::as_str)
            .map(str::to_owned),
    }
}

fn decode_hex(s: &str) -> Vec<u8> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap())
        .collect()
}

fn hex_lower(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

#[test]
fn verify_signature_runs_the_ed25519_vectors() {
    let v = vectors("ed25519.json");
    let case_of = |case: &Value| {
        let public: [u8; update::PUBLIC_KEY_LEN] = decode_hex(case["public"].as_str().unwrap())
            .try_into()
            .unwrap();
        let message = decode_hex(case["message_hex"].as_str().unwrap());
        let signature = case["signature"].as_str().unwrap().to_owned();
        let note = case["note"].as_str().unwrap().to_owned();
        (public, message, signature, note)
    };

    for case in v["valid"].as_array().expect("valid") {
        let (public, message, signature, note) = case_of(case);
        for text in [signature.clone(), format!("{signature}\n")] {
            update::verify_signature(&message, text.as_bytes(), &public).expect(&note);
        }
    }
    for case in v["invalid"].as_array().expect("invalid") {
        let (public, message, signature, note) = case_of(case);
        let err =
            update::verify_signature(&message, signature.as_bytes(), &public).expect_err(&note);
        assert!(
            matches!(err.code(), "WF_ERR_PARSE" | "WF_ERR_VALIDATION"),
            "{note}: {err}"
        );
    }

    let (public, message, signature, _) = case_of(&v["valid"][0]);
    let short = update::verify_signature(&message, &signature.as_bytes()[1..], &public);
    assert_status(short.unwrap_err(), "WF_ERR_PARSE", "short signature text");
}
