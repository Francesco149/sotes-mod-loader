//! Gamepad input for the Game Mode screen (Linux): every `/dev/input/event*` device with a south face button,
//! read raw (evdev structs; no udev / SDL link), turned into a few navigation events.  Under Steam's Game Mode the
//! Deck's controls reach a non-Steam shortcut as Steam Input's virtual pad; a USB / Bluetooth pad works the same.
//! Windows: XInput, polled every 16 ms.

use std::sync::mpsc::{channel, Receiver, Sender};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[allow(dead_code)] // X / Y / L1 / R1 / Select: read, not bound yet
pub enum Pad {
    Up,
    Down,
    Left,
    Right,
    A,
    B,
    X,
    Y,
    L1,
    R1,
    Start,
    Select,
}

/// Start the reader; `wake` is called after each event (request a repaint).
pub fn start(wake: impl Fn() + Send + Sync + 'static) -> Receiver<Pad> {
    let (tx, rx) = channel();
    #[cfg(target_os = "linux")]
    linux::spawn(tx, std::sync::Arc::new(wake));
    #[cfg(windows)]
    xinput::spawn(tx, std::sync::Arc::new(wake));
    #[cfg(not(any(target_os = "linux", windows)))]
    {
        let _ = (tx, wake);
    }
    rx
}

/// Forward a press — unless the same press just came from another device: Steam Input mirrors an external pad
/// as its own virtual pad, and both can be readable (measured: one press read twice).
#[allow(dead_code)]
fn send_from(tx: &Sender<Pad>, p: Pad, dev: usize) -> bool {
    use std::sync::Mutex;
    use std::time::{Duration, Instant};
    static LAST: Mutex<Option<(Pad, Instant, usize)>> = Mutex::new(None);
    let mut last = LAST.lock().unwrap();
    if let Some((lp, t, d)) = *last {
        if lp == p && d != dev && t.elapsed() < Duration::from_millis(40) {
            return true;
        }
    }
    *last = Some((p, Instant::now(), dev));
    tx.send(p).is_ok()
}

#[cfg(target_os = "linux")]
mod linux {
    use super::{send_from, Pad};
    use std::collections::HashSet;
    use std::fs::File;
    use std::io::Read;
    use std::os::fd::AsRawFd;
    use std::sync::mpsc::Sender;
    use std::sync::{Arc, Mutex};
    use std::time::{Duration, Instant};

    const EV_KEY: u16 = 0x01;
    const EV_ABS: u16 = 0x03;
    const BTN_SOUTH: u16 = 0x130;
    const BTN_EAST: u16 = 0x131;
    const BTN_NORTH: u16 = 0x133;
    const BTN_WEST: u16 = 0x134;
    const BTN_TL: u16 = 0x136;
    const BTN_TR: u16 = 0x137;
    const BTN_SELECT: u16 = 0x13a;
    const BTN_START: u16 = 0x13b;
    const BTN_DPAD_UP: u16 = 0x220;
    const BTN_DPAD_DOWN: u16 = 0x221;
    const BTN_DPAD_LEFT: u16 = 0x222;
    const BTN_DPAD_RIGHT: u16 = 0x223;
    const ABS_X: u16 = 0x00;
    const ABS_Y: u16 = 0x01;
    const ABS_HAT0X: u16 = 0x10;
    const ABS_HAT0Y: u16 = 0x11;

    // _IOC(dir=2 read, type 'E', nr, size)
    fn ioc_read(nr: u64, size: u64) -> u64 {
        (2 << 30) | (size << 16) | ((b'E' as u64) << 8) | nr
    }

    fn has_south_button(f: &File) -> bool {
        let mut bits = [0u8; 96]; // KEY_MAX 0x2ff → 768 bits
        let req = ioc_read(0x20 + EV_KEY as u64, bits.len() as u64); // EVIOCGBIT(EV_KEY)
        let r = unsafe { libc::ioctl(f.as_raw_fd(), req as _, bits.as_mut_ptr()) };
        r > 0 && bits[(BTN_SOUTH / 8) as usize] & (1 << (BTN_SOUTH % 8)) != 0
    }

    /// (min, max) of an absolute axis (EVIOCGABS).
    fn abs_range(f: &File, code: u16) -> Option<(i32, i32)> {
        let mut info = [0i32; 6]; // value, min, max, fuzz, flat, resolution
        let req = ioc_read(0x40 + code as u64, 24);
        let r = unsafe { libc::ioctl(f.as_raw_fd(), req as _, info.as_mut_ptr()) };
        (r >= 0 && info[2] > info[1]).then_some((info[1], info[2]))
    }

    pub fn spawn(tx: Sender<Pad>, wake: Arc<dyn Fn() + Send + Sync>) {
        let open: Arc<Mutex<HashSet<String>>> = Arc::default();
        std::thread::spawn(move || loop {
            if let Ok(rd) = std::fs::read_dir("/dev/input") {
                for e in rd.flatten() {
                    let path = e.path();
                    let name = path.to_string_lossy().into_owned();
                    if !name.contains("/event") || open.lock().unwrap().contains(&name) {
                        continue;
                    }
                    let f = match File::open(&path) {
                        Ok(f) => f,
                        Err(e) => {
                            if open.lock().unwrap().insert(name.clone()) {
                                crate::platform::log(&format!("pad: {name}: can't open ({e})"));
                            }
                            continue;
                        }
                    };
                    if !has_south_button(&f) {
                        crate::platform::log(&format!("pad: {name}: not a gamepad"));
                        open.lock().unwrap().insert(name); // not a pad: don't re-probe
                        continue;
                    }
                    open.lock().unwrap().insert(name.clone());
                    crate::platform::log(&format!("pad: {name}: gamepad, reading"));
                    let (tx, wake, open) = (tx.clone(), wake.clone(), open.clone());
                    std::thread::spawn(move || {
                        read_device(f, &tx, &*wake, name.bytes().fold(0usize, |h, b| h.wrapping_mul(31).wrapping_add(b as usize)));
                        open.lock().unwrap().remove(&name); // unplugged: re-probe later
                    });
                }
            }
            std::thread::sleep(Duration::from_secs(2));
        });
    }

    fn read_device(mut f: File, tx: &Sender<Pad>, wake: &(dyn Fn() + Send + Sync), dev: usize) {
        let sx = abs_range(&f, ABS_X);
        let sy = abs_range(&f, ABS_Y);
        // stick: a direction fires on entering the outer 60 %, then repeats while held
        let mut stick: Option<(Pad, Instant, bool)> = None;
        let (mut x, mut y) = (0.0f32, 0.0f32);
        let mut buf = [0u8; 24];
        loop {
            if f.read_exact(&mut buf).is_err() {
                return;
            }
            let typ = u16::from_ne_bytes([buf[16], buf[17]]);
            let code = u16::from_ne_bytes([buf[18], buf[19]]);
            let val = i32::from_ne_bytes([buf[20], buf[21], buf[22], buf[23]]);
            let ev = match (typ, code) {
                (EV_KEY, _) if val == 1 => match code {
                    BTN_SOUTH => Some(Pad::A),
                    BTN_EAST => Some(Pad::B),
                    BTN_NORTH => Some(Pad::X),
                    BTN_WEST => Some(Pad::Y),
                    BTN_TL => Some(Pad::L1),
                    BTN_TR => Some(Pad::R1),
                    BTN_START => Some(Pad::Start),
                    BTN_SELECT => Some(Pad::Select),
                    BTN_DPAD_UP => Some(Pad::Up),
                    BTN_DPAD_DOWN => Some(Pad::Down),
                    BTN_DPAD_LEFT => Some(Pad::Left),
                    BTN_DPAD_RIGHT => Some(Pad::Right),
                    _ => None,
                },
                (EV_ABS, ABS_HAT0X) => match val {
                    v if v < 0 => Some(Pad::Left),
                    v if v > 0 => Some(Pad::Right),
                    _ => None,
                },
                (EV_ABS, ABS_HAT0Y) => match val {
                    v if v < 0 => Some(Pad::Up),
                    v if v > 0 => Some(Pad::Down),
                    _ => None,
                },
                (EV_ABS, ABS_X) | (EV_ABS, ABS_Y) => {
                    let r = if code == ABS_X { sx } else { sy };
                    if let Some((lo, hi)) = r {
                        let n = (2.0 * (val - lo) as f32 / (hi - lo) as f32) - 1.0;
                        if code == ABS_X { x = n } else { y = n }
                    }
                    let dir = if x.abs() < 0.6 && y.abs() < 0.6 {
                        None
                    } else if x.abs() > y.abs() {
                        Some(if x < 0.0 { Pad::Left } else { Pad::Right })
                    } else {
                        Some(if y < 0.0 { Pad::Up } else { Pad::Down })
                    };
                    match (dir, stick) {
                        (None, _) => {
                            stick = None;
                            None
                        }
                        (Some(d), Some((cur, t, repeated))) if d == cur => {
                            let gap = if repeated { 120 } else { 400 };
                            if t.elapsed() >= Duration::from_millis(gap) {
                                stick = Some((d, Instant::now(), true));
                                Some(d)
                            } else {
                                None
                            }
                        }
                        (Some(d), _) => {
                            stick = Some((d, Instant::now(), false));
                            Some(d)
                        }
                    }
                }
                _ => None,
            };
            if let Some(p) = ev {
                if !send_from(tx, p, dev) {
                    return;
                }
                wake();
            }
        }
    }
}

#[cfg(windows)]
mod xinput {
    use super::{send_from, Pad};
    use std::ffi::c_void;
    use std::sync::mpsc::Sender;
    use std::sync::Arc;
    use std::time::{Duration, Instant};

    #[repr(C)]
    #[derive(Default, Clone, Copy)]
    struct Gamepad {
        buttons: u16,
        lt: u8,
        rt: u8,
        lx: i16,
        ly: i16,
        rx: i16,
        ry: i16,
    }
    #[repr(C)]
    #[derive(Default, Clone, Copy)]
    struct State {
        packet: u32,
        pad: Gamepad,
    }
    type GetState = unsafe extern "system" fn(u32, *mut State) -> u32;
    extern "system" {
        fn LoadLibraryA(name: *const u8) -> *mut c_void;
        fn GetProcAddress(m: *mut c_void, name: *const u8) -> *mut c_void;
    }

    fn load() -> Option<GetState> {
        for dll in [&b"xinput1_4.dll\0"[..], b"xinput1_3.dll\0", b"xinput9_1_0.dll\0"] {
            unsafe {
                let m = LoadLibraryA(dll.as_ptr());
                if m.is_null() {
                    continue;
                }
                let f = GetProcAddress(m, b"XInputGetState\0".as_ptr());
                if !f.is_null() {
                    return Some(std::mem::transmute::<*mut c_void, GetState>(f));
                }
            }
        }
        None
    }

    const MAP: [(u16, Pad); 12] = [
        (0x0001, Pad::Up),
        (0x0002, Pad::Down),
        (0x0004, Pad::Left),
        (0x0008, Pad::Right),
        (0x1000, Pad::A),
        (0x2000, Pad::B),
        (0x4000, Pad::X),
        (0x8000, Pad::Y),
        (0x0100, Pad::L1),
        (0x0200, Pad::R1),
        (0x0010, Pad::Start),
        (0x0020, Pad::Select),
    ];

    pub fn spawn(tx: Sender<Pad>, wake: Arc<dyn Fn() + Send + Sync>) {
        let Some(get) = load() else {
            crate::platform::log("pad: no XInput");
            return;
        };
        std::thread::spawn(move || {
            let mut prev = [0u16; 4];
            let mut stick: [Option<(Pad, Instant, bool)>; 4] = [None; 4];
            loop {
                for i in 0..4u32 {
                    let mut st = State::default();
                    if unsafe { get(i, &mut st) } != 0 {
                        continue;
                    }
                    let b = st.pad.buttons;
                    let mut evs: Vec<Pad> =
                        MAP.iter().filter(|(m, _)| b & m != 0 && prev[i as usize] & m == 0).map(|(_, p)| *p).collect();
                    prev[i as usize] = b;
                    // left stick: a direction past 60 % fires, then repeats while held (400 ms, then 120 ms)
                    let (x, y) = (st.pad.lx as f32 / 32767.0, st.pad.ly as f32 / 32767.0);
                    let dir = if x.abs() < 0.6 && y.abs() < 0.6 {
                        None
                    } else if x.abs() > y.abs() {
                        Some(if x < 0.0 { Pad::Left } else { Pad::Right })
                    } else {
                        Some(if y > 0.0 { Pad::Up } else { Pad::Down }) // XInput: +y = up
                    };
                    let s = &mut stick[i as usize];
                    match (dir, *s) {
                        (None, _) => *s = None,
                        (Some(d), Some((cur, t, rep))) if d == cur => {
                            if t.elapsed() >= Duration::from_millis(if rep { 120 } else { 400 }) {
                                *s = Some((d, Instant::now(), true));
                                evs.push(d);
                            }
                        }
                        (Some(d), _) => {
                            *s = Some((d, Instant::now(), false));
                            evs.push(d);
                        }
                    }
                    for p in evs {
                        if !send_from(&tx, p, i as usize) {
                            return;
                        }
                        wake();
                    }
                }
                std::thread::sleep(Duration::from_millis(16));
            }
        });
    }
}
