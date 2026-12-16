// Compiles gate.c against the extracted check (DOVI_RPU_CHECK_DIR holds
// dovi_rpu_check.inc).
fn main() {
    let out = std::env::var("OUT_DIR").unwrap();
    let inc = std::env::var("DOVI_RPU_CHECK_DIR").expect("DOVI_RPU_CHECK_DIR");
    let ok = std::process::Command::new("cc")
        .args(["-O2", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", &inc, "-c", "gate.c", "-o"])
        .arg(format!("{out}/gate.o"))
        .status()
        .unwrap()
        .success();
    assert!(ok, "gate.c does not compile");
    assert!(std::process::Command::new("ar")
        .arg("crs")
        .arg(format!("{out}/libgate.a"))
        .arg(format!("{out}/gate.o"))
        .status()
        .unwrap()
        .success());
    println!("cargo:rustc-link-search=native={out}");
    println!("cargo:rustc-link-lib=static=gate");
    println!("cargo:rerun-if-changed=gate.c");
    println!("cargo:rerun-if-env-changed=DOVI_RPU_CHECK_DIR");
}
