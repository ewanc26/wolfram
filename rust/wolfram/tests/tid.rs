//! TID checks through the Rust binding. There is no shared TID vector file yet,
//! so the expected values here are fixed by the TID spec (the s32 alphabet's
//! zero digit is '2') or are round-trip and ordering properties, not values
//! copied from this library's output.

use wolfram::tid;

#[test]
fn zero_timestamp_and_clock_is_all_twos() {
    assert_eq!(tid::from_time(0, 0).unwrap(), "2222222222222");
}

#[test]
fn encode_and_decode_round_trip() {
    for value in [0u64, 1, 1 << 10, 0x1234_5678_9abc, u64::MAX >> 1] {
        let s = tid::encode(value).unwrap();
        assert_eq!(s.len(), tid::TID_LEN, "{value}");
        assert_eq!(tid::decode(&s).unwrap(), value, "{value}");
    }
}

#[test]
fn timestamp_and_clockid_come_back_out() {
    let ts = 1_700_000_000_123_456u64;
    let s = tid::from_time(ts, 42).unwrap();
    assert_eq!(tid::timestamp_micros(&s).unwrap(), ts);
    assert_eq!(tid::clockid(&s).unwrap(), 42);
}

#[test]
fn now_is_strictly_increasing() {
    let mut prev = tid::decode(&tid::now().unwrap()).unwrap();
    for _ in 0..1000 {
        let next = tid::decode(&tid::now().unwrap()).unwrap();
        assert!(next > prev, "TIDs must be strictly monotonic");
        prev = next;
    }
}

#[test]
fn malformed_tids_are_invalid_arg() {
    for bad in ["", "too_short", "222222222222!", "22222222222222"] {
        let err = tid::decode(bad).expect_err(bad);
        assert_eq!(err.code(), "WF_ERR_INVALID_ARG", "{bad:?}");
    }
    // An interior NUL cannot be passed to C at all.
    assert_eq!(
        tid::decode("222\u{0}22222222222").unwrap_err().code(),
        "WF_ERR_INVALID_ARG"
    );
}
