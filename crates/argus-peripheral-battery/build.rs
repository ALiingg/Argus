use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;
use std::time::SystemTime;

fn mtime(path: &Path) -> Option<SystemTime> {
    fs::metadata(path).ok()?.modified().ok()
}

fn collect_cpp_sources(manifest_dir: &Path) -> Vec<PathBuf> {
    let mut sources = vec![
        manifest_dir.join("cpp/bridge.cpp"),
        manifest_dir.join("vendor/wdbm/devices.cpp"),
        manifest_dir.join("vendor/wdbm/hid.cpp"),
    ];
    let drivers_dir = manifest_dir.join("vendor/wdbm/drivers");
    let mut driver_cpps: Vec<PathBuf> = fs::read_dir(&drivers_dir)
        .expect("read vendor/wdbm/drivers")
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.extension().and_then(|e| e.to_str()) == Some("cpp"))
        .collect();
    driver_cpps.sort();
    sources.extend(driver_cpps);
    sources
}

fn newest_header_mtime(vendor_dir: &Path) -> Option<SystemTime> {
    let mut latest = None;
    let dirs = [vendor_dir.to_path_buf(), vendor_dir.join("drivers")];
    for dir in dirs {
        if let Ok(entries) = fs::read_dir(dir) {
            for entry in entries.flatten() {
                let p = entry.path();
                if matches!(
                    p.extension().and_then(|e| e.to_str()),
                    Some("h" | "hpp" | "inc")
                ) {
                    if let Some(t) = mtime(&p) {
                        latest = Some(match latest {
                            Some(cur) if cur > t => cur,
                            _ => t,
                        });
                    }
                }
            }
        }
    }
    latest
}

fn find_gnu_tool(name: &str) -> PathBuf {
    if let Ok(out) = Command::new(name).arg("--version").output() {
        if out.status.success() {
            return PathBuf::from(name);
        }
    }
    for candidate in [
        format!("C:/msys64/ucrt64/bin/{name}.exe"),
        format!("C:/msys64/mingw64/bin/{name}.exe"),
    ] {
        let p = PathBuf::from(&candidate);
        if p.is_file() {
            return p;
        }
    }
    PathBuf::from(name)
}

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=cpp/bridge.cpp");
    println!("cargo:rerun-if-changed=vendor/wdbm");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }

    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());
    let vendor_dir = manifest_dir.join("vendor/wdbm");
    let target_env = env::var("CARGO_CFG_TARGET_ENV").unwrap_or_default();
    let is_gnu = target_env == "gnu";

    let sources = collect_cpp_sources(&manifest_dir);
    let header_mtime = newest_header_mtime(&vendor_dir);
    let obj_dir = out_dir.join("wdbm_objs");
    fs::create_dir_all(&obj_dir).expect("create obj dir");

    let obj_ext = if is_gnu { "o" } else { "obj" };
    let jobs: Vec<(PathBuf, PathBuf)> = sources
        .iter()
        .enumerate()
        .map(|(i, src)| {
            let stem = src
                .file_stem()
                .and_then(|s| s.to_str())
                .unwrap_or("unit");
            let obj = obj_dir.join(format!("{i:03}_{stem}.{obj_ext}"));
            (src.clone(), obj)
        })
        .collect();

    let to_compile: Vec<(PathBuf, PathBuf)> = jobs
        .iter()
        .filter(|(src, obj)| {
            let Some(obj_t) = mtime(obj) else {
                return true;
            };
            let src_newer = mtime(src).is_none_or(|t| t > obj_t);
            let hdr_newer = header_mtime.is_some_and(|t| t > obj_t);
            src_newer || hdr_newer
        })
        .cloned()
        .collect();

    let compiler = if is_gnu {
        find_gnu_tool("g++")
    } else {
        PathBuf::from("cl.exe")
    };

    let worker_count = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(4)
        .min(to_compile.len().max(1));

    let next_idx = AtomicUsize::new(0);
    let first_error: Mutex<Option<String>> = Mutex::new(None);
    let opt_flag = if env::var("PROFILE").as_deref() == Ok("debug") {
        if is_gnu { "-O1" } else { "/O2" }
    } else if is_gnu {
        "-O2"
    } else {
        "/O2"
    };

    if !to_compile.is_empty() {
        std::thread::scope(|scope| {
            for _ in 0..worker_count {
                scope.spawn(|| loop {
                    if first_error.lock().unwrap().is_some() {
                        break;
                    }
                    let idx = next_idx.fetch_add(1, Ordering::Relaxed);
                    let Some((src, obj)) = to_compile.get(idx) else {
                        break;
                    };
                    let mut cmd = Command::new(&compiler);
                    if is_gnu {
                        cmd.args([
                            "-std=c++17",
                            opt_flag,
                            "-ffunction-sections",
                            "-fdata-sections",
                            "-DUNICODE",
                            "-D_UNICODE",
                            "-D_WIN32_WINNT=0x0A00",
                            "-DWINVER=0x0A00",
                            "-Wno-missing-field-initializers",
                            "-Wno-unknown-pragmas",
                            "-Wno-stringop-overflow",
                            "-Wno-array-bounds",
                            "-Wno-restrict",
                            "-c",
                        ])
                        .arg(format!("-I{}", vendor_dir.display()))
                        .arg(src)
                        .arg("-o")
                        .arg(obj);
                    } else {
                        cmd.args([
                            "/nologo",
                            "/std:c++17",
                            "/permissive-",
                            opt_flag,
                            "/EHsc",
                            "/utf-8",
                            "/MT",
                            "/DNOMINMAX",
                            "/D_CRT_SECURE_NO_WARNINGS",
                            "/DUNICODE",
                            "/D_UNICODE",
                            "/D_WIN32_WINNT=0x0A00",
                            "/DWINVER=0x0A00",
                            "/w",
                            "/c",
                        ])
                        .arg(format!("/I{}", vendor_dir.display()))
                        .arg(src)
                        .arg(format!("/Fo{}", obj.display()));
                    }
                    match cmd.output() {
                        Ok(out) if out.status.success() => {}
                        Ok(out) => {
                            let msg = format!(
                                "compile failed for {}:\n{}\n{}",
                                src.display(),
                                String::from_utf8_lossy(&out.stdout),
                                String::from_utf8_lossy(&out.stderr)
                            );
                            let mut err = first_error.lock().unwrap();
                            if err.is_none() {
                                *err = Some(msg);
                            }
                            break;
                        }
                        Err(e) => {
                            let msg = format!(
                                "failed to spawn {} for {}: {e}",
                                compiler.display(),
                                src.display()
                            );
                            let mut err = first_error.lock().unwrap();
                            if err.is_none() {
                                *err = Some(msg);
                            }
                            break;
                        }
                    }
                });
            }
        });
    }

    if let Some(err) = first_error.into_inner().unwrap() {
        panic!("{err}");
    }

    let archive_path = if is_gnu {
        out_dir.join("libargus_wdbm.a")
    } else {
        out_dir.join("argus_wdbm.lib")
    };

    if !to_compile.is_empty() || !archive_path.is_file() {
        let _ = fs::remove_file(&archive_path);
        let status = if is_gnu {
            let ar = find_gnu_tool("ar");
            let mut cmd = Command::new(ar);
            cmd.arg("crs").arg(&archive_path);
            for (_, obj) in &jobs {
                cmd.arg(obj);
            }
            cmd.status().expect("run ar")
        } else {
            let mut cmd = Command::new("lib.exe");
            cmd.arg("/NOLOGO")
                .arg(format!("/OUT:{}", archive_path.display()));
            for (_, obj) in &jobs {
                cmd.arg(obj);
            }
            cmd.status().expect("run lib.exe")
        };
        assert!(status.success(), "archiving libargus_wdbm failed");
    }

    println!("cargo:rustc-link-search=native={}", out_dir.display());
    println!("cargo:rustc-link-lib=static=argus_wdbm");

    if is_gnu {
        // Locate static libstdc++ / libwinpthread so the resulting exe does not
        // depend on external MSYS2 DLLs (libstdc++-6.dll, libwinpthread-1.dll).
        for lib_file in ["libstdc++.a", "libwinpthread.a"] {
            if let Ok(out) = Command::new(&compiler)
                .arg(format!("-print-file-name={lib_file}"))
                .output()
            {
                let text = String::from_utf8_lossy(&out.stdout).trim().to_owned();
                let p = PathBuf::from(&text);
                if p.is_file() {
                    if let Some(parent) = p.parent() {
                        println!("cargo:rustc-link-search=native={}", parent.display());
                    }
                }
            }
        }
        println!("cargo:rustc-link-lib=static=stdc++");
        println!("cargo:rustc-link-lib=static=winpthread");
    }

    for sys_lib in [
        "hid",
        "setupapi",
        "cfgmgr32",
        "ole32",
        "oleaut32",
        "runtimeobject",
        "ws2_32",
        "bluetoothapis",
        "advapi32",
        "user32",
    ] {
        println!("cargo:rustc-link-lib=dylib={sys_lib}");
    }
}
