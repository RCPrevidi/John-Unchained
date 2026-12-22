//! The game's text tables (`strings/*.strtbl`): one text changed, the rest kept.
//! u32 languages, u32 offset per language, ...; per language: u32 count, then entries of u32 key hash, 6 bytes,
//! u32 characters (the closing 0 included), UTF-16 text, 10 bytes.

use crate::rpf::{joaat, Archive, Edit, Res};
use std::collections::HashMap;

fn le(b: &[u8], o: usize) -> Res<usize> {
    b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()) as usize).ok_or_else(|| "a text table is cut short".into())
}

struct Table {
    offsets: Vec<usize>,
    /// per language: key hash -> (entry's place, characters)
    keys: Vec<HashMap<u32, (usize, usize)>>,
}

fn parse(t: &[u8]) -> Res<Table> {
    let odd = || "a text table has an unknown layout".to_string();
    let n = le(t, 0)?;
    if n == 0 || n > 64 {
        return Err(odd());
    }
    let offsets = (0..n).map(|i| le(t, 4 + 4 * i)).collect::<Res<Vec<_>>>()?;
    let mut keys = vec![];
    for &o in &offsets {
        let end = offsets.iter().copied().filter(|&e| e > o).min().unwrap_or(t.len());
        let mut q = o + 4;
        let mut m = HashMap::new();
        for _ in 0..le(t, o)? {
            let (h, nc) = (le(t, q)? as u32, le(t, q + 10)?);
            m.insert(h, (q, nc));
            q += 24 + 2 * nc;
        }
        if q != end {
            return Err(odd());
        }
        keys.push(m);
    }
    Ok(Table { offsets, keys })
}

pub fn set(t: &[u8], lang: usize, key: &str, text: &str) -> Res<Vec<u8>> {
    let p = parse(t)?;
    let &(q, nc) = p.keys.get(lang).and_then(|m| m.get(&joaat(key))).ok_or_else(|| format!("{key}: not in this text table"))?;
    let enc: Vec<u8> = text.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect();
    let tail = q + 14 + 2 * nc;
    let mut o = t[..q + 10].to_vec();
    o.extend(((enc.len() / 2) as u32).to_le_bytes());
    o.extend(&enc);
    o.extend(&t[tail..]);
    for (i, &at) in p.offsets.iter().enumerate() {
        if at > p.offsets[lang] {
            o[4 + 4 * i..8 + 4 * i].copy_from_slice(&((at + enc.len() - 2 * nc) as u32).to_le_bytes());
        }
    }
    parse(&o)?;
    Ok(o)
}

/// text_changes.tsv (table, language, key, text) worked into the archive's own tables.
pub fn edits(a: &Archive, tsv: &str) -> Res<Vec<Edit>> {
    let mut out: Vec<Edit> = vec![];
    for l in tsv.trim_start_matches('\u{feff}').lines().filter(|l| !l.is_empty() && !l.starts_with('#')) {
        let c: Vec<&str> = l.split('\t').collect();
        let [table, lang, key, text] = c[..] else { return Err(format!("text_changes.tsv: need 4 columns: {l}")) };
        let i = match out.iter().position(|e| e.path == table) {
            Some(i) => i,
            None => {
                out.push(Edit { path: table.into(), data: a.read(table, true)? });
                out.len() - 1
            }
        };
        let lang = lang.parse().map_err(|_| format!("text_changes.tsv: {lang}"))?;
        out[i].data = set(&out[i].data, lang, key, text)?;
    }
    Ok(out)
}

#[cfg(test)]
pub mod tests {
    use super::*;
    pub fn table(langs: &[&[(&str, &str)]]) -> Vec<u8> {
        let mut heads = (langs.len() as u32).to_le_bytes().to_vec();
        let mut body = vec![];
        let base = 4 + 4 * langs.len();
        for l in langs {
            heads.extend(((base + body.len()) as u32).to_le_bytes());
            body.extend((l.len() as u32).to_le_bytes());
            for (k, v) in *l {
                body.extend(joaat(k).to_le_bytes());
                body.extend([1; 6]);
                body.extend((v.encode_utf16().count() as u32 + 1).to_le_bytes());
                body.extend(v.encode_utf16().chain([0]).flat_map(u16::to_le_bytes));
                body.extend([2; 10]);
            }
        }
        [heads, body].concat()
    }
    #[test]
    fn one_text_changes_the_rest_stays() {
        let t = table(&[&[("A", "old"), ("B", "keep")], &[("A", "alt")]]);
        let want = table(&[&[("A", "a much longer Römer text"), ("B", "keep")], &[("A", "alt")]]);
        assert_eq!(set(&t, 0, "A", "a much longer Römer text").unwrap(), want);
        assert!(set(&t, 0, "NOPE", "x").is_err());
        assert!(set(&t[..t.len() - 1], 0, "A", "x").is_err());
    }
}
