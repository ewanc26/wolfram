//! TID record keys (`include/wolfram/tid.h`): a 13-character sortable base32
//! string carrying a 64-bit `(timestamp_micros << 10) | clockid` value.

use std::ffi::{CStr, CString};
use std::os::raw::c_char;

use wolfram_sys as sys;

use crate::error::{check, Error};

/// Length of a TID string, without the NUL.
pub const TID_LEN: usize = sys::WF_TID_LEN as usize;

/// Mints the next monotonic TID for this process. Strictly greater than any
/// TID this process returned earlier. Thread-safe (the C clock is mutex-guarded).
pub fn now() -> Result<String, Error> {
    // The C header declares `char out[15]`: 13 characters plus NUL, with slack.
    let mut buf = [0 as c_char; 15];
    check(unsafe { sys::wf_tid_now(buf.as_mut_ptr()) })?;
    read_buf(&buf)
}

/// Builds a TID from an explicit timestamp (microseconds since the Unix epoch)
/// and clockid. The clockid is masked to 10 bits. Pure: no clock is consulted.
pub fn from_time(timestamp_micros: u64, clockid: u32) -> Result<String, Error> {
    let mut buf = [0 as c_char; 15];
    check(unsafe { sys::wf_tid_from_time(timestamp_micros, clockid, buf.as_mut_ptr()) })?;
    read_buf(&buf)
}

/// Encodes a raw 64-bit TID value as its 13-character string form.
pub fn encode(value: u64) -> Result<String, Error> {
    let mut buf = [0 as c_char; 15];
    check(unsafe { sys::wf_tid_encode(value, buf.as_mut_ptr()) })?;
    read_buf(&buf)
}

/// Decodes a TID string to its raw 64-bit value. Fails with `WF_ERR_INVALID_ARG`
/// if the string is not exactly 13 characters of the s32 alphabet.
pub fn decode(tid: &str) -> Result<u64, Error> {
    let c = to_cstring(tid)?;
    let mut value = 0u64;
    check(unsafe { sys::wf_tid_decode(c.as_ptr(), &mut value) })?;
    Ok(value)
}

/// The timestamp (microseconds since the Unix epoch) embedded in a TID.
/// Fails if the TID does not decode.
pub fn timestamp_micros(tid: &str) -> Result<u64, Error> {
    decode(tid)?;
    let c = to_cstring(tid)?;
    Ok(unsafe { sys::wf_tid_timestamp_micros(c.as_ptr()) })
}

/// The clockid (0..1023) embedded in a TID. Fails if the TID does not decode.
pub fn clockid(tid: &str) -> Result<u32, Error> {
    decode(tid)?;
    let c = to_cstring(tid)?;
    Ok(unsafe { sys::wf_tid_clockid(c.as_ptr()) })
}

fn to_cstring(s: &str) -> Result<CString, Error> {
    CString::new(s).map_err(|_| Error::from_status(sys::WF_ERR_INVALID_ARG))
}

fn read_buf(buf: &[c_char; 15]) -> Result<String, Error> {
    let s = CStr::from_bytes_until_nul(bytemuck_cast(buf))
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))?;
    Ok(s.to_str()
        .map_err(|_| Error::from_status(sys::WF_ERR_INTERNAL))?
        .to_owned())
}

/// Reinterprets `c_char` bytes as `u8` for `CStr`. Both are one byte wide.
fn bytemuck_cast(buf: &[c_char; 15]) -> &[u8] {
    unsafe { std::slice::from_raw_parts(buf.as_ptr().cast::<u8>(), buf.len()) }
}
