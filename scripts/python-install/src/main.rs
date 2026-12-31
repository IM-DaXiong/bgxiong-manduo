//! Never launched by discovery. This helper accepts no path, URL or Python program.
use bgx_component_download_core as core;
use core::verified::{fetch, Source, SourceKind::*};
use std::{
    fs,
    io::{self, Read},
    path::{Component, Path, PathBuf},
    sync::atomic::{AtomicBool, Ordering},
};

const VERSION: &str = "3.12.13-20260310";
static STOP: AtomicBool = AtomicBool::new(false);

fn root() -> PathBuf {
    std::env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .unwrap_or_default()
        .join("BGXiong/Manduo")
}
fn cancelled() -> bool {
    STOP.load(Ordering::Relaxed)
}
fn extract(
    archive: &Path,
    stage: &Path,
    manifest: &serde_json::Value,
) -> Result<(), Box<dyn std::error::Error>> {
    let mut total = 0;
    let mut tar = tar::Archive::new(flate2::read::GzDecoder::new(fs::File::open(archive)?));
    for file in tar.entries()? {
        if cancelled() {
            return Err("cancelled".into());
        }
        let mut entry = file?;
        let p = entry.path()?;
        let relative = p.strip_prefix("python")?;
        if !relative
            .components()
            .all(|c| matches!(c, Component::Normal(_)))
            || relative.to_string_lossy().contains(':')
        {
            return Err("unsafe path".into());
        }
        let dest = stage.join(relative);
        if entry.header().entry_type().is_dir() {
            fs::create_dir_all(dest)?;
            continue;
        }
        if !entry.header().entry_type().is_file() || entry.size() > 512 * 1024 * 1024 - total {
            return Err("archive rejected".into());
        }
        total += entry.size();
        fs::create_dir_all(dest.parent().ok_or("invalid entry")?)?;
        let mut out = fs::File::create_new(&dest)?;
        io::copy(&mut entry, &mut out)?;
    }
    verify(stage, manifest)
}
fn verify(stage: &Path, manifest: &serde_json::Value) -> Result<(), Box<dyn std::error::Error>> {
    for item in manifest["files"].as_array().ok_or("manifest")? {
        let file = stage.join(item["path"].as_str().ok_or("path")?);
        if core::sha256_file(&file)? != item["sha256"]
            || fs::metadata(&file)?.len() != item["bytes"].as_u64().ok_or("length")?
        {
            return Err("runtime verification failed".into());
        }
    }
    Ok(())
}
fn install() -> Result<(), Box<dyn std::error::Error>> {
    let args = std::env::args().skip(1).collect::<Vec<_>>();
    if args != ["--confirmed"] || !root().is_absolute() {
        return Err("confirmation required".into());
    }
    let manifest: serde_json::Value = serde_json::from_str(include_str!("../python-runtime.json"))?;
    let origin = manifest["archiveUrl"].as_str().ok_or("source")?;
    let runtimes = root().join("runtimes");
    let python = runtimes.join("python");
    let dest = python.join(VERSION);
    fs::create_dir_all(&python)?;
    let lock = fs::OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(false)
        .open(runtimes.join("install-python.lock"))?;
    lock.try_lock()?;
    if verify(&dest, &manifest).is_err() {
        core::configure(core::Host {
            data_dir: root,
            available_bytes: |_| None,
        });
        std::thread::spawn(|| {
            let mut v = [0];
            let _ = io::stdin().read(&mut v);
            STOP.store(true, Ordering::Relaxed);
        });
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()?;
        let archive = runtime.block_on(fetch(
            &runtimes.join("cache"),
            manifest["totalBytes"].as_u64().ok_or("size")?,
            manifest["archiveSha256"].as_str().ok_or("hash")?,
            &[Source {
                url: origin.into(),
                kind: Official,
            }],
            [Official, Mirror, Custom],
            cancelled,
            |phase, done, total| println!("{phase} {done} {total}"),
        ))?;
        let tmp = tempfile::tempdir_in(&python)?;
        extract(&archive, tmp.path(), &manifest)?;
        if cancelled() {
            return Err("cancelled".into());
        }
        if dest.exists() {
            let bad = tempfile::tempdir_in(&python)?.keep().join("damaged");
            fs::rename(&dest, bad)?;
        }
        fs::rename(tmp.path(), &dest)?;
    }
    let mut temp = tempfile::NamedTempFile::new_in(&runtimes)?;
    serde_json::to_writer(temp.as_file_mut(), &serde_json::json!({"python":VERSION}))?;
    temp.persist(runtimes.join("active.json"))?;
    Ok(())
}
fn main() {
    if let Err(err) = install() {
        eprintln!(
            "[COMPONENT_DL] Python {VERSION} -> BGXiong/Manduo/runtimes/python/{VERSION}: {err}"
        );
        std::process::exit(1)
    }
}
