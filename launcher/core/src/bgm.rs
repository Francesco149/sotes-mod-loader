//! The music fix's data (Linux / Steam Deck): Proton can't decode the game's WMA music, so the loader's bgmfix
//! (core/bgmfix.c) plays `<gamedir>/oss_bgm/<key>.ogg` instead.  This makes those files: every ASF (WMA) file
//! embedded in the game folder's `*.dll` is carved out, keyed by FNV-1a 64 over its bytes (`{:016x}` — the key the
//! loader computes over the file the game hands DirectShow), de-duplicated, and encoded with the system `ffmpeg`
//! (libvorbis q5).  Port of `steamdeck/bgm_transcode.py`.  Idempotent: an existing `.ogg` is kept.

use anyhow::{bail, Context, Result};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

/// The output folder name inside the game dir.
pub const BGM_DIR: &str = "oss_bgm";
/// ASF header object GUID (`75B22630-668E-11CF-A6D9-00AA0062CE6C`, as stored).
const ASF: [u8; 16] = [0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C];
/// ASF File Properties object GUID (`8CABDCA1-A947-11CF-8EE4-00C00C205365`); its u64 at +40 = the file size.
const FPO: [u8; 16] = [0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11, 0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65];

pub fn fnv1a64(b: &[u8]) -> u64 {
    let mut x: u64 = 0xcbf2_9ce4_8422_2325;
    for &c in b {
        x = (x ^ c as u64).wrapping_mul(0x0000_0100_0000_01b3);
    }
    x
}

/// The file name key of a track (`oss_bgm/<key>.ogg`).
pub fn key(track: &[u8]) -> String {
    format!("{:016x}", fnv1a64(track))
}

fn find(hay: &[u8], needle: &[u8], from: usize, to: usize) -> Option<usize> {
    let to = to.min(hay.len());
    if from >= to {
        return None;
    }
    hay[from..to].windows(needle.len()).position(|w| w == needle).map(|p| p + from)
}

/// Every embedded ASF file in `data` (as byte ranges): the header GUID, the File Properties GUID within 8192 bytes
/// after it, the u64 LE at that GUID + 40 = the file size.
pub fn carve(data: &[u8]) -> Vec<std::ops::Range<usize>> {
    let mut out = Vec::new();
    let mut i = find(data, &ASF, 0, data.len());
    while let Some(at) = i {
        if let Some(j) = find(data, &FPO, at, at + 8192) {
            if let Some(n) = data.get(j + 40..j + 48).map(|b| u64::from_le_bytes(b.try_into().unwrap())) {
                if n > 0 && n as usize <= data.len() - at {
                    out.push(at..at + n as usize);
                }
            }
        }
        i = find(data, &ASF, at + 16, data.len());
    }
    out
}

/// The unique tracks embedded in the game folder's DLLs (sorted by file name; `version.dll` / `realver.dll` skipped).
pub fn tracks(game_dir: &Path) -> Result<Vec<Vec<u8>>> {
    let mut dlls: Vec<PathBuf> = std::fs::read_dir(game_dir)
        .with_context(|| format!("reading {}", game_dir.display()))?
        .flatten()
        .map(|e| e.path())
        .filter(|p| {
            let n = p.file_name().and_then(|n| n.to_str()).unwrap_or("").to_ascii_lowercase();
            p.is_file() && n.ends_with(".dll") && n != "version.dll" && n != "realver.dll"
        })
        .collect();
    dlls.sort();
    let mut seen = std::collections::HashSet::new();
    let mut out = Vec::new();
    for d in dlls {
        let data = std::fs::read(&d).with_context(|| format!("reading {}", d.display()))?;
        for r in carve(&data) {
            let t = &data[r];
            if seen.insert(fnv1a64(t)) {
                out.push(t.to_vec());
            }
        }
    }
    Ok(out)
}

/// What [`build`] did.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Report {
    pub tracks: usize,
    pub made: usize,
    pub kept: usize,
    /// `(key, ffmpeg's message)`.
    pub failed: Vec<(String, String)>,
}

impl Report {
    pub fn summary(&self) -> String {
        let mut s = format!("{} tracks: {} made, {} already there", self.tracks, self.made, self.kept);
        if !self.failed.is_empty() {
            s += &format!(", {} failed ({}: {})", self.failed.len(), self.failed[0].0, self.failed[0].1);
        }
        s
    }
}

/// Whether `ffmpeg` can be started.
pub fn ffmpeg_available() -> bool {
    std::process::Command::new("ffmpeg")
        .arg("-version")
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .status()
        .is_ok_and(|s| s.success())
}

/// Make `<game>/oss_bgm/<key>.ogg` for every track (in parallel, one ffmpeg per CPU).  `progress(done, total)` is
/// called after each track (from worker threads).  `force` = re-encode existing files too.
pub fn build(game_dir: &Path, force: bool, progress: &(dyn Fn(usize, usize) + Sync)) -> Result<Report> {
    let tracks = tracks(game_dir)?;
    let out = game_dir.join(BGM_DIR);
    let mut rep = Report { tracks: tracks.len(), ..Default::default() };
    if tracks.is_empty() {
        return Ok(rep);
    }
    let todo: Vec<&Vec<u8>> = tracks.iter().filter(|t| force || !out.join(format!("{}.ogg", key(t))).is_file()).collect();
    rep.kept = tracks.len() - todo.len();
    if todo.is_empty() {
        progress(tracks.len(), tracks.len());
        return Ok(rep);
    }
    if !ffmpeg_available() {
        bail!("ffmpeg not found — the game runs, but without music under Proton (install ffmpeg, then Rebuild music)");
    }
    std::fs::create_dir_all(&out).with_context(|| format!("creating {}", out.display()))?;
    let tmp = std::env::temp_dir().join(format!("oss-bgm-{}", std::process::id()));
    std::fs::create_dir_all(&tmp).with_context(|| format!("creating {}", tmp.display()))?;
    let next = AtomicUsize::new(0);
    let done = AtomicUsize::new(rep.kept);
    let made = AtomicUsize::new(0);
    let failed = Mutex::new(Vec::new());
    let workers = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(todo.len());
    std::thread::scope(|s| {
        for _ in 0..workers {
            s.spawn(|| loop {
                let i = next.fetch_add(1, Ordering::SeqCst);
                let Some(t) = todo.get(i) else { break };
                let k = key(t);
                match encode(t, &tmp.join(format!("{k}.wma")), &out.join(format!("{k}.ogg"))) {
                    Ok(()) => {
                        made.fetch_add(1, Ordering::SeqCst);
                    }
                    Err(e) => failed.lock().unwrap().push((k, format!("{e:#}"))),
                }
                progress(done.fetch_add(1, Ordering::SeqCst) + 1, rep.tracks);
            });
        }
    });
    let _ = std::fs::remove_dir_all(&tmp);
    rep.made = made.into_inner();
    rep.failed = failed.into_inner().unwrap();
    rep.failed.sort();
    Ok(rep)
}

fn encode(track: &[u8], tmp_wma: &Path, dst: &Path) -> Result<()> {
    std::fs::write(tmp_wma, track).with_context(|| format!("writing {}", tmp_wma.display()))?;
    let part = dst.with_extension("part.ogg");
    let r = std::process::Command::new("ffmpeg")
        .args(["-v", "error", "-y", "-i"])
        .arg(tmp_wma)
        .args(["-vn", "-c:a", "libvorbis", "-q:a", "5"])
        .arg(&part)
        .stdin(std::process::Stdio::null())
        .output()
        .context("starting ffmpeg");
    let _ = std::fs::remove_file(tmp_wma);
    let r = r?;
    if !r.status.success() {
        let _ = std::fs::remove_file(&part);
        let msg = String::from_utf8_lossy(&r.stderr);
        bail!("{}", msg.trim().chars().take(200).collect::<String>());
    }
    std::fs::rename(&part, dst).with_context(|| format!("renaming to {}", dst.display()))?;
    Ok(())
}

/// How many tracks already have their `.ogg` (for a status line): `(present, total)`.
pub fn status(game_dir: &Path) -> Result<(usize, usize)> {
    let t = tracks(game_dir)?;
    let out = game_dir.join(BGM_DIR);
    Ok((t.iter().filter(|t| out.join(format!("{}.ogg", key(t))).is_file()).count(), t.len()))
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A minimal fake ASF file of `size` bytes: header GUID, filler, the File Properties GUID with the size at +40.
    fn fake_asf(size: usize, fill: u8) -> Vec<u8> {
        let mut v = vec![fill; size];
        v[..16].copy_from_slice(&ASF);
        let j = 30 + 16; // header object: GUID + size u64 + count u32 + 2 reserved bytes
        v[j..j + 16].copy_from_slice(&FPO);
        v[j + 40..j + 48].copy_from_slice(&(size as u64).to_le_bytes());
        v
    }

    #[test]
    fn fnv_reference_values() {
        assert_eq!(fnv1a64(b""), 0xcbf29ce484222325);
        assert_eq!(fnv1a64(b"a"), 0xaf63dc4c8601ec8c);
        assert_eq!(fnv1a64(b"foobar"), 0x85944171f73967e8);
        assert_eq!(key(b"a"), "af63dc4c8601ec8c");
    }

    #[test]
    fn carves_embedded_tracks_and_skips_broken_ones() {
        let a = fake_asf(300, 0x11);
        let b = fake_asf(500, 0x22);
        let mut dll = b"MZ\x90\x00 some PE bytes ".to_vec();
        let at_a = dll.len();
        dll.extend(&a);
        dll.extend(vec![0u8; 77]);
        let at_b = dll.len();
        dll.extend(&b);
        // a header GUID without File Properties nearby, and one whose size runs past the end: both skipped
        dll.extend(vec![0u8; 9000]);
        dll.extend(&ASF);
        dll.extend(vec![0u8; 9000]);
        let mut bad = fake_asf(100, 0x33);
        bad[46 + 40..46 + 48].copy_from_slice(&1_000_000u64.to_le_bytes());
        dll.extend(&bad);
        let r = carve(&dll);
        assert_eq!(r, vec![at_a..at_a + 300, at_b..at_b + 500]);
        assert_eq!(&dll[r[0].clone()], &a[..]);
        assert_eq!(key(&dll[r[1].clone()]), key(&b));
    }

    #[test]
    fn tracks_dedup_across_dlls_and_skip_the_proxy() {
        let t = tempfile::tempdir().unwrap();
        let a = fake_asf(300, 1);
        let b = fake_asf(400, 2);
        std::fs::write(t.path().join("sotesw.dll"), [&b"xx"[..], &a, &b].concat()).unwrap();
        std::fs::write(t.path().join("sotesp.DLL"), [&b"yy"[..], &a].concat()).unwrap(); // a duplicate
        std::fs::write(t.path().join("version.dll"), fake_asf(200, 3)).unwrap(); // skipped
        std::fs::write(t.path().join("x.wma"), fake_asf(200, 4)).unwrap(); // not a dll
        let tr = tracks(t.path()).unwrap();
        assert_eq!(tr.len(), 2);
        assert!(tr.contains(&a) && tr.contains(&b));
        let rep = Report { tracks: 2, made: 1, kept: 1, failed: vec![] };
        assert_eq!(rep.summary(), "2 tracks: 1 made, 1 already there");
    }
}
