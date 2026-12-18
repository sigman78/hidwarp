//! Tray icon artwork, rendered to RGBA at any size (no image files, crisp at every DPI).
//!
//! * Local: a grey key cap with a 3×2 grid of keys.
//! * Forwarding, host ready: filled in the profile's colour (same as the device LED) with
//!   the profile number.
//! * Forwarding, host not ready yet: outline in the profile's colour.
//! * Device not connected: grey outline with a dim key grid.

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Look {
    Local,
    Offline,
    Forward { profile: u8, ready: bool },
}

pub type Rgb = (u8, u8, u8);

/// Profile colours, matching the device's status LED (blue, green, magenta).
pub fn profile_color(p: u8) -> Rgb {
    match p {
        0 => (0x1E, 0x6F, 0xE8),
        1 => (0x1F, 0xA6, 0x4A),
        _ => (0xC0, 0x2E, 0xC4),
    }
}

const GREY: Rgb = (0x80, 0x86, 0x8E);
const WHITE: Rgb = (0xFF, 0xFF, 0xFF);

/// 5×7 digits, one row per byte, bit 4 = left column.
const DIGITS: [[u8; 7]; 10] = [
    [0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E],
    [0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E],
    [0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F],
    [0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E],
    [0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02],
    [0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E],
    [0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E],
    [0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08],
    [0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E],
    [0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C],
];

pub struct Canvas {
    pub size: usize,
    /// RGBA, row-major, top row first, not premultiplied.
    pub px: Vec<u8>,
}

impl Canvas {
    fn new(size: usize) -> Canvas {
        Canvas { size, px: vec![0; size * size * 4] }
    }

    fn put(&mut self, x: usize, y: usize, c: Rgb, a: u8) {
        if x < self.size && y < self.size {
            let i = (y * self.size + x) * 4;
            self.px[i..i + 4].copy_from_slice(&[c.0, c.1, c.2, a]);
        }
    }

    #[cfg(test)]
    pub fn alpha(&self, x: usize, y: usize) -> u8 {
        self.px[(y * self.size + x) * 4 + 3]
    }

    #[cfg(test)]
    pub fn rgb(&self, x: usize, y: usize) -> Rgb {
        let i = (y * self.size + x) * 4;
        (self.px[i], self.px[i + 1], self.px[i + 2])
    }

    /// Rounded square covering the canvas; `border` = 0 fills it.
    fn rounded(&mut self, c: Rgb, border: usize) {
        let n = self.size as f32;
        let r = (n * 0.22).max(2.0);
        for y in 0..self.size {
            for x in 0..self.size {
                let d = rounded_dist(x as f32 + 0.5, y as f32 + 0.5, n, r);
                // d: distance inside the edge (negative = outside)
                let cover = (d + 0.5).clamp(0.0, 1.0);
                let a = if border == 0 {
                    cover
                } else {
                    let inner = (border as f32 - d + 0.5).clamp(0.0, 1.0);
                    cover * inner
                };
                if a > 0.0 {
                    self.put(x, y, c, (a * 255.0) as u8);
                }
            }
        }
    }

    fn rect(&mut self, x0: usize, y0: usize, w: usize, h: usize, c: Rgb) {
        for y in y0..y0 + h {
            for x in x0..x0 + w {
                self.put(x, y, c, 255);
            }
        }
    }

    fn digit(&mut self, d: u8, c: Rgb) {
        let s = (self.size / 8).max(1);
        let (w, h) = (5 * s, 7 * s);
        let x0 = (self.size - w) / 2;
        let y0 = (self.size - h) / 2;
        for (row, bits) in DIGITS[d as usize % 10].iter().enumerate() {
            for col in 0..5 {
                if bits & (0x10 >> col) != 0 {
                    self.rect(x0 + col * s, y0 + row * s, s, s, c);
                }
            }
        }
    }

    fn key_grid(&mut self, c: Rgb) {
        let n = self.size;
        let k = (n / 5).max(2); // key size
        let gap = (n / 16).max(1);
        let w = 3 * k + 2 * gap;
        let h = 2 * k + gap;
        let x0 = (n - w) / 2;
        let y0 = (n - h) / 2;
        for row in 0..2 {
            for col in 0..3 {
                self.rect(x0 + col * (k + gap), y0 + row * (k + gap), k, k, c);
            }
        }
    }
}

fn rounded_dist(x: f32, y: f32, n: f32, r: f32) -> f32 {
    // signed distance (positive inside) to a rounded square [0,n]² with corner radius r
    let cx = x.clamp(r, n - r);
    let cy = y.clamp(r, n - r);
    let (dx, dy) = (x - cx, y - cy);
    if dx == 0.0 && dy == 0.0 { x.min(y).min(n - x).min(n - y) } else { r - (dx * dx + dy * dy).sqrt() }
}

pub fn render(look: Look, size: usize) -> Canvas {
    let mut c = Canvas::new(size);
    let border = (size / 8).max(2);
    match look {
        Look::Local => {
            c.rounded(GREY, 0);
            c.key_grid(WHITE);
        }
        Look::Offline => {
            c.rounded(GREY, border);
            c.key_grid((0xB0, 0xB4, 0xBA));
        }
        Look::Forward { profile, ready: true } => {
            c.rounded(profile_color(profile), 0);
            c.digit(profile + 1, WHITE);
        }
        Look::Forward { profile, ready: false } => {
            let col = profile_color(profile);
            c.rounded(col, border);
            c.digit(profile + 1, col);
        }
    }
    c
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn filled_and_outlined() {
        for size in [16, 20, 24, 32] {
            let f = render(Look::Forward { profile: 1, ready: true }, size);
            assert_eq!(f.alpha(size / 2, 1), 255, "edge filled at {size}");
            assert_eq!(f.alpha(0, 0), 0, "rounded corner at {size}");
            let o = render(Look::Forward { profile: 1, ready: false }, size);
            assert_eq!(o.alpha(size / 2, 0), 255, "outline at {size}");
            assert_eq!(o.alpha(1, size / 2 + size / 4), 255, "outline side at {size}");
            assert_eq!(o.alpha(size / 2 - size / 3, size / 2), 0, "hollow inside at {size}");
        }
    }

    #[test]
    fn digit_is_drawn_in_white_on_colour() {
        let c = render(Look::Forward { profile: 0, ready: true }, 16);
        let whites =
            (0..16).flat_map(|y| (0..16).map(move |x| (x, y))).filter(|&(x, y)| c.rgb(x, y) == WHITE).count();
        // "1" in the 5x7 font has 10 pixels, scaled 2x2 at 16 px
        assert_eq!(whites, 10 * 4);
    }

    #[test]
    fn local_uses_grey_with_keys() {
        let c = render(Look::Local, 32);
        assert_eq!(c.rgb(2, 16), GREY);
        assert!((0..32).any(|x| c.rgb(x, 14) == WHITE));
    }
}
