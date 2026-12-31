fn main() {
    println!("cargo:rustc-check-cfg=cfg(target_vendor, values(\"meecho\"))");
    // NetBSD getrandom falls back to a sysctl that MINIX does not implement.
    if std::env::var("CARGO_CFG_TARGET_VENDOR").as_deref() == Ok("meecho") {
        println!("cargo:rustc-link-arg=-Wl,--wrap=sysctl");
    }
}
