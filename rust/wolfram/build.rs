//! Gives this crate's own binaries and tests the libwolfram rpath. The
//! `-sys` crate's `rustc-link-arg` does not reach dependents, so the directory
//! is read from its `links` metadata instead.

fn main() {
    if let Ok(lib_dir) = std::env::var("DEP_WOLFRAM_LIB_DIR") {
        println!("cargo:rustc-link-arg=-Wl,-rpath,{lib_dir}");
    }
}
