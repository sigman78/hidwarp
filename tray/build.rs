// Writes a Win32 resource file (application manifest + exe icon) and links it into the
// binary. The .res format is written by hand so the build needs no rc.exe / mt.exe (they are
// only on PATH inside a Visual Studio developer shell); link.exe converts it with cvtres,
// which ships next to link.exe. The icon art comes from src/icon.rs.

#[allow(dead_code)]
#[path = "src/icon.rs"]
mod icon;

use std::path::PathBuf;

const RT_ICON: u16 = 3;
const RT_GROUP_ICON: u16 = 14;
const RT_MANIFEST: u16 = 24;

fn pad4(v: &mut Vec<u8>) {
    while !v.len().is_multiple_of(4) {
        v.push(0);
    }
}

/// One RESOURCEHEADER + data, with numeric type and name.
fn res_entry(out: &mut Vec<u8>, ty: u16, id: u16, lang: u16, data: &[u8]) {
    let mut h = Vec::new();
    h.extend_from_slice(&(data.len() as u32).to_le_bytes()); // DataSize
    h.extend_from_slice(&32u32.to_le_bytes()); // HeaderSize
    h.extend_from_slice(&[0xFF, 0xFF]);
    h.extend_from_slice(&ty.to_le_bytes());
    h.extend_from_slice(&[0xFF, 0xFF]);
    h.extend_from_slice(&id.to_le_bytes());
    h.extend_from_slice(&0u32.to_le_bytes()); // DataVersion
    h.extend_from_slice(&0x1030u16.to_le_bytes()); // MemoryFlags: MOVEABLE|PURE|DISCARDABLE
    h.extend_from_slice(&lang.to_le_bytes());
    h.extend_from_slice(&0u32.to_le_bytes()); // Version
    h.extend_from_slice(&0u32.to_le_bytes()); // Characteristics
    out.extend_from_slice(&h);
    out.extend_from_slice(data);
    pad4(out);
}

/// A 32-bit BMP-format icon image (header + bottom-up BGRA + AND mask).
fn icon_image(size: usize) -> Vec<u8> {
    let c = icon::render(icon::Look::Forward { profile: 0, ready: true }, size);
    let mut v = Vec::new();
    v.extend_from_slice(&40u32.to_le_bytes());
    v.extend_from_slice(&(size as i32).to_le_bytes());
    v.extend_from_slice(&((size * 2) as i32).to_le_bytes()); // XOR + AND
    v.extend_from_slice(&1u16.to_le_bytes());
    v.extend_from_slice(&32u16.to_le_bytes());
    v.extend_from_slice(&[0u8; 24]); // compression .. clrImportant
    for y in (0..size).rev() {
        for x in 0..size {
            let i = (y * size + x) * 4;
            v.extend_from_slice(&[c.px[i + 2], c.px[i + 1], c.px[i], c.px[i + 3]]);
        }
    }
    let row = size.div_ceil(32) * 4;
    v.extend(std::iter::repeat_n(0u8, row * size)); // AND mask: alpha decides
    v
}

fn main() {
    println!("cargo:rerun-if-changed=hidwarp-tray.manifest");
    println!("cargo:rerun-if-changed=src/icon.rs");
    let target = std::env::var("TARGET").unwrap_or_default();
    if !target.contains("windows-msvc") {
        return;
    }
    let dir = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap());
    let manifest = std::fs::read(dir.join("hidwarp-tray.manifest")).unwrap();

    let mut res = Vec::new();
    res_entry(&mut res, 0, 0, 0, &[]); // the empty leading entry every .res starts with
    res_entry(&mut res, RT_MANIFEST, 1, 0x0409, &manifest);

    let sizes = [16usize, 20, 24, 32, 48, 64];
    let mut group = Vec::new();
    group.extend_from_slice(&[0, 0, 1, 0]);
    group.extend_from_slice(&(sizes.len() as u16).to_le_bytes());
    for (i, &s) in sizes.iter().enumerate() {
        let img = icon_image(s);
        let id = (i + 1) as u16;
        res_entry(&mut res, RT_ICON, id, 0x0409, &img);
        group.extend_from_slice(&[s as u8, s as u8, 0, 0]);
        group.extend_from_slice(&1u16.to_le_bytes());
        group.extend_from_slice(&32u16.to_le_bytes());
        group.extend_from_slice(&(img.len() as u32).to_le_bytes());
        group.extend_from_slice(&id.to_le_bytes());
    }
    res_entry(&mut res, RT_GROUP_ICON, 1, 0x0409, &group);

    let out = PathBuf::from(std::env::var("OUT_DIR").unwrap()).join("hidwarp-tray.res");
    std::fs::write(&out, res).unwrap();
    println!("cargo:rustc-link-arg-bins={}", out.display());
}
