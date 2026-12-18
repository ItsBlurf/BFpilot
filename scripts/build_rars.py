"""Build rars with a private, PS5-compatible copy of the Rust runtime."""
from pathlib import Path
import os, subprocess, shutil, sys

ROOT = Path(__file__).resolve().parents[1]
CODE = ROOT / "src/rar"
BUILD = ROOT / "build/rar"
TOOLCHAIN = os.getenv("BFPILOT_RUST", "nightly-x86_64-pc-windows-gnu" if os.name == "nt" else "nightly")
TARGET = "x86_64-bfpilot-freebsd"

def patch_std(library):
    """Use std's Unix pthread backends instead of FreeBSD kernel-specific calls."""
    sysdir = library / "std/src/sys"
    for rel in ("sync/mutex", "sync/condvar", "sync/once", "sync/rwlock",
                "sync/thread_parking", "pal/unix/sync"):
        path = sysdir / rel / "mod.rs"
        text = path.read_text(encoding="utf8")
        match = 'target_os = "freebsd",'
        if text.count(match) != 1:
            raise ValueError(f"Review upstream platform selection in {path}")
        path.write_text(text.replace(match, ''), encoding="utf8")
    path = sysdir / "thread/unix.rs"
    text = path.read_text(encoding="utf8")
    # No Rust process startup or signal handler in this embedded library.
    # The helper sets the worker stack. Use its CPU limit instead of querying
    # an unsupported FreeBSD affinity API. OS thread IDs are optional in std.
    text = text.replace('                #[cfg(target_family = "unix")]\n                let _handler = crate::sys::pal::stack_overflow::Handler::new();','')
    for name, body in [('available_parallelism', 'Ok(NonZero::new(8).unwrap())'),
                       ('current_os_id', 'None')]:
        first = text.index('{', text.index('pub fn '+name+'('))
        end = text.index('\n}', first)
        text = text[:first+1] + '\n    ' + body + text[end:]
    path.write_text(text, encoding="utf8")

    # PS5's default mutex is ERRORCHECK, not recursive. Rust already checks
    # the return value on lock. Use default attributes and a realtime clock
    # together, matching the helper's existing timed waits.
    directory = sysdir / "pal/unix/sync"
    for component in ("mutex", "condvar"):
        path = directory / (component + ".rs")
        text = path.read_text(encoding="utf8")
        start = text.index("{", text.index("pub unsafe fn init("))
        end = text.index("\n    }", start)
        method = "mutex" if component == "mutex" else "cond"
        text = (text[:start+1] + "\n        let rc = unsafe { libc::pthread_" +
                method + "_init(self.as_ref().raw(), crate::ptr::null()) };\n"
                "        assert_eq!(rc, 0);" + text[end:])
        if component == "condvar":
            text = text.replace("libc::CLOCK_MONOTONIC;", "libc::CLOCK_REALTIME;")
            text = text.replace("PRECISE_TIMEOUT: bool = true", "PRECISE_TIMEOUT: bool = false")
        else:
            text = text[:text.index("struct AttrGuard<'a>")]
        path.write_text(text, encoding="utf8")
    # Use the SDK glue for optional thread naming, yielding and TLS key disposal.
    for rel, ident in [("thread/unix.rs", "sched_yield"), ("thread_local/key/unix.rs", "pthread_key_delete")]:
        path = sysdir / rel
        text = path.read_text(encoding="utf8")
        args = "key: libc::pthread_key_t" if ident == "pthread_key_delete" else ""
        text = text.replace("libc::"+ident+"(", "bf_"+ident+"(")
        text += "\nunsafe extern \"C\" { fn bf_"+ident+"("+args+") -> libc::c_int; }\n"
        path.write_text(text, encoding="utf8")

def build():
    def rust(*args):
        return subprocess.check_output(["rustc", "+"+TOOLCHAIN, *args], text=True).strip()
    version = rust("--version")
    if "781473635" not in version:
        raise RuntimeError("Need Rust nightly-2026-12-18 with rust-src. Set BFPILOT_RUST to its rustup name.")
    BUILD.mkdir(parents=True, exist_ok=True)
    src = Path(rust("--print","sysroot"))/"lib/rustlib/src/rust/library"
    marker = BUILD/"runtime-version"
    digest = version + Path(__file__).read_text(encoding="utf8")
    library = BUILD/"rust/library"
    if not marker.exists() or marker.read_text(encoding="utf8") != digest:
        shutil.copytree(src, library, dirs_exist_ok=True)
        patch_std(library)
        marker.write_text(digest, encoding="utf8")
    env = dict(os.environ, __CARGO_TESTS_ONLY_SRC_ROOT=str(library))
    # Keep machine-specific paths out of embedded panic messages.
    prefixes = [ROOT, Path.home(), Path(rust("--print", "sysroot"))]
    env.pop("RUSTFLAGS", None)
    env["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(
        f"--remap-path-prefix={p}=/build/{i}" for i,p in enumerate(prefixes)
    )
    cmd = ["cargo","+"+TOOLCHAIN,"build","--locked","--release","--lib",
           "-Zbuild-std=std,panic_abort","-Zbuild-std-features=","-Zjson-target-spec",
           "--target-dir",str(BUILD), "--target",str(CODE/(TARGET+".json"))]
    subprocess.run(cmd, cwd=CODE, env=env, check=True)

if __name__ == "__main__":
    build()
