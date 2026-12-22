//! The game's archives (RPF6): new versions of some files put into an archive, with an exact undo.
//!
//! What MagicRDR is used for by hand. The game's archive is a small encrypted table (one 20-byte record per file:
//! name hash, length, place, flags) followed by the files. A file is replaced by ADDING the new one at the archive's
//! end and pointing its record at it; the old file's bytes stay where they were. So nothing of the player's is ever
//! overwritten except the table, and the undo is: put the old table back, cut the added end off.
//!
//! Before the first byte is written the old table goes into `<archive>.ju-undo` (the journal). A power cut at any
//! moment leaves either the untouched archive or one the next run puts back from the journal.
//!
//! The archive key is never in this program: it is found in the player's own RDR.exe.

use aes::cipher::{BlockCipherDecrypt, BlockCipherEncrypt, KeyInit};
use aes::{Aes256, Block};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

pub type Res<T> = Result<T, String>;

const ALIGN: u64 = 2048;
const KEY_HINT: usize = 0x2293500; // v1.0.40
const ENCRYPTED: u32 = 0xffff_fffd;
const RECORD: usize = 20;

fn be(b: &[u8], o: usize) -> u32 {
    u32::from_be_bytes(b[o..o + 4].try_into().unwrap())
}
fn put_be(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_be_bytes());
}
fn le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn up(v: u64) -> u64 {
    v.div_ceil(ALIGN) * ALIGN
}
fn io(p: &Path) -> impl Fn(std::io::Error) -> String + '_ {
    move |e| format!("{}: {e}", p.display())
}
pub fn sha(b: &[u8]) -> String {
    Sha256::digest(b).iter().map(|x| format!("{x:02x}")).collect()
}

/// The game's name hash (Jenkins one-at-a-time, lower case).
pub fn joaat(s: &str) -> u32 {
    let mut h = 0u32;
    for c in s.to_ascii_lowercase().bytes() {
        h = h.wrapping_add(c as u32);
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h.wrapping_add(h << 15)
}

// ---- the key

#[derive(Clone)]
pub struct Key(Aes256);

impl Key {
    pub fn new(k: &[u8]) -> Key {
        Key(Aes256::new_from_slice(k).expect("32 bytes"))
    }
    /// 16 rounds of AES-256-ECB, as the game does it (a tail shorter than a block stays as it is).
    pub fn decrypt(&self, buf: &mut [u8]) {
        for c in buf.chunks_exact_mut(16) {
            let mut b = Block::default();
            b.copy_from_slice(c);
            for _ in 0..16 {
                self.0.decrypt_block(&mut b);
            }
            c.copy_from_slice(&b);
        }
    }
    pub fn encrypt(&self, buf: &mut [u8]) {
        for c in buf.chunks_exact_mut(16) {
            let mut b = Block::default();
            b.copy_from_slice(c);
            for _ in 0..16 {
                self.0.encrypt_block(&mut b);
            }
            c.copy_from_slice(&b);
        }
    }
    /// The right key turns a table's first block into the root folder's record.
    fn fits(cand: &[u8], first: &[u8; 16]) -> bool {
        let mut b = *first;
        Key::new(cand).decrypt(&mut b);
        b[..12] == [0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 1]
    }
    /// Found in the game's exe by trying it on an archive's first table block.
    pub fn find(exe: &[u8], first: &[u8; 16]) -> Option<Key> {
        let at = |o: usize| exe.get(o..o + 32).filter(|k| Key::fits(k, first)).map(Key::new);
        if let Some(k) = at(KEY_HINT) {
            return Some(k);
        }
        // another game build: every 4th byte, skipping what cannot be a random key (few distinct bytes)
        (0..exe.len().saturating_sub(31)).step_by(4).find_map(|o| {
            let mut seen = [0u64; 4];
            for &v in &exe[o..o + 32] {
                seen[(v >> 6) as usize] |= 1 << (v & 63);
            }
            (seen.iter().map(|s| s.count_ones()).sum::<u32>() >= 24).then(|| at(o)).flatten()
        })
    }
}

// ---- the archive

pub struct Archive {
    pub path: PathBuf,
    header: [u8; 16],
    /// the table as stored in the file
    stored: Vec<u8>,
    table: Vec<u8>,
    encrypted: bool,
    pub size: u64,
}

fn read_table(path: &Path) -> Res<([u8; 16], Vec<u8>, u64)> {
    let mut f = File::open(path).map_err(io(path))?;
    let size = f.metadata().map_err(io(path))?.len();
    let mut h = [0u8; 16];
    f.read_exact(&mut h).map_err(io(path))?;
    if &h[..4] != b"RPF6" {
        return Err(format!("{} is not one of the game's archives (no RPF6 header)", path.display()));
    }
    let len = (be(&h, 4) as u64 * RECORD as u64).div_ceil(16) * 16;
    if len == 0 || 16 + len > size {
        return Err(format!("{} is cut short", path.display()));
    }
    let mut t = vec![0u8; len as usize];
    f.read_exact(&mut t).map_err(io(path))?;
    Ok((h, t, size))
}

/// An archive's first table block, for `Key::find`; None for one stored without encryption (it needs no key).
pub fn first_block(path: &Path) -> Res<Option<[u8; 16]>> {
    let (h, t, _) = read_table(path)?;
    Ok((be(&h, 12) == ENCRYPTED).then(|| t[..16].try_into().unwrap()))
}

pub struct Edit {
    /// e.g. `fragments/revolver_cattleman01x.wft`
    pub path: String,
    pub data: Vec<u8>,
}

impl Archive {
    pub fn open(path: &Path, key: &Key) -> Res<Archive> {
        let (header, stored, size) = read_table(path)?;
        let encrypted = match be(&header, 12) {
            ENCRYPTED => true,
            0 => false,
            t => return Err(format!("{}: an unknown kind of archive ({t:#x})", path.display())),
        };
        let mut table = stored.clone();
        if encrypted {
            key.decrypt(&mut table);
        }
        let a = Archive { path: path.into(), header, stored, table, encrypted, size };
        if a.rec(0)[..3] != [0, 0, 0x8000_0001] {
            return Err(format!("{}: its table did not decrypt", path.display()));
        }
        Ok(a)
    }
    fn count(&self) -> usize {
        be(&self.header, 4) as usize
    }
    fn rec(&self, i: usize) -> [u32; 5] {
        std::array::from_fn(|k| be(&self.table, RECORD * i + 4 * k))
    }
    /// The record of a file by its path. Names are matched by hash: some archives' name lists are not where the header
    /// says (Reality Redemption's).
    fn find(&self, path: &str) -> Res<usize> {
        let mut dir = 0usize;
        let parts: Vec<&str> = path.split('/').collect();
        for (n, part) in parts.iter().enumerate() {
            let [_, _, b, c, _] = self.rec(dir);
            let first = (b & 0x7fff_ffff) as usize;
            let last = first.saturating_add(c as usize).min(self.count());
            let is_dir = n + 1 < parts.len();
            let hit: Vec<usize> = (first..last)
                .filter(|&j| self.rec(j)[0] == joaat(part) && (self.rec(j)[2] & 0x8000_0000 != 0) == is_dir)
                .collect();
            if hit.len() != 1 {
                return Err(format!("{}: {} entries named {path}, need exactly one", self.path.display(), hit.len()));
            }
            dir = hit[0];
        }
        Ok(dir)
    }
    fn place(r: &[u32; 5]) -> (u64, usize) {
        let mask = if r[3] & 0x8000_0000 != 0 { 0x7fff_ff00 } else { 0x7fff_ffff };
        ((r[2] & mask) as u64 * 8, (r[1] & 0x7fff_ffff) as usize)
    }
    fn read_rec(&self, i: usize) -> Res<Vec<u8>> {
        let (at, len) = Archive::place(&self.rec(i));
        if at + len as u64 > self.size {
            return Err(format!("{}: an entry lies outside the archive", self.path.display()));
        }
        let mut f = File::open(&self.path).map_err(io(&self.path))?;
        f.seek(SeekFrom::Start(at)).map_err(io(&self.path))?;
        let mut v = vec![0u8; len];
        f.read_exact(&mut v).map_err(io(&self.path))?;
        Ok(v)
    }
    /// A file's stored bytes. `plain`: it must be stored uncompressed, no resource (the text tables).
    pub fn read(&self, path: &str, plain: bool) -> Res<Vec<u8>> {
        let i = self.find(path)?;
        if plain && self.rec(i)[3] & 0xc000_0000 != 0 {
            return Err(format!("{path}: not a plain file"));
        }
        self.read_rec(i)
    }

    /// The edit as this archive stores that file: wrapped when the entry is a compressed one.
    pub fn packed(&self, e: Edit) -> Res<Edit> {
        let c = self.rec(self.find(&e.path)?)[3];
        Ok(if c & 0xc000_0000 == 0x4000_0000 { Edit { data: zstd_wrap(&e.data)?, path: e.path } } else { e })
    }

    /// Which of the edits the archive does not hold already; every one is checked against its entry.
    pub fn missing<'a>(&self, edits: &'a [Edit]) -> Res<Vec<&'a Edit>> {
        let mut out = vec![];
        for e in edits {
            let i = self.find(&e.path)?;
            self.new_rec(i, e, 0)?;
            let (_, len) = Archive::place(&self.rec(i));
            if len != e.data.len() || self.read_rec(i)? != e.data {
                out.push(e);
            }
        }
        Ok(out)
    }

    fn new_rec(&self, i: usize, e: &Edit, at: u64) -> Res<[u32; 5]> {
        let [h, a, b, c, x] = self.rec(i);
        let len = e.data.len() as u32;
        if at / 8 > 0x7fff_ff00 || e.data.is_empty() || e.data.len() >= 0x4000_0000 {
            return Err(format!("{}: the archive has no room for it", e.path));
        }
        if c & 0x8000_0000 != 0 {
            // a resource: its own header (RSC05, type, flags) must be of the entry's kind
            if e.data.len() < 12 || &e.data[..4] != b"RSC\x05" {
                return Err(format!("{}: our file is not a game resource", e.path));
            }
            let (kind, flags) = (le(&e.data, 4), le(&e.data, 8));
            if kind != b & 0xff || flags & 0xc000_0000 != c & 0xc000_0000 {
                return Err(format!("{}: our file is of another kind than the game's", e.path));
            }
            Ok([h, a & 0x8000_0000 | len, (at / 8) as u32 & 0x7fff_ff00 | kind, flags, x])
        } else if c & 0x4000_0000 != 0 {
            let n = zstd_wrapped(&e.data).ok_or_else(|| format!("{}: compressed in this archive", e.path))?;
            Ok([h, a & 0x8000_0000 | len, (at / 8) as u32, 0x4000_0000 | n, x])
        } else {
            Ok([h, a & 0x8000_0000 | len, (at / 8) as u32, len, x])
        }
    }
}

// ---- compressed entries: the game keeps them as zstd (their record has 0x40000000 and the unpacked length). A small file
// goes in as a zstd frame that stores it unpacked: one raw block, the header of the game's own kind (length in 2 bytes)

const ZSTD: [u8; 5] = [0x28, 0xb5, 0x2f, 0xfd, 0x60];
fn zstd_wrap(d: &[u8]) -> Res<Vec<u8>> {
    if !(256..=65791).contains(&d.len()) {
        return Err(format!("a file of {} bytes cannot go into a compressed entry", d.len()));
    }
    let mut v = ZSTD.to_vec();
    v.extend(((d.len() - 256) as u16).to_le_bytes());
    v.extend(&((d.len() as u32) << 3 | 1).to_le_bytes()[..3]); // last block, raw, its length
    v.extend(d);
    Ok(v)
}
/// The unpacked length of such a frame.
fn zstd_wrapped(d: &[u8]) -> Option<u32> {
    let n = d.len().checked_sub(10)?;
    (d[..5] == ZSTD && u16::from_le_bytes([d[5], d[6]]) as usize + 256 == n).then_some(n as u32)
}

// ---- the journal

#[derive(Serialize, Deserialize)]
struct Journal {
    note: String,
    /// "writing" until the archive is finished and checked, then "done"
    state: String,
    /// this setup made the archive (a copy of the game's own in update\game): the undo deletes it
    created: bool,
    old_size: u64,
    old_table: String,
    new_size: u64,
    new_table_sha256: String,
}

pub fn journal_path(archive: &Path) -> PathBuf {
    let mut s = archive.as_os_str().to_owned();
    s.push(".ju-undo");
    s.into()
}
fn part_path(archive: &Path) -> PathBuf {
    let mut s = archive.as_os_str().to_owned();
    s.push(".ju-part");
    s.into()
}
fn save_journal(archive: &Path, j: &Journal) -> Res<()> {
    let p = journal_path(archive);
    let tmp = p.with_extension("ju-undo-new");
    let mut f = File::create(&tmp).map_err(io(&tmp))?;
    f.write_all(serde_json::to_string(j).unwrap().as_bytes()).map_err(io(&tmp))?;
    f.sync_all().map_err(io(&tmp))?;
    drop(f);
    fs::rename(&tmp, &p).map_err(io(&p))
}
fn load_journal(archive: &Path) -> Res<Option<Journal>> {
    let p = journal_path(archive);
    if !p.exists() {
        return Ok(None);
    }
    let s = fs::read_to_string(&p).map_err(io(&p))?;
    serde_json::from_str(&s).map(Some).map_err(|e| format!("{}: {e}", p.display()))
}
fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}
fn unhex(s: &str) -> Res<Vec<u8>> {
    (0..s.len() / 2)
        .map(|i| s.get(2 * i..2 * i + 2).and_then(|h| u8::from_str_radix(h, 16).ok()).ok_or_else(|| "a damaged undo file".into()))
        .collect()
}

#[derive(Debug, PartialEq, Clone, Copy)]
pub enum State {
    /// no journal: nothing of ours recorded here
    Clean,
    /// exactly as we left it: the undo is exact
    Ours,
    /// our write was cut off part-way
    Interrupted,
    /// another tool or a game update changed it after us
    ChangedSince,
}

pub fn state(archive: &Path) -> Res<State> {
    let Some(j) = load_journal(archive)? else { return Ok(State::Clean) };
    if j.state != "done" {
        return Ok(State::Interrupted);
    }
    if !archive.exists() {
        return Ok(State::ChangedSince);
    }
    let (_, t, size) = read_table(archive)?;
    Ok(if size == j.new_size && sha(&t) == j.new_table_sha256 { State::Ours } else { State::ChangedSince })
}

/// Puts the archive back exactly as it was before us. ChangedSince: nothing is touched.
pub fn undo(archive: &Path) -> Res<State> {
    let st = state(archive)?;
    if st == State::Clean || st == State::ChangedSince {
        return Ok(st);
    }
    let j = load_journal(archive)?.unwrap();
    let part = part_path(archive);
    if part.exists() {
        fs::remove_file(&part).map_err(io(&part))?;
    }
    if archive.exists() {
        if j.created {
            fs::remove_file(archive).map_err(io(archive))?;
        } else {
            let old = unhex(&j.old_table)?;
            let (_, t, size) = read_table(archive)?;
            if size < j.old_size || t.len() != old.len() {
                return Err(format!("{} is not the file the undo was made for; left alone", archive.display()));
            }
            let mut f = OpenOptions::new().read(true).write(true).open(archive).map_err(io(archive))?;
            f.seek(SeekFrom::Start(16)).map_err(io(archive))?;
            f.write_all(&old).map_err(io(archive))?;
            f.sync_all().map_err(io(archive))?;
            f.set_len(j.old_size).map_err(io(archive))?;
            f.sync_all().map_err(io(archive))?;
        }
    }
    let p = journal_path(archive);
    fs::remove_file(&p).map_err(io(&p))?;
    Ok(st)
}

/// A journal that no longer fits its archive is set aside (kept), so a new one can be made.
fn retire_journal(archive: &Path) -> Res<()> {
    let p = journal_path(archive);
    for n in 1.. {
        let to = PathBuf::from(format!("{}.old{n}", p.display()));
        if !to.exists() {
            return fs::rename(&p, &to).map_err(io(&p));
        }
    }
    unreachable!()
}

fn copy_file(from: &Path, to: &Path, progress: &mut dyn FnMut(f32)) -> Res<()> {
    let mut a = File::open(from).map_err(io(from))?;
    let total = a.metadata().map_err(io(from))?.len().max(1);
    let mut b = File::create(to).map_err(io(to))?;
    let mut buf = vec![0u8; 8 << 20];
    let mut done = 0u64;
    loop {
        let n = a.read(&mut buf).map_err(io(from))?;
        if n == 0 {
            break;
        }
        b.write_all(&buf[..n]).map_err(io(to))?;
        done += n as u64;
        progress(done as f32 / total as f32);
    }
    b.sync_all().map_err(io(to))
}

/// Where the edits go and what they start from.
pub struct Target {
    pub archive: PathBuf,
    /// the game's own archive, copied to `archive` first when `archive` does not exist
    pub stock: PathBuf,
}

impl Target {
    pub fn base(&self) -> &Path {
        if self.archive.exists() { &self.archive } else { &self.stock }
    }
}

/// Puts the edits in. Returns how many were new (0: all there already, nothing written). An earlier run of ours is
/// undone first, so upgrades never pile up.
pub fn apply(t: &Target, key: &Key, edits: &[Edit], progress: &mut dyn FnMut(f32)) -> Res<usize> {
    let ar = &t.archive;
    match state(ar)? {
        State::Interrupted => {
            undo(ar)?;
        }
        State::ChangedSince => retire_journal(ar)?,
        _ => {}
    }
    if ar.exists() && Archive::open(ar, key)?.missing(edits)?.is_empty() {
        return Ok(0);
    }
    if state(ar)? == State::Ours {
        undo(ar)?;
    }
    // everything is worked out and checked before anything is written
    let base = Archive::open(t.base(), key)?;
    let todo = base.missing(edits)?;
    let mut table = base.table.clone();
    let mut at = up(base.size);
    let mut plan = vec![];
    let mut touched = std::collections::HashSet::new();
    for e in &todo {
        let i = base.find(&e.path)?;
        let r = base.new_rec(i, e, at)?;
        for k in 0..5 {
            put_be(&mut table, RECORD * i + 4 * k, r[k]);
        }
        touched.extend(RECORD * i / 16..=(RECORD * i + RECORD - 1) / 16);
        plan.push((i, at, *e));
        at = up(at + e.data.len() as u64);
    }
    let mut stored = table.clone();
    if base.encrypted {
        key.encrypt(&mut stored);
    }
    for (k, (a, b)) in stored.chunks(16).zip(base.stored.chunks(16)).enumerate() {
        if a != b && !touched.contains(&k) {
            return Err("the archive's table does not re-encrypt to itself; nothing was written".into());
        }
    }
    let created = !ar.exists();
    let mut j = Journal {
        note: "John Unchained setup: how to undo what it put into the archive beside this file. Do not delete.".into(),
        state: "writing".into(),
        created,
        old_size: base.size,
        old_table: hex(&base.stored),
        new_size: at,
        new_table_sha256: sha(&stored),
    };
    if created {
        let dir = ar.parent().unwrap();
        fs::create_dir_all(dir).map_err(io(dir))?;
    }
    save_journal(ar, &j)?;
    let result = (|| -> Res<()> {
        if created {
            let part = part_path(ar);
            copy_file(&t.stock, &part, &mut |p| progress(p * 0.9))?;
            let mut perm = fs::metadata(&part).map_err(io(&part))?.permissions();
            #[allow(clippy::permissions_set_readonly_false)]
            perm.set_readonly(false);
            fs::set_permissions(&part, perm).map_err(io(&part))?;
            fs::rename(&part, ar).map_err(io(ar))?;
        }
        let mut f = OpenOptions::new().read(true).write(true).open(ar).map_err(io(ar))?;
        // the files first; the table, which makes the game see them, only once they are safely on the disk
        for (n, (_, at, e)) in plan.iter().enumerate() {
            f.seek(SeekFrom::Start(*at)).map_err(io(ar))?;
            f.write_all(&e.data).map_err(io(ar))?;
            progress(0.9 + 0.05 * (n + 1) as f32 / plan.len() as f32);
        }
        f.set_len(j.new_size).map_err(io(ar))?;
        f.sync_all().map_err(io(ar))?;
        f.seek(SeekFrom::Start(16)).map_err(io(ar))?;
        f.write_all(&stored).map_err(io(ar))?;
        f.sync_all().map_err(io(ar))?;
        drop(f);
        // read it back: only our records differ, each file reads back
        let now = Archive::open(ar, key)?;
        for i in 0..base.count() {
            if now.rec(i) != base.rec(i) && !plan.iter().any(|p| p.0 == i) {
                return Err("check failed: another file's record changed".into());
            }
        }
        for (i, _, e) in &plan {
            if now.read_rec(*i)? != e.data {
                return Err(format!("check failed: {} does not read back", e.path));
            }
        }
        progress(1.0);
        Ok(())
    })();
    if let Err(e) = result {
        return Err(match undo(ar) {
            Ok(_) => format!("{e}. The archive was put back as it was."),
            Err(u) => format!("{e}. Putting the archive back failed too ({u}): run the setup again."),
        });
    }
    j.state = "done".into();
    save_journal(ar, &j)?;
    Ok(plan.len())
}

#[cfg(test)]
pub mod tests {
    use super::*;

    pub fn key_bytes() -> [u8; 32] {
        std::array::from_fn(|i| (i as u8).wrapping_mul(73).wrapping_add(19))
    }
    pub fn res(kind: u32, fill: u8, n: usize) -> Vec<u8> {
        let mut v = b"RSC\x05".to_vec();
        v.extend(kind.to_le_bytes());
        v.extend(0xc000_1234u32.to_le_bytes());
        v.extend(std::iter::repeat(fill).take(n));
        v
    }
    /// A small archive with one folder: files (name, bytes, is a resource).
    pub fn make(path: &Path, dir: &str, files: &[(&str, Vec<u8>, bool)], encrypted: bool) {
        let n = files.len() + 2;
        let tl = (n * 20).div_ceil(16) * 16;
        let mut t = vec![0u8; tl];
        let mut put = |i: usize, r: [u32; 5]| (0..5).for_each(|k| put_be(&mut t, 20 * i + 4 * k, r[k]));
        put(0, [0, 0, 0x8000_0001, 1, 1]);
        put(1, [joaat(dir), 0, 0x8000_0002, files.len() as u32, files.len() as u32]);
        let mut body = vec![];
        let start = up(16 + tl as u64);
        for (i, (name, d, r)) in files.iter().enumerate() {
            let at = start + body.len() as u64;
            put(i + 2, if *r {
                [joaat(name), d.len() as u32, (at / 8) as u32 | le(d, 4), le(d, 8), 0]
            } else {
                [joaat(name), d.len() as u32, (at / 8) as u32, d.len() as u32, 0]
            });
            body.extend(d);
            body.resize(up(body.len() as u64) as usize, 0);
        }
        if encrypted {
            Key::new(&key_bytes()).encrypt(&mut t);
        }
        let mut o = b"RPF6".to_vec();
        o.extend((n as u32).to_be_bytes());
        o.extend(0u32.to_be_bytes());
        o.extend(if encrypted { ENCRYPTED } else { 0 }.to_be_bytes());
        o.extend(t);
        o.resize(start as usize, 0);
        o.extend(body);
        fs::write(path, o).unwrap();
    }
    fn tmp(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join("ju_setup_tests").join(name);
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }
    fn guns(path: &Path, enc: bool) {
        make(path, "fragments", &[("a.wft", res(138, 1, 5000), true), ("b.wft", res(138, 2, 300), true), ("c.wft", res(138, 3, 9000), true)], enc);
    }
    fn edits() -> Vec<Edit> {
        vec![Edit { path: "fragments/a.wft".into(), data: res(138, 9, 20000) }, Edit { path: "fragments/c.wft".into(), data: res(138, 8, 100) }]
    }
    fn at(d: &Path) -> Target {
        Target { archive: d.join("x.rpf"), stock: d.join("stock.rpf") }
    }

    #[test]
    fn in_place_and_exact_undo() {
        for enc in [true, false] {
            let d = tmp(&format!("inplace{enc}"));
            let (t, k) = (at(&d), Key::new(&key_bytes()));
            guns(&t.archive, enc);
            let before = fs::read(&t.archive).unwrap();
            assert_eq!(apply(&t, &k, &edits(), &mut |_| {}).unwrap(), 2);
            let a = Archive::open(&t.archive, &k).unwrap();
            assert_eq!(a.read("fragments/a.wft", false).unwrap(), res(138, 9, 20000));
            assert_eq!(a.read("fragments/b.wft", false).unwrap(), res(138, 2, 300));
            assert_eq!(a.size % ALIGN, 0);
            let done = fs::read(&t.archive).unwrap();
            assert_eq!(apply(&t, &k, &edits(), &mut |_| {}).unwrap(), 0, "a second run writes nothing");
            // an upgrade starts from the original again: the archive does not grow
            let mut e2 = edits();
            e2[0].data = res(138, 7, 20000);
            assert_eq!(apply(&t, &k, &e2, &mut |_| {}).unwrap(), 2);
            assert_eq!(fs::metadata(&t.archive).unwrap().len(), done.len() as u64);
            assert_eq!(undo(&t.archive).unwrap(), State::Ours);
            assert!(fs::read(&t.archive).unwrap() == before);
            assert!(!journal_path(&t.archive).exists());
        }
    }
    #[test]
    fn a_compressed_entry_stays_one() {
        let d = tmp("zstd");
        let (t, k) = (at(&d), Key::new(&key_bytes()));
        make(&t.archive, "tune", &[("a.fx", vec![7; 400], false), ("b.fx", vec![8; 400], false)], false);
        let mut f = fs::read(&t.archive).unwrap();
        f[16 + 20 * 2 + 12] |= 0x40; // the first file's record: compressed
        fs::write(&t.archive, &f).unwrap();
        let a = Archive::open(&t.archive, &k).unwrap();
        let new = |p: &str| Edit { path: p.into(), data: vec![9; 5000] };
        assert!(a.missing(&[new("tune/a.fx")]).is_err(), "never plain bytes in a compressed entry");
        let e = [a.packed(new("tune/a.fx")).unwrap(), a.packed(new("tune/b.fx")).unwrap()];
        assert_eq!((e[0].data.len(), e[1].data.len()), (5010, 5000));
        assert_eq!(e[0].data[..10], [0x28, 0xb5, 0x2f, 0xfd, 0x60, 0x88, 0x12, 0x41, 0x9c, 0]);
        assert_eq!(apply(&t, &k, &e, &mut |_| {}).unwrap(), 2);
        let a = Archive::open(&t.archive, &k).unwrap();
        assert_eq!((a.rec(2)[3], a.rec(3)[3]), (0x4000_0000 | 5000, 5000));
        undo(&t.archive).unwrap();
        assert!(fs::read(&t.archive).unwrap() == f);
        assert!(zstd_wrap(&[1; 100]).is_err() && zstd_wrap(&vec![1; 70_000]).is_err());
    }
    #[test]
    fn copy_of_the_games_own() {
        let d = tmp("copy");
        let (t, k) = (at(&d), Key::new(&key_bytes()));
        guns(&t.stock, true);
        let stock = fs::read(&t.stock).unwrap();
        assert_eq!(apply(&t, &k, &edits(), &mut |_| {}).unwrap(), 2);
        assert!(fs::read(&t.stock).unwrap() == stock);
        undo(&t.archive).unwrap();
        assert!(!t.archive.exists() && fs::read(&t.stock).unwrap() == stock);
    }
    #[test]
    fn cut_off_at_any_point_is_put_back() {
        let d = tmp("cut");
        let (t, k) = (at(&d), Key::new(&key_bytes()));
        guns(&t.archive, true);
        let before = fs::read(&t.archive).unwrap();
        apply(&t, &k, &edits(), &mut |_| {}).unwrap();
        let after = fs::read(&t.archive).unwrap();
        let mut j = load_journal(&t.archive).unwrap().unwrap();
        j.state = "writing".into();
        for stage in 0..4 {
            let mut f = match stage {
                0 => before.clone(),                                     // the journal only
                1 => [&before[..], &after[before.len()..][..3000]].concat(), // part of the files
                2 => [&before[..], &after[before.len()..]].concat(),     // all files, the old table
                _ => after.clone(),
            };
            if stage == 3 {
                f[16..40].copy_from_slice(&before[16..40]); // half a table
            }
            fs::write(&t.archive, &f).unwrap();
            save_journal(&t.archive, &j).unwrap();
            assert_eq!(state(&t.archive).unwrap(), State::Interrupted);
            assert_eq!(undo(&t.archive).unwrap(), State::Interrupted);
            assert!(fs::read(&t.archive).unwrap() == before, "stage {stage}");
        }
    }
    #[test]
    fn changed_by_others_is_left_alone() {
        let d = tmp("changed");
        let (t, k) = (at(&d), Key::new(&key_bytes()));
        guns(&t.archive, true);
        apply(&t, &k, &edits(), &mut |_| {}).unwrap();
        make(&t.archive, "fragments", &[("a.wft", res(138, 5, 10), true), ("c.wft", res(138, 6, 10), true)], true);
        let theirs = fs::read(&t.archive).unwrap();
        assert_eq!(undo(&t.archive).unwrap(), State::ChangedSince);
        assert!(fs::read(&t.archive).unwrap() == theirs);
        assert_eq!(apply(&t, &k, &edits(), &mut |_| {}).unwrap(), 2);
        undo(&t.archive).unwrap();
        assert!(fs::read(&t.archive).unwrap() == theirs, "back to theirs, not to ours");
    }
    #[test]
    fn refusals_write_nothing() {
        let d = tmp("refuse");
        let (t, k) = (at(&d), Key::new(&key_bytes()));
        guns(&t.archive, true);
        let before = fs::read(&t.archive).unwrap();
        for e in [
            Edit { path: "fragments/zzz.wft".into(), data: res(138, 1, 10) },
            Edit { path: "fragments/a.wft".into(), data: res(7, 1, 10) },
            Edit { path: "fragments/a.wft".into(), data: b"not a resource".to_vec() },
        ] {
            assert!(apply(&t, &k, &[e], &mut |_| {}).is_err());
        }
        assert!(Archive::open(&t.archive, &Key::new(&[7; 32])).is_err(), "a wrong key");
        assert!(fs::read(&t.archive).unwrap() == before && !journal_path(&t.archive).exists());
    }
    #[test]
    fn key_found_anywhere() {
        let d = tmp("key");
        let p = d.join("x.rpf");
        guns(&p, true);
        let first = first_block(&p).unwrap().unwrap();
        let mut exe = vec![0x90u8; 200_000];
        exe[123_456..123_488].copy_from_slice(&key_bytes());
        assert!(Key::find(&exe, &first).is_some());
        exe[123_460] ^= 1;
        assert!(Key::find(&exe, &first).is_none());
    }
}
