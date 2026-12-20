//! Background downloads with live progress: every file an install needs is fetched (and checked against its pinned
//! sha256) by a few worker threads, so the UI thread only ever places files that are already in memory.
//!
//! [`start`] returns a [`Job`]; the UI reads [`Job::progress`] each frame and, once [`Job::finished`] hands over the
//! [`Fetched`] files, runs the normal install with them as its [`Fetcher`].

use crate::install::Fetcher;
use crate::registry::{FileSpec, Version};
use crate::verify;
use anyhow::{bail, Result};
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering::SeqCst};
use std::sync::{Arc, Mutex};

/// One file to fetch.  `label` = what the player sees ("nav", "mod loader").
#[derive(Debug, Clone, PartialEq)]
pub struct Item {
    pub label: String,
    pub url: String,
    pub sha256: String,
    pub size: Option<u64>,
}

/// The downloads version `v` of a mod needs.
pub fn items(label: &str, v: &Version) -> Vec<Item> {
    v.files
        .iter()
        .filter_map(|f| match f {
            FileSpec::Download { url, sha256, size, .. } => {
                Some(Item { label: label.to_owned(), url: url.clone(), sha256: sha256.clone(), size: *size })
            }
            FileSpec::UserSupplied { .. } => None,
        })
        .collect()
}

/// Downloaded (and verified) files by url; a failed one keeps its error, so the install reports it per mod.
#[derive(Debug, Default)]
pub struct Fetched(BTreeMap<String, std::result::Result<Vec<u8>, String>>);

impl Fetcher for Fetched {
    fn fetch(&self, url: &str) -> Result<Vec<u8>> {
        match self.0.get(url) {
            Some(Ok(b)) => Ok(b.clone()),
            Some(Err(e)) => bail!("{e}"),
            None => bail!("not downloaded: {url}"),
        }
    }
}

/// What a file costs besides its bytes (the request's round trips): keeps the bar moving through many tiny files.
const FILE_COST: u64 = 64 * 1024;
const WORKERS: usize = 4;

struct Shared {
    items: Vec<Item>,
    total: u64,
    total_bytes: u64,
    next: AtomicUsize,
    bytes: AtomicU64,
    files: AtomicUsize,
    cancel: AtomicBool,
    current: Mutex<String>,
    out: Mutex<Fetched>,
}

#[derive(Clone)]
pub struct Job(Arc<Shared>);

/// A snapshot for the UI.  `frac` = 0..1, never falls.
#[derive(Debug, Clone, PartialEq)]
pub struct Progress {
    pub frac: f32,
    pub files: usize,
    pub total_files: usize,
    pub bytes: u64,
    pub total_bytes: u64,
    pub current: String,
}

/// Fetch `items` (each url once) on worker threads.
pub fn start(items: Vec<Item>, fetcher: Arc<dyn Fetcher + Send + Sync>) -> Job {
    let mut uniq: Vec<Item> = Vec::new();
    for i in items {
        if !uniq.iter().any(|u| u.url == i.url) {
            uniq.push(i);
        }
    }
    let total_bytes: u64 = uniq.iter().map(|i| i.size.unwrap_or(0)).sum();
    let n = uniq.len();
    let job = Job(Arc::new(Shared {
        total: total_bytes + FILE_COST * n as u64,
        total_bytes,
        next: AtomicUsize::new(0),
        bytes: AtomicU64::new(0),
        files: AtomicUsize::new(0),
        cancel: AtomicBool::new(false),
        current: Mutex::new(uniq.first().map(|i| i.label.clone()).unwrap_or_default()),
        out: Mutex::new(Fetched::default()),
        items: uniq,
    }));
    for _ in 0..WORKERS.min(n) {
        let (s, f) = (job.0.clone(), fetcher.clone());
        std::thread::spawn(move || while one(&s, &*f) {});
    }
    job
}

/// The next file.  `false` = nothing left (or cancelled).
fn one(s: &Shared, fetcher: &dyn Fetcher) -> bool {
    let i = s.next.fetch_add(1, SeqCst);
    let Some(item) = s.items.get(i).filter(|_| !s.cancel.load(SeqCst)) else { return false };
    *s.current.lock().unwrap() = item.label.clone();
    let mut r: Result<Vec<u8>> = Err(anyhow::anyhow!("not tried"));
    for _try in 0..2 {
        let mut counted = 0u64; // this try's bytes in the shared count, at most the size the registry promised
        // a panic in a worker would leave the job unfinished for good: it counts as a failed download
        r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            fetcher.fetch_progress(&item.url, &mut |got| {
                let c = got.min(item.size.unwrap_or(0));
                if c > counted {
                    s.bytes.fetch_add(c - counted, SeqCst);
                    counted = c;
                }
                !s.cancel.load(SeqCst)
            })
        }))
        .unwrap_or_else(|_| Err(anyhow::anyhow!("internal error downloading {}", item.url)))
        .and_then(|b| verify::ensure(&b, &item.sha256).map(|_| b));
        let want = if r.is_ok() { item.size.unwrap_or(0) } else { 0 };
        s.bytes.fetch_add(want.wrapping_sub(counted), SeqCst); // a failed try gives its bytes back (wraps = subtracts)
        if r.is_ok() || s.cancel.load(SeqCst) {
            break;
        }
    }
    s.out.lock().unwrap().0.insert(item.url.clone(), r.map_err(|e| format!("{e:#}")));
    s.files.fetch_add(1, SeqCst);
    true
}

impl Job {
    pub fn progress(&self) -> Progress {
        let s = &self.0;
        let (files, bytes) = (s.files.load(SeqCst), s.bytes.load(SeqCst).min(s.total_bytes));
        let frac = if s.total == 0 { 1.0 } else { (bytes + FILE_COST * files as u64) as f32 / s.total as f32 };
        Progress { frac: frac.clamp(0.0, 1.0), files, total_files: s.items.len(), bytes, total_bytes: s.total_bytes, current: s.current.lock().unwrap().clone() }
    }
    /// Stop after the running requests' next block; the job never finishes then.
    pub fn cancel(&self) {
        self.0.cancel.store(true, SeqCst);
    }
    /// Every file settled (fetched or failed): the files, once.
    pub fn finished(&self) -> Option<Fetched> {
        let s = &self.0;
        (!s.cancel.load(SeqCst) && s.files.load(SeqCst) == s.items.len()).then(|| std::mem::take(&mut *s.out.lock().unwrap()))
    }
}

/// The bar the player sees: eases towards the real fraction, so it glides instead of jumping per file.
pub fn ease(shown: f32, target: f32, dt: f32) -> f32 {
    let next = shown + (target - shown) * (1.0 - (-dt * 7.0).exp());
    if (target - next).abs() < 0.002 { target } else { next.max(shown) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, Instant};

    /// Serves b"data" in two blocks; "bad" urls fail, "slow" ones wait until cancelled.
    struct Stub;
    impl Fetcher for Stub {
        fn fetch(&self, url: &str) -> Result<Vec<u8>> {
            self.fetch_progress(url, &mut |_| true)
        }
        fn fetch_progress(&self, url: &str, on: &mut dyn FnMut(u64) -> bool) -> Result<Vec<u8>> {
            on(2);
            while url.contains("slow") {
                if !on(2) {
                    bail!("cancelled");
                }
                std::thread::sleep(Duration::from_millis(1));
            }
            if url.contains("bad") {
                bail!("no such file");
            }
            assert!(!url.contains("panic"));
            on(4);
            Ok(b"data".to_vec())
        }
    }
    fn item(url: &str, sha: &str) -> Item {
        Item { label: url.into(), url: url.into(), sha256: sha.into(), size: Some(4) }
    }
    fn wait(j: &Job) -> Fetched {
        let t = Instant::now();
        let mut last = 0.0;
        loop {
            let p = j.progress();
            assert!((0.0..=1.0).contains(&p.frac) && p.frac + 0.01 >= last, "{p:?} after {last}");
            last = p.frac;
            if let Some(f) = j.finished() {
                return f;
            }
            assert!(t.elapsed() < Duration::from_secs(10), "never finished");
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    #[test]
    fn fetches_all_and_keeps_errors_per_file() {
        let sha = verify::sha256_hex(b"data");
        let mut v: Vec<Item> = (0..9).map(|i| item(&format!("u{i}"), &sha)).collect();
        v.push(item("u0", &sha)); // twice (two game folders): fetched once
        v.push(item("bad", &sha));
        v.push(item("panic", &sha));
        v.push(item("wronghash", "00"));
        let j = start(v, Arc::new(Stub));
        let f = wait(&j);
        let p = j.progress();
        assert_eq!((p.files, p.total_files, p.bytes), (12, 12, 9 * 4)); // failed files give their bytes back
        assert_eq!(f.fetch("u3").unwrap(), b"data");
        assert!(f.fetch("bad").unwrap_err().to_string().contains("no such file"));
        assert!(f.fetch("panic").is_err() && f.fetch("wronghash").is_err() && f.fetch("never asked").is_err());
    }

    #[test]
    fn cancel_stops_and_nothing_to_do_finishes() {
        let j = start(vec![item("slow", "00")], Arc::new(Stub));
        j.cancel();
        std::thread::sleep(Duration::from_millis(30));
        assert!(j.finished().is_none());
        assert!(start(vec![], Arc::new(Stub)).finished().is_some());
    }

    #[test]
    fn the_bar_glides_and_arrives() {
        let (mut s, mut n) = (0.0, 0);
        while s < 1.0 {
            let next = ease(s, 1.0, 1.0 / 60.0);
            assert!(next > s && next - s < 0.12);
            s = next;
            n += 1;
            assert!(n < 120);
        }
        assert_eq!(ease(0.5, 0.4, 0.016), 0.5); // never backwards
    }
}
