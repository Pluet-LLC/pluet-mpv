// See test_dovi_rpu_shape.sh. Mutates libdovi's own test RPUs (bits, bytes,
// insertions, removals, cuts), gives each a matching CRC32 and 0x80 final
// byte, and runs both the fork's RPU check and libdovi's parse, conversion
// to 8.1 and write (the calls FFmpeg's dovi_convert makes) on it, the
// latter in a child process so that a stop is seen. Fails if an RPU the
// check takes stops libdovi, or if one of libdovi's test RPUs is refused.
// Usage: dovi-rpu-walk <mutants> <seed> <dir for failing inputs> <assets dir>
use dolby_vision::rpu::dovi_rpu::DoviRpu;
use dolby_vision::rpu::ConversionMode;
use std::collections::BTreeMap;
use std::panic;
use std::sync::{Arc, Mutex};

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 { let mut x = self.0; x ^= x << 13; x ^= x >> 7; x ^= x << 17; self.0 = x; x }
    fn below(&mut self, n: usize) -> usize { (self.next() % n as u64) as usize }
}

fn crc32_mpeg2(data: &[u8]) -> u32 {
    let mut crc: u32 = 0xffff_ffff;
    for &b in data {
        crc ^= (b as u32) << 24;
        for _ in 0..8 { crc = if crc & 0x8000_0000 != 0 { (crc << 1) ^ 0x04c1_1db7 } else { crc << 1 }; }
    }
    crc
}

fn clear_epb(d: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(d.len());
    let mut zeros = 0;
    for &b in d {
        if zeros >= 2 && b == 3 { zeros = 0; continue; }
        out.push(b);
        zeros = if b == 0 { zeros + 1 } else { 0 };
    }
    out
}

fn add_epb(d: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(d.len() + 8);
    let mut zeros = 0;
    for &b in d {
        if zeros >= 2 && b <= 3 { out.push(3); zeros = 0; }
        out.push(b);
        zeros = if b == 0 { zeros + 1 } else { 0 };
    }
    out
}

// RBSP starting at the 0x19 prefix byte, trailing zeros trimmed.
fn rbsp_of(nal: &[u8]) -> Option<Vec<u8>> {
    let start = nal.windows(3).position(|w| w == [0x19, 0x08, 0x09])?;
    let mut r = clear_epb(&nal[start..]);
    while r.last() == Some(&0) { r.pop(); }
    if r.len() < 8 || *r.last()? != 0x80 { return None; }
    Some(r)
}

fn seal(mut body: Vec<u8>) -> Vec<u8> {
    // body: 0x19 .. payload (no CRC, no final byte)
    let crc = crc32_mpeg2(&body[1..]);
    body.extend_from_slice(&crc.to_be_bytes());
    body.push(0x80);
    let mut nal = vec![0x7C, 0x01];
    nal.extend(add_epb(&body));
    nal
}


unsafe extern "C" {
    fn gate_check(nal: *const u8, size: usize) -> i32;
    fn fork() -> i32;
    fn pipe(fds: *mut i32) -> i32;
    fn read(fd: i32, buf: *mut u8, n: usize) -> isize;
    fn write(fd: i32, buf: *const u8, n: usize) -> isize;
    fn close(fd: i32) -> i32;
    fn waitpid(pid: i32, status: *mut i32, opts: i32) -> i32;
    fn _exit(code: i32) -> !;
    fn open(path: *const std::ffi::c_char, flags: i32, ...) -> i32;
    fn dup2(from: i32, to: i32) -> i32;
}

// 0: libdovi converted and wrote it, 1: libdovi gave an error, 2: it panicked
fn run_libdovi(nal: &[u8]) -> u8 {
    match panic::catch_unwind(|| {
        if let Ok(mut rpu) = DoviRpu::parse_unspec62_nalu(nal) {
            if rpu.convert_with_mode(ConversionMode::To81).is_ok() && rpu.write_hevc_unspec62_nalu().is_ok() {
                return 0u8;
            }
        }
        1u8
    }) { Ok(v) => v, Err(_) => 2 }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let iters: u64 = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(1_000_000);
    let seed: u64 = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(0x9e3779b97f4a7c15);
    let out_dir = args.get(3).cloned().unwrap_or_else(|| "crashes".into());
    let seeds_dir = args.get(4).cloned().unwrap_or_else(|| "../src/assets/tests".into());
    std::fs::create_dir_all(&out_dir).unwrap();
    let mut corpus: Vec<Vec<u8>> = Vec::new();
    let mut seeds_refused = 0;
    for e in std::fs::read_dir(&seeds_dir).unwrap() {
        let p = e.unwrap().path();
        if p.extension().map(|x| x == "bin").unwrap_or(false) {
            if let Some(r) = rbsp_of(&std::fs::read(&p).unwrap()) {
                let nal = seal(r[..r.len() - 5].to_vec());
                if DoviRpu::parse_unspec62_nalu(&nal).is_ok() {
                    if unsafe { gate_check(nal.as_ptr(), nal.len()) } == 0 {
                        eprintln!("TEST RPU REFUSED: {}", p.display());
                        seeds_refused += 1;
                    }
                    corpus.push(r[..r.len() - 5].to_vec());
                }
            }
        }
    }
    eprintln!("{} test RPUs parse, {} refused by the check", corpus.len(), seeds_refused);
    let last = Arc::new(Mutex::new(String::new()));
    let l2 = last.clone();
    panic::set_hook(Box::new(move |info| {
        let loc = info.location().map(|l| format!("{}:{}", l.file(), l.line())).unwrap_or_default();
        let msg = info.payload().downcast_ref::<String>().cloned()
            .or_else(|| info.payload().downcast_ref::<&str>().map(|s| s.to_string())).unwrap_or_default();
        *l2.lock().unwrap() = format!("{loc} {msg}");
    }));
    let mut rng = Rng(seed);
    // [gate][outcome]: outcome 0 converted, 1 error, 2 panic, 3 abort
    let mut table = [[0u64; 4]; 2];
    let mut sites: BTreeMap<String, u64> = BTreeMap::new();
    let mut saved = 0;
    let batch = 2000usize;
    let mut done = 0u64;
    while done < iters {
        let mut items: Vec<Vec<u8>> = Vec::with_capacity(batch);
        while items.len() < batch {
            let base = &corpus[rng.below(corpus.len())];
            let mut b = base.clone();
            let n = 1 + rng.below(6);
            for _ in 0..n {
                if b.len() <= 4 { break; }
                let at = 3 + rng.below(b.len() - 3);
                match rng.below(9) {
                    0 | 1 | 2 => b[at] ^= 1 << rng.below(8),
                    3 => b[at] = rng.next() as u8,
                    4 => b[at] = 0xff,
                    5 => { b.insert(at, rng.next() as u8); }
                    6 => { b.remove(at); }
                    7 => { let k = rng.below(8) + 1; for _ in 0..k { b.insert(at, rng.next() as u8); } }
                    _ => { let cut = 4 + rng.below(b.len() - 3); b.truncate(cut); }
                }
            }
            if b.len() < 3 || b[0] != 0x19 || b[1] != 0x08 || b[2] != 0x09 { continue; }
            let nal = seal(b);
            if nal.len() < 25 || nal.len() > 65536 { continue; }
            items.push(nal);
        }
        let gates: Vec<i32> = items.iter().map(|n| unsafe { gate_check(n.as_ptr(), n.len()) }).collect();
        let mut start = 0;
        while start < items.len() {
            let mut fds = [0i32; 2];
            unsafe { pipe(fds.as_mut_ptr()); }
            let pid = unsafe { fork() };
            if pid == 0 {
                // What libdovi prints as it stops on a refused RPU is not
                // wanted in the log.
                unsafe { close(fds[0]); let null = open(c"/dev/null".as_ptr(), 1); dup2(null, 2); }
                for k in start..items.len() {
                    let r = run_libdovi(&items[k]);
                    let mut rec = vec![r];
                    if r == 2 { rec.extend_from_slice(last.lock().unwrap().as_bytes()); }
                    rec.push(b'\n');
                    unsafe { write(fds[1], rec.as_ptr(), rec.len()); }
                }
                unsafe { _exit(0); }
            }
            unsafe { close(fds[1]); }
            let mut buf = Vec::new();
            let mut tmp = [0u8; 65536];
            loop {
                let n = unsafe { read(fds[0], tmp.as_mut_ptr(), tmp.len()) };
                if n <= 0 { break; }
                buf.extend_from_slice(&tmp[..n as usize]);
            }
            unsafe { close(fds[0]); let mut st = 0; waitpid(pid, &mut st, 0); }
            let mut k = start;
            for line in buf.split(|c| *c == b'\n') {
                if line.is_empty() || k >= items.len() { continue; }
                let r = line[0] as usize;
                table[(gates[k] != 0) as usize][r] += 1;
                if r == 2 {
                    let site = String::from_utf8_lossy(&line[1..]).to_string();
                    let key = format!("{} {}", if gates[k] != 0 { "TAKEN" } else { "refused" }, site.split(' ').next().unwrap_or(""));
                    if gates[k] != 0 {
                        let c = sites.entry(key.clone()).or_insert(0);
                        if *c == 0 { eprintln!("panic: {key} ({site})"); }
                        *c += 1;
                    }
                }
                if (r == 2 && gates[k] != 0) || (r == 0 && gates[k] == 0) {
                    if saved < 50 { saved += 1; std::fs::write(format!("{}/{}-{}.bin", out_dir, if r == 2 {"taken-panic"} else {"refused-converted"}, saved), &items[k]).unwrap(); }
                }
                k += 1;
            }
            if k < items.len() {
                // the child aborted on item k
                table[(gates[k] != 0) as usize][3] += 1;
                if gates[k] != 0 {
                    let c = sites.entry("TAKEN stop".to_string()).or_insert(0);
                    if *c == 0 { eprintln!("stop: TAKEN"); }
                    *c += 1;
                }
                if gates[k] != 0 && saved < 50 { saved += 1; std::fs::write(format!("{}/taken-stop-{}.bin", out_dir, saved), &items[k]).unwrap(); }
                k += 1;
            }
            start = k;
        }
        done += items.len() as u64;
    }
    println!("{done} valid-CRC mutants");
    for (g, name) in [(1, "taken by the check"), (0, "refused by the check")] {
        let t = table[g];
        println!("  {name}: {} converted by libdovi, {} libdovi error, {} panic, {} stop", t[0], t[1], t[2], t[3]);
    }
    for (k, v) in &sites { println!("  {v:>8}  {k}"); }
    let bad = table[1][2] + table[1][3];
    if bad > 0 || seeds_refused > 0 { println!("FAIL"); std::process::exit(1); }
    println!("ok");
}
