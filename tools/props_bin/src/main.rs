
use serde_json::Value;
use std::{fs, path::Path};

type Res<T> = Result<T, String>;

const OBJECTS: &[&str] = &[
    "satchel", "flask", "flask_cap", "tin", "tin_lid", "bottle_1", "cork_1", "bottle_2", "cork_2", "bottle_3", "cork_3", "bottle_4", "cork_4",
    "board", "compass_body", "compass_cover", "compass_sight", "compass_clip", "glass",
];
const FRAMES: &[&str] = &[
    "satchel_front", "flask_mouth", "bottle_1_mouth", "bottle_2_mouth", "bottle_3_mouth", "bottle_4_mouth", "tin_hinge", "page", "compass_face",
];
const KEYS: &[&str] = &["compass_body", "compass_cover", "compass_sight", "compass_clip"];
const MIPS: u32 = 3;

#[derive(Default, Clone, Debug)]
struct Mesh {
    name: String,
    v: Vec<[f32; 8]>,
    i: Vec<u16>,
}
struct Frame {
    name: String,
    f: [f32; 14],
}
struct Keys {
    name: String,
    k: Vec<[f32; 7]>,
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    if a.len() != 2 {
        eprintln!("usage: props_bin <folder with props.glb, atlas.png, points.json> <RDRVR_props.bin>");
        std::process::exit(2);
    }
    if let Err(e) = run(Path::new(&a[0]), Path::new(&a[1])) {
        eprintln!("props_bin: {e}");
        std::process::exit(1);
    }
}

fn run(dir: &Path, out: &Path) -> Res<()> {
    let read = |n: &str| fs::read(dir.join(n)).map_err(|e| format!("{n}: {e}"));
    let mut meshes = glb(&read("props.glb")?)?;
    let points: Value = serde_json::from_slice(&read("points.json")?).map_err(|e| format!("points.json: {e}"))?;
    let frames = frames(&points)?;
    let keys = keys(&points)?;
    for (what, want, have) in [
        ("object", OBJECTS, meshes.iter().map(|m| m.name.clone()).collect::<Vec<_>>()),
        ("frame", FRAMES, frames.iter().map(|f| f.name.clone()).collect()),
        ("motion", KEYS, keys.iter().map(|k| k.name.clone()).collect()),
    ] {
        let missing: Vec<_> = want.iter().filter(|w| !have.iter().any(|h| h == *w)).collect();
        if !missing.is_empty() {
            return Err(format!("no {what} {missing:?}"));
        }
    }
    lid_to_hinge(&mut meshes, &frames)?;
    let (side, rgba) = picture(&read("atlas.png")?)?;
    let bin = write(&meshes, &frames, &keys, side, &rgba)?;
    fs::write(out, &bin).map_err(|e| format!("{}: {e}", out.display()))?;
    for m in &meshes {
        println!("  {:<14} {:>6} vertices {:>6} triangles", m.name, m.v.len(), m.i.len() / 3);
    }
    println!("{}: {} objects, {} frames, {} motions, a {side} px picture, {} bytes", out.display(), meshes.len(), frames.len(), keys.len(), bin.len());
    Ok(())
}

fn lid_to_hinge(meshes: &mut [Mesh], frames: &[Frame]) -> Res<()> {
    let at = |n: &str| frames.iter().find(|f| f.name == n).map(|f| [f.f[9], f.f[10], f.f[11]]).ok_or(format!("no frame {n}"));
    let (seat, hinge) = (at("tin_seat")?, at("tin_hinge")?);
    let lid = meshes.iter_mut().find(|m| m.name == "tin_lid").ok_or("no tin_lid")?;
    for v in &mut lid.v {
        for k in 0..3 {
            v[k] += seat[k] - hinge[k];
        }
    }
    Ok(())
}


fn u32_at(b: &[u8], o: usize) -> Res<u32> {
    b.get(o..o + 4).map(|s| u32::from_le_bytes(s.try_into().unwrap())).ok_or("the glb is cut short".into())
}
fn index(v: &Value) -> Option<usize> {
    v.as_u64().map(|n| n as usize)
}

fn glb(b: &[u8]) -> Res<Vec<Mesh>> {
    if b.get(..4) != Some(b"glTF") || u32_at(b, 4)? != 2 {
        return Err("props.glb is not a glTF 2 binary".into());
    }
    let (mut json, mut bin, mut o) = (None, None, 12usize);
    while o + 8 <= b.len() {
        let (n, kind) = (u32_at(b, o)? as usize, u32_at(b, o + 4)?);
        let part = b.get(o + 8..o + 8 + n).ok_or("the glb is cut short")?;
        match kind {
            0x4E4F534A => json = Some(part),
            0x004E4942 => bin = Some(part),
            _ => {}
        }
        o += 8 + n;
    }
    let j: Value = serde_json::from_slice(json.ok_or("the glb has no scene")?).map_err(|e| format!("the glb's scene: {e}"))?;
    let bin = bin.ok_or("the glb has no data")?;
    let mut out: Vec<Mesh> = Vec::new();
    for node in j["nodes"].as_array().ok_or("the glb has no nodes")? {
        let Some(mesh) = index(&node["mesh"]) else { continue };
        let name = node["name"].as_str().unwrap_or("").to_string();
        if !OBJECTS.contains(&name.as_str()) {
            return Err(format!("an object the mod does not know: {name:?}"));
        }
        if out.iter().any(|m| m.name == name) {
            return Err(format!("{name} is there twice"));
        }
        let still = |v: &Value, want: &[f64]| v.is_null() || v.as_array().is_some_and(|a| a.len() == want.len() && a.iter().zip(want).all(|(x, w)| (x.as_f64().unwrap_or(9.0) - w).abs() < 1e-4));
        if !node["matrix"].is_null() || !still(&node["rotation"], &[0.0, 0.0, 0.0, 1.0]) || !still(&node["scale"], &[1.0, 1.0, 1.0]) {
            return Err(format!("{name}: its turn or size is not applied"));
        }
        let mut m = Mesh { name: name.clone(), ..Default::default() };
        for p in j["meshes"][mesh]["primitives"].as_array().ok_or(format!("{name}: no mesh"))? {
            if index(&p["mode"]).unwrap_or(4) != 4 {
                return Err(format!("{name}: not triangles"));
            }
            let floats = |what: &str, n: usize| -> Res<Vec<Vec<f32>>> {
                let a = index(&p["attributes"][what]).ok_or(format!("{name}: no {what}"))?;
                accessor(&j, bin, a, n).map_err(|e| format!("{name}: {what}: {e}"))
            };
            let (pos, nor, uv) = (floats("POSITION", 3)?, floats("NORMAL", 3)?, floats("TEXCOORD_0", 2)?);
            if nor.len() != pos.len() || uv.len() != pos.len() {
                return Err(format!("{name}: its lists differ in length"));
            }
            let base = m.v.len();
            for k in 0..pos.len() {
                m.v.push([pos[k][0], pos[k][1], pos[k][2], nor[k][0], nor[k][1], nor[k][2], uv[k][0], uv[k][1]]);
            }
            if m.v.len() > 65535 {
                return Err(format!("{name}: over 65535 vertices"));
            }
            let idx: Vec<usize> = match index(&p["indices"]) {
                Some(a) => accessor(&j, bin, a, 1).map_err(|e| format!("{name}: indices: {e}"))?.iter().map(|v| v[0] as usize).collect(),
                None => (0..pos.len()).collect(),
            };
            if idx.is_empty() || idx.len() % 3 != 0 || idx.iter().any(|&i| i >= pos.len()) {
                return Err(format!("{name}: its triangles are wrong"));
            }
            m.i.extend(idx.iter().map(|&i| (base + i) as u16));
        }
        if m.v.iter().flatten().any(|x| !x.is_finite()) {
            return Err(format!("{name}: holds no numbers"));
        }
        out.push(m);
    }
    Ok(out)
}

fn accessor(j: &Value, bin: &[u8], a: usize, n: usize) -> Res<Vec<Vec<f32>>> {
    let a = &j["accessors"][a];
    let want = ["", "SCALAR", "VEC2", "VEC3"][n];
    if a["type"].as_str() != Some(want) || !a["sparse"].is_null() {
        return Err(format!("not a plain {want}"));
    }
    let kind = index(&a["componentType"]).unwrap_or(0);
    let (size, full) = match kind {
        5126 => (4, 1.0),
        5121 => (1, 255.0),
        5123 => (2, 65535.0),
        5125 => (4, 1.0),
        _ => return Err(format!("numbers of kind {kind}")),
    };
    let scale = if a["normalized"].as_bool() == Some(true) { 1.0 / full } else { 1.0 };
    let view = &j["bufferViews"][index(&a["bufferView"]).ok_or("no data")?];
    let from = index(&view["byteOffset"]).unwrap_or(0) + index(&a["byteOffset"]).unwrap_or(0);
    let step = index(&view["byteStride"]).unwrap_or(size * n);
    let count = index(&a["count"]).ok_or("no count")?;
    let mut out = Vec::new();
    for i in 0..count {
        let mut v = Vec::with_capacity(n);
        for k in 0..n {
            let o = from + i * step + k * size;
            let s = bin.get(o..o + size).ok_or("cut short")?;
            v.push(match kind {
                5126 => f32::from_le_bytes(s.try_into().unwrap()),
                5121 => s[0] as f32 * scale,
                5123 => u16::from_le_bytes(s.try_into().unwrap()) as f32 * scale,
                _ => u32::from_le_bytes(s.try_into().unwrap()) as f32,
            });
        }
        out.push(v);
    }
    Ok(out)
}


fn numbers<const N: usize>(v: &Value) -> Option<[f32; N]> {
    let a = v.as_array().filter(|a| a.len() == N)?;
    let mut o = [0.0; N];
    for (x, y) in o.iter_mut().zip(a) {
        *x = y.as_f64()? as f32;
    }
    Some(o)
}

fn frames(p: &Value) -> Res<Vec<Frame>> {
    let mut out = Vec::new();
    for (name, v) in p["frames"].as_object().ok_or("points.json has no frames")? {
        let bad = |what: &str| format!("points.json: {name}: {what}");
        let axis = |what: &str, or: [f32; 3]| if v[what].is_null() { Ok(or) } else { numbers::<3>(&v[what]).ok_or(bad(what)) };
        let (r, u, o) = (axis("right", [1.0, 0.0, 0.0])?, axis("up", [0.0, 1.0, 0.0])?, axis("out", [0.0, 0.0, 1.0])?);
        let c = numbers::<3>(&v["centre"]).ok_or(bad("centre"))?;
        let cross = [r[1] * u[2] - r[2] * u[1], r[2] * u[0] - r[0] * u[2], r[0] * u[1] - r[1] * u[0]];
        let len = |a: [f32; 3]| (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt();
        if (len(r) - 1.0).abs() > 0.01 || (len(u) - 1.0).abs() > 0.01 || (0..3).any(|k| (cross[k] - o[k]).abs() > 0.02) {
            return Err(bad("right, up and out are not a right-handed frame"));
        }
        let size = |what: &str| v[what].as_f64().unwrap_or(0.0) as f32;
        out.push(Frame { name: name.clone(), f: [r[0], r[1], r[2], u[0], u[1], u[2], o[0], o[1], o[2], c[0], c[1], c[2], size("width"), size("height")] });
    }
    Ok(out)
}

fn keys(p: &Value) -> Res<Vec<Keys>> {
    let mut out = Vec::new();
    for (name, v) in p["keys"].as_object().ok_or("points.json has no keys")? {
        let k: Option<Vec<[f32; 7]>> = v.as_array().map(|a| a.iter().map(numbers::<7>).collect()).unwrap_or(None);
        let k = k.filter(|k| (1..=1000).contains(&k.len())).ok_or(format!("points.json: {name}: not 1 to 1000 samples of 7 numbers"))?;
        if k.iter().any(|q| (q[3..].iter().map(|x| x * x).sum::<f32>() - 1.0).abs() > 0.02) {
            return Err(format!("points.json: {name}: a turn is not a unit quaternion"));
        }
        out.push(Keys { name: name.clone(), k });
    }
    Ok(out)
}


fn picture(b: &[u8]) -> Res<(u32, Vec<u8>)> {
    let bad = |e: png::DecodingError| format!("atlas.png: {e}");
    let mut r = png::Decoder::new(std::io::Cursor::new(b)).read_info().map_err(bad)?;
    let mut px = vec![0; r.output_buffer_size().ok_or("atlas.png: too large")?];
    let i = r.next_frame(&mut px).map_err(bad)?;
    if i.color_type != png::ColorType::Rgba || i.bit_depth != png::BitDepth::Eight {
        return Err("atlas.png is not 8-bit RGBA".into());
    }
    if i.width != i.height || !i.width.is_power_of_two() || !(64..=4096).contains(&i.width) {
        return Err(format!("atlas.png is {} x {}", i.width, i.height));
    }
    px.truncate(i.width as usize * i.height as usize * 4);
    Ok((i.width, px))
}

fn half(side: usize, px: &[u8]) -> Vec<u8> {
    let light: Vec<f32> = (0..256).map(|v| (v as f32 / 255.0).powf(2.2)).collect();
    let n = side / 2;
    let mut out = vec![0; n * n * 4];
    for y in 0..n {
        for x in 0..n {
            let at = |dx: usize, dy: usize, k: usize| px[((y * 2 + dy) * side + x * 2 + dx) * 4 + k] as usize;
            for k in 0..4 {
                let four = [at(0, 0, k), at(1, 0, k), at(0, 1, k), at(1, 1, k)];
                out[(y * n + x) * 4 + k] = if k == 3 {
                    ((four.iter().sum::<usize>() + 2) / 4) as u8
                } else {
                    ((four.iter().map(|&v| light[v]).sum::<f32>() / 4.0).powf(1.0 / 2.2) * 255.0).round() as u8
                };
            }
        }
    }
    out
}


fn name24(n: &str) -> Res<[u8; 24]> {
    let mut o = [0; 24];
    if n.is_empty() || n.len() > 23 {
        return Err(format!("the name {n:?} does not fit"));
    }
    o[..n.len()].copy_from_slice(n.as_bytes());
    Ok(o)
}

fn write(meshes: &[Mesh], frames: &[Frame], keys: &[Keys], side: u32, rgba: &[u8]) -> Res<Vec<u8>> {
    let mut b = b"JUPR".to_vec();
    let word = |b: &mut Vec<u8>, n: u32| b.extend(n.to_le_bytes());
    let nums = |b: &mut Vec<u8>, f: &[f32]| f.iter().for_each(|x| b.extend(x.to_le_bytes()));
    for n in [1, meshes.len() as u32, frames.len() as u32, keys.len() as u32, side, MIPS] {
        word(&mut b, n);
    }
    for m in meshes {
        b.extend(name24(&m.name)?);
        word(&mut b, m.v.len() as u32);
        word(&mut b, m.i.len() as u32);
        m.v.iter().for_each(|v| nums(&mut b, v));
        m.i.iter().for_each(|i| b.extend(i.to_le_bytes()));
    }
    for f in frames {
        b.extend(name24(&f.name)?);
        nums(&mut b, &f.f);
    }
    for k in keys {
        b.extend(name24(&k.name)?);
        word(&mut b, k.k.len() as u32);
        k.k.iter().for_each(|q| nums(&mut b, q));
    }
    let mut px = rgba.to_vec();
    for m in 0..MIPS {
        b.extend(&px);
        px = half((side >> m) as usize, &px);
    }
    Ok(b)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn a_glb(node: Value, last: u16) -> Vec<u8> {
        let mut bin: Vec<u8> = Vec::new();
        for f in [0.0f32, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0] { bin.extend(f.to_le_bytes()) }
        for _ in 0..3 { for f in [0.0f32, 0.0, 1.0] { bin.extend(f.to_le_bytes()) } }
        for f in [0.0f32, 0.0, 0.5, 0.0, 0.0, 0.5] { bin.extend(f.to_le_bytes()) }
        for i in [0u16, 1, last, 0] { bin.extend(i.to_le_bytes()) }
        let j = json!({"nodes": [node, {"name": "an empty"}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3}]}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
                {"bufferView": 0, "byteOffset": 36, "componentType": 5126, "count": 3, "type": "VEC3"},
                {"bufferView": 0, "byteOffset": 72, "componentType": 5126, "count": 3, "type": "VEC2"},
                {"bufferView": 0, "byteOffset": 96, "componentType": 5123, "count": 3, "type": "SCALAR"}],
            "bufferViews": [{"buffer": 0, "byteLength": bin.len()}]});
        let mut s = serde_json::to_vec(&j).unwrap();
        while s.len() % 4 != 0 { s.push(b' ') }
        let mut b = b"glTF".to_vec();
        for n in [2u32, (28 + s.len() + bin.len()) as u32, s.len() as u32, 0x4E4F534A] { b.extend(n.to_le_bytes()) }
        b.extend(&s);
        for n in [bin.len() as u32, 0x004E4942] { b.extend(n.to_le_bytes()) }
        b.extend(&bin);
        b
    }

    #[test]
    fn a_mesh_is_read_and_a_wrong_one_refused() {
        let m = glb(&a_glb(json!({"name": "tin_lid", "mesh": 0, "translation": [5, 5, 5]}), 2)).unwrap();
        assert_eq!((m.len(), m[0].i.clone()), (1, vec![0, 1, 2]));
        assert_eq!(m[0].v[1], [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.5, 0.0]);
        assert!(glb(&a_glb(json!({"name": "tin_lid", "mesh": 0}), 3)).is_err());
        assert!(glb(&a_glb(json!({"name": "a hat", "mesh": 0}), 2)).is_err());
        assert!(glb(&a_glb(json!({"name": "tin_lid", "mesh": 0, "scale": [2, 1, 1]}), 2)).is_err());
        let whole = a_glb(json!({"name": "tin_lid", "mesh": 0}), 2);
        assert!(glb(&whole[..whole.len() - 20]).is_err() && glb(b"").is_err());
    }

    #[test]
    fn the_lid_moves_to_its_hinge() {
        let mut m = glb(&a_glb(json!({"name": "tin_lid", "mesh": 0}), 2)).unwrap();
        let f = frames(&json!({"frames": {"tin_seat": {"centre": [0, 2, 0]}, "tin_hinge": {"centre": [0, 2, -1]}}})).unwrap();
        lid_to_hinge(&mut m, &f).unwrap();
        assert_eq!(m[0].v[0][..3], [0.0, 0.0, 1.0]);
    }

    #[test]
    fn a_mirrored_frame_is_refused() {
        let page = |out: i32| json!({"frames": {"page": {"centre": [0, 0, 0], "right": [-1, 0, 0], "up": [0, 1, 0], "out": [0, 0, out], "width": 0.2, "height": 0.3}}});
        let f = frames(&page(-1)).unwrap();
        assert_eq!((f[0].f[0], f[0].f[8], f[0].f[13]), (-1.0, -1.0, 0.3));
        assert!(frames(&page(1)).is_err());
    }

    #[test]
    fn a_motion_needs_unit_turns() {
        assert_eq!(keys(&json!({"keys": {"a": [[1, 2, 3, 0, 0, 0, 1]]}})).unwrap()[0].k[0][2], 3.0);
        for bad in [json!([]), json!([[1, 2, 3, 0, 0, 0, 0]]), json!([[1, 2, 3]]), json!(4)] {
            assert!(keys(&json!({"keys": {"a": bad}})).is_err());
        }
    }

    #[test]
    fn half_averages_light_and_gloss() {
        let px = [[0, 100, 255, 0], [255, 100, 255, 100], [0, 100, 255, 0], [255, 100, 255, 100]].concat();
        let h = half(2, &px);
        assert_eq!(h[1..], [100, 255, 50]);
        assert!((185..=187).contains(&h[0]));
    }

    #[test]
    fn the_file_has_its_layout() {
        let m = glb(&a_glb(json!({"name": "tin_lid", "mesh": 0}), 2)).unwrap();
        let f = frames(&json!({"frames": {"tin_seat": {"centre": [0, 2, 0]}}})).unwrap();
        let k = keys(&json!({"keys": {"a": [[1, 2, 3, 0, 0, 0, 1]]}})).unwrap();
        let b = write(&m, &f, &k, 64, &vec![7; 64 * 64 * 4]).unwrap();
        assert_eq!(b.len(), 28 + (32 + 3 * 32 + 6) + (24 + 56) + (28 + 28) + 4 * (64 * 64 + 32 * 32 + 16 * 16));
        assert_eq!(&b[..8], b"JUPR\x01\0\0\0");
        assert!(name24("a name of twenty-four ch").is_err());
    }
}
