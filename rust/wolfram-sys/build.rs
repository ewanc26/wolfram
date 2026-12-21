//! Locates the libwolfram build, generates the raw bindings with bindgen and
//! tells Cargo how to link the shared library.
//!
//! Environment:
//! - `WOLFRAM_LIB_DIR`: directory holding `libwolfram` (default: `<repo>/build`,
//!   the CMake build directory at the repository root).
//! - `WOLFRAM_INCLUDE_DIR`: directory holding `wolfram/*.h` (default:
//!   `<repo>/include`).
//!
//! Build libwolfram first, e.g. `cmake -S . -B build && cmake --build build`.

use std::env;
use std::path::PathBuf;

fn main() {
    println!("cargo:rerun-if-env-changed=WOLFRAM_LIB_DIR");
    println!("cargo:rerun-if-env-changed=WOLFRAM_INCLUDE_DIR");
    println!("cargo:rerun-if-changed=wrapper.h");

    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let repo_root = manifest_dir.join("../..");

    let lib_dir = env::var_os("WOLFRAM_LIB_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| repo_root.join("build"));
    let include_dir = env::var_os("WOLFRAM_INCLUDE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| repo_root.join("include"));

    if !include_dir.join("wolfram").join("tid.h").is_file() {
        panic!(
            "wolfram headers not found under {}; set WOLFRAM_INCLUDE_DIR",
            include_dir.display()
        );
    }
    if !lib_dir.is_dir() {
        panic!(
            "libwolfram directory {} does not exist; build the C library first \
             (cmake -S . -B build && cmake --build build) or set WOLFRAM_LIB_DIR",
            lib_dir.display()
        );
    }

    // Link the shared library. The rpath lets binaries built against it run
    // without DYLD_LIBRARY_PATH / LD_LIBRARY_PATH.
    let lib_dir_str = lib_dir.display().to_string();
    println!("cargo:rustc-link-search=native={lib_dir_str}");
    println!("cargo:rustc-link-lib=dylib=wolfram");
    println!("cargo:rustc-link-arg=-Wl,-rpath,{lib_dir_str}");
    // cJSON's header, which the C build fetches into its _deps tree. Public
    // headers such as agent.h include it.
    let cjson_dir = env::var_os("WOLFRAM_CJSON_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| lib_dir.join("_deps").join("cjson-src"));
    println!("cargo:rerun-if-env-changed=WOLFRAM_CJSON_DIR");
    if !cjson_dir.join("cJSON.h").is_file() {
        panic!(
            "cJSON.h not found under {}; build libwolfram first or set WOLFRAM_CJSON_DIR",
            cjson_dir.display()
        );
    }

    // Exported to dependents (the safe `wolfram` crate) as DEP_WOLFRAM_LIB_DIR,
    // since rustc-link-arg does not propagate to them.
    println!("cargo:lib_dir={lib_dir_str}");

    let bindings = bindgen::Builder::default()
        .header("wrapper.h")
        .clang_arg(format!("-I{}", include_dir.display()))
        // agent.h includes cJSON.h, which the C build fetches into _deps.
        .clang_arg(format!("-I{}", cjson_dir.display()))
        // Status codes and constants become plain `u32`/`usize` consts rather
        // than a Rust enum: C can return a value this crate does not name, and
        // a Rust enum would make that undefined behaviour.
        .default_enum_style(bindgen::EnumVariation::Consts)
        // Variants keep their C names (WF_ERR_PARSE, not wf_status_WF_ERR_PARSE).
        .prepend_enum_name(false)
        .allowlist_function("wf_.*")
        .allowlist_type("wf_.*")
        // Covers macros, plain constants and enum variants (WF_OK, WF_ERR_*).
        .allowlist_item("WF_.*")
        .derive_debug(true)
        .derive_copy(true)
        .derive_default(true)
        .layout_tests(false)
        .generate()
        .expect("bindgen failed to generate bindings for libwolfram");

    let out = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR")).join("bindings.rs");
    bindings
        .write_to_file(out)
        .expect("failed to write bindings.rs");
}
