// The Cortex-M build's Heart Rate arc and the arrow by the previous rate, and the ring of the Steps
// page and the Activity app on the same circle, painted under the screen's items as each line is
// drawn. As images, a piece per degree with its round ends, they take more flash and heap than the
// watch has.
use core::cell::UnsafeCell;
use slint::platform::software_renderer::{PremultipliedRgbaColor, Rgb565Pixel, TargetPixel};

/// asteroid-hrm's green, at 40 %.
const COLOR: (u32, u32, u32) = (0x38, 0xff, 0x12);
const OPACITY: f32 = 0.4;
/// Activity's ring: the filled run in its accent over the whole of it in white at 25 %.
const STEPS_COLOR: (u32, u32, u32) = (0xff, 0xc9, 0x4a);
const TRACK_OPACITY: f32 = 0.25;
const TRACK: (i32, i32) = (115, 425);

/// What heart.slint shows, in whole degrees clockwise from 3 o'clock: the arc from start to
/// first_end and, where end is past gap_end, from gap_end to end, each with round ends, and the
/// arrow at arrow, 0 for none. With steps, the ring of today's steps instead. All of it is dx px to
/// the right, for a page that is swiped.
#[derive(Clone, Copy, Default, PartialEq)]
pub struct Arc {
    pub start: i32,
    pub first_end: i32,
    pub gap_end: i32,
    pub end: i32,
    pub arrow: i32,
    pub steps: bool,
    pub dx: f32,
}

/// A run of the arc: the directions of its ends, and whether it is over half a turn.
#[derive(Clone, Copy, Default)]
struct Run {
    from: (f32, f32),
    to: (f32, f32),
    wide: bool,
}

impl Run {
    fn new(from: i32, to: i32) -> Self {
        Run {
            from: dir(from * 10),
            to: dir(to * 10),
            wide: to - from > 180,
        }
    }

    /// How much of the pixel at (px, py) from the centre the run covers, round ends included, of
    /// the part band that the circle of radius r covers.
    fn cover(&self, px: f32, py: f32, r: f32, band: f32, round: f32) -> f32 {
        // How far past each end's radius, towards the other end.
        let (a, b) = (
            self.from.0 * py - self.from.1 * px,
            self.to.1 * px - self.to.0 * py,
        );
        let within = if self.wide { a.max(b) } else { a.min(b) };
        let mut cover = band.min((within + 0.5).clamp(0.0, 1.0));
        for end in [self.from, self.to] {
            let (ex, ey) = (px - r * end.0, py - r * end.1);
            let d2 = ex * ex + ey * ey;
            if d2 < round * round {
                cover = cover.max((round - sqrt(d2)).min(1.0));
            }
        }
        cover
    }

    /// Whether the run covers all of the band or none of it between the pixels at left and right
    /// of line y, None if neither or if one of its round ends is near.
    fn flat(&self, left: f32, right: f32, y: f32, radius: f32, round: f32) -> Option<bool> {
        // A little more than half a pixel and than the ends' radius, for the rounding.
        const HALF: f32 = 0.51;
        let round = round + 0.01;
        for end in [self.from, self.to] {
            let (end_x, end_y) = (radius * end.0, radius * end.1);
            if (y - end_y).abs() < round && right > end_x - round && left < end_x + round {
                return None;
            }
        }
        // Both sides change evenly along the line, so what holds at left and right holds between
        // them.
        let past_from = |x: f32| self.from.0 * y - self.from.1 * x;
        let past_to = |x: f32| self.to.1 * x - self.to.0 * y;
        let from = (past_from(left), past_from(right));
        let to = (past_to(left), past_to(right));
        let (in_from, in_to) = (from.0.min(from.1) >= HALF, to.0.min(to.1) >= HALF);
        let (out_from, out_to) = (from.0.max(from.1) <= -HALF, to.0.max(to.1) <= -HALF);
        let (all, none) = if self.wide {
            (in_from || in_to, out_from && out_to)
        } else {
            (in_from && in_to, out_from || out_to)
        };
        (all || none).then_some(all)
    }
}

#[derive(Clone, Copy, Default)]
struct State {
    on: bool,
    arc: Arc,
    cx: f32,
    cy: f32,
    r: f32,
    half: f32,
    unit: f32,
    runs: [Run; 2],
    count: usize,
    arrow: Option<[(f32, f32); 3]>,
    /// The Steps ring's whole circle, for steps.
    track: Option<Run>,
}

struct Shared(UnsafeCell<Option<State>>);
// The UI runs on one thread.
unsafe impl Sync for Shared {}
static STATE: Shared = Shared(UnsafeCell::new(None));

fn state() -> &'static mut Option<State> {
    unsafe { &mut *STATE.0.get() }
}

/// The screen direction of an angle in tenths of a degree clockwise from 3 o'clock.
pub fn dir(tenths: i32) -> (f32, f32) {
    let a = tenths.rem_euclid(3600) as f32 * (core::f32::consts::PI / 1800.0);
    let (s, c) = libm::sincosf(a);
    (c, s)
}

#[cfg(all(target_arch = "arm", target_abi = "eabihf"))]
pub fn sqrt(x: f32) -> f32 {
    // Through a core register: Rust takes the M4F's single-precision unit for less than the
    // `vfp2` that the `sreg` class asks for.
    let mut bits = x.to_bits();
    unsafe {
        core::arch::asm!("vmov s14, {0}", "vsqrt.f32 s14, s14", "vmov {0}, s14", inout(reg) bits, out("s14") _,
            options(pure, nomem, nostack))
    };
    f32::from_bits(bits)
}

#[cfg(not(all(target_arch = "arm", target_abi = "eabihf")))]
pub fn sqrt(x: f32) -> f32 {
    libm::sqrtf(x)
}

/// The first whole number after x, from 0 on.
fn after(x: f32) -> usize {
    let whole = x.max(0.0) as usize;
    whole + (whole as f32 <= x) as usize
}

type Box = (f32, f32, f32, f32);

fn grow(b: &mut Box, p: (f32, f32)) {
    *b = (b.0.min(p.0), b.1.min(p.1), b.2.max(p.0), b.3.max(p.1));
}

const NONE: Box = (f32::MAX, f32::MAX, f32::MIN, f32::MIN);

impl State {
    fn runs(arc: &Arc) -> ([(i32, i32); 2], usize) {
        let mut runs = [(0, 0); 2];
        let mut n = 0;
        for (from, to) in [(arc.start, arc.first_end), (arc.gap_end, arc.end)] {
            if to > from {
                runs[n] = (from, to);
                n += 1;
            }
        }
        (runs, n)
    }

    fn at(&self, deg: i32, r: f32) -> (f32, f32) {
        let d = dir(deg * 10);
        (self.cx + r * d.0, self.cy + r * d.1)
    }

    /// The arrow's corners: 20 px long and 22 wide on a 400 px screen, its tip 58 px inside the arc.
    fn arrow(&self, deg: i32) -> [(f32, f32); 3] {
        let d = dir(deg * 10);
        let base = self.at(deg, self.r - 9.5 * self.unit);
        let w = 2.75 * self.unit;
        [
            self.at(deg, self.r - 14.5 * self.unit),
            (base.0 - w * d.1, base.1 + w * d.0),
            (base.0 + w * d.1, base.1 - w * d.0),
        ]
    }

    /// A box around the band from lo to hi degrees with its round ends: around its ends, or
    /// around all of the arc if it goes round a quarter's end.
    fn band_box(&self, lo: i32, hi: i32) -> Box {
        let pad = self.half + 2.0;
        if lo.div_euclid(90) != hi.div_euclid(90) {
            let r = self.r + pad;
            return (self.cx - r, self.cy - r, self.cx + r, self.cy + r);
        }
        let (a, b) = (self.at(lo, self.r), self.at(hi, self.r));
        (
            a.0.min(b.0) - pad,
            a.1.min(b.1) - pad,
            a.0.max(b.0) + pad,
            a.1.max(b.1) + pad,
        )
    }

    fn set(&mut self, arc: Arc) {
        self.arc = arc;
        let (runs, n) = Self::runs(&arc);
        self.count = n;
        for (dst, &(a, b)) in self.runs.iter_mut().zip(&runs[..n]) {
            *dst = Run::new(a, b);
        }
        self.arrow = (arc.arrow != 0).then(|| self.arrow(arc.arrow));
        self.track = arc.steps.then(|| Run::new(TRACK.0, TRACK.1));
    }
}

fn covers(arc: &Arc, deg: i32) -> bool {
    let (runs, n) = State::runs(arc);
    runs[..n].iter().any(|r| deg >= r.0 && deg < r.1)
}

fn mark(b: Box, dirty: &mut impl FnMut(u32, u32, u32, u32)) {
    let (x0, y0) = (b.0.max(0.0) as u32, b.1.max(0.0) as u32);
    let (x1, y1) = (b.2.max(0.0) as u32 + 1, b.3.max(0.0) as u32 + 1);
    dirty(x0, y0, x1 - x0, y1 - y0);
}

fn triangle_box(t: &[(f32, f32); 3]) -> Box {
    let mut b = NONE;
    t.iter().for_each(|&p| grow(&mut b, p));
    (b.0 - 1.0, b.1 - 1.0, b.2 + 1.0, b.3 + 1.0)
}

/// Shows arc on a width x height screen from the next draw, telling dirty the boxes that change.
pub fn set(arc: Arc, width: u32, height: u32, mut dirty: impl FnMut(u32, u32, u32, u32)) {
    let side = width.min(height);
    let unit = side as f32 / 100.0;
    let old = *state();
    // In the middle of the square the app is laid out in (apps.slint).
    let mut new = State {
        on: old.is_some_and(|s| s.on),
        cx: (width - side) as f32 / 2.0 + 50.0 * unit + arc.dx,
        cy: (height - side) as f32 / 2.0 + 50.0 * unit,
        r: 100.0 * unit / 2.9,
        half: 1.7 * unit,
        unit,
        ..Default::default()
    };
    new.set(arc);
    *state() = Some(new);
    let was = old.map(|s| s.arc).unwrap_or_default();
    if !new.on || was == arc {
        return;
    }
    if was.steps != arc.steps || was.dx != arc.dx {
        for state in old.iter().chain([&new]) {
            mark(state.band_box(0, 360), &mut dirty);
        }
        for deg in [was.arrow, arc.arrow] {
            if deg != 0 {
                mark(triangle_box(&new.arrow(deg)), &mut dirty);
            }
        }
        return;
    }
    // The degrees one of the two covers and the other does not, in runs between their ends.
    let mut ends = [
        was.start,
        was.first_end,
        was.gap_end,
        was.end,
        arc.start,
        arc.first_end,
        arc.gap_end,
        arc.end,
    ];
    ends.sort_unstable();
    for pair in ends.windows(2) {
        if pair[1] > pair[0] && covers(&was, pair[0]) != covers(&arc, pair[0]) {
            mark(new.band_box(pair[0], pair[1]), &mut dirty);
        }
    }
    if was.arrow != arc.arrow {
        for deg in [was.arrow, arc.arrow] {
            if deg != 0 {
                mark(triangle_box(&new.arrow(deg)), &mut dirty);
            }
        }
    }
}

/// Paints the arc or not, as an app with one is on screen or not; the box to draw again if that
/// changed.
pub fn show(on: bool) -> Option<(u32, u32, u32, u32)> {
    let s = state().as_mut()?;
    if s.on == on {
        return None;
    }
    s.on = on;
    let mut b = s.band_box(0, 360);
    if let Some(t) = &s.arrow {
        let t = triangle_box(t);
        b = (b.0.min(t.0), b.1.min(t.1), b.2.max(t.2), b.3.max(t.3));
    }
    let mut out = None;
    mark(b, &mut |x, y, w, h| out = Some((x, y, w, h)));
    out
}

/// color at opacity, 0 to 1.
fn premultiplied(color: (u32, u32, u32), opacity: f32) -> PremultipliedRgbaColor {
    let alpha = (opacity * 255.0 + 0.5) as u32;
    PremultipliedRgbaColor {
        red: (color.0 * alpha / 255) as u8,
        green: (color.1 * alpha / 255) as u8,
        blue: (color.2 * alpha / 255) as u8,
        alpha: alpha as u8,
    }
}

/// Blends color over px at opacity, 0 to 1.
pub fn blend(px: &mut Rgb565Pixel, color: (u32, u32, u32), opacity: f32) {
    px.blend(premultiplied(color, opacity));
}

/// A line through the band on one side of the centre.
struct Band<'a> {
    state: &'a State,
    /// The line from the centre.
    y: f32,
    /// The pixels the band covers whole.
    whole: (usize, usize),
    /// The pixel buf starts at.
    start: usize,
    color: (u32, u32, u32),
    opacity: f32,
}

impl Band<'_> {
    /// The middle of pixel x from the centre.
    fn across(&self, x: usize) -> f32 {
        x as f32 + 0.5 - self.state.cx
    }

    /// Paints the pixels from..to: those where the track and the runs cover all of the band or
    /// nothing in one go, halving the range until they do.
    #[cfg_attr(optimize_attribute, optimize(speed))]
    fn paint(&self, from: usize, to: usize, buf: &mut [Rgb565Pixel]) {
        if from >= to {
            return;
        }
        let state = self.state;
        let round = state.half + 0.5;
        let (left, right) = (self.across(from), self.across(to - 1));
        let flat = |run: &Run| run.flat(left, right, self.y, state.r, round);
        let track = state.track.as_ref().map_or(Some(false), flat);
        let run = state.runs[..state.count]
            .iter()
            .try_fold(false, |any, run| Some(any | flat(run)?));
        let (Some(track), Some(run)) = (track, run) else {
            if to - from > 4 {
                let middle = (from + to) / 2;
                self.paint(from, middle, buf);
                self.paint(middle, to, buf);
            } else {
                for x in from..to {
                    self.paint_pixel(x, None, buf);
                }
            }
            return;
        };
        if !track && !run {
            return;
        }
        let whole = (self.whole.0.clamp(from, to), self.whole.1.clamp(from, to));
        for x in (from..whole.0).chain(whole.1.max(whole.0)..to) {
            self.paint_pixel(x, Some((track, run)), buf);
        }
        if whole.0 < whole.1 {
            let pixels = &mut buf[whole.0 - self.start..whole.1 - self.start];
            if track {
                let color = premultiplied((255, 255, 255), TRACK_OPACITY);
                Rgb565Pixel::blend_slice(pixels, color);
            }
            if run {
                Rgb565Pixel::blend_slice(pixels, premultiplied(self.color, self.opacity));
            }
        }
    }

    /// Paints a pixel. flat is whether the track and the runs cover all of the band there or
    /// nothing, where that is known.
    #[cfg_attr(optimize_attribute, optimize(speed))]
    #[inline(never)]
    fn paint_pixel(&self, x: usize, flat: Option<(bool, bool)>, buf: &mut [Rgb565Pixel]) {
        let state = self.state;
        let (across, y, round) = (self.across(x), self.y, state.half + 0.5);
        let band = (round - (sqrt(across * across + y * y) - state.r).abs()).clamp(0.0, 1.0);
        if band <= 0.0 {
            return;
        }
        let (track, run) = match flat {
            Some((track, run)) => (if track { band } else { 0.0 }, if run { band } else { 0.0 }),
            None => {
                let cover = |run: &Run| run.cover(across, y, state.r, band, round);
                (
                    state.track.as_ref().map_or(0.0, cover),
                    state.runs[..state.count]
                        .iter()
                        .map(cover)
                        .fold(0.0, f32::max),
                )
            }
        };
        let pix = &mut buf[x - self.start];
        if track > 0.0 {
            blend(pix, (255, 255, 255), track * TRACK_OPACITY);
        }
        if run > 0.0 {
            blend(pix, self.color, run * self.opacity);
        }
    }
}

/// Paints the arc's part of a line over buf, the pixels from x = start on.
pub fn paint(line: usize, start: usize, buf: &mut [Rgb565Pixel]) {
    let Some(s) = state().as_ref().filter(|s| s.on) else {
        return;
    };
    let py = line as f32 + 0.5 - s.cy;
    let end = start + buf.len();
    let clip = |from: f32, to: f32| {
        (
            (from.max(0.0) as usize).max(start),
            (to.max(0.0) as usize + 1).min(end),
        )
    };
    if let Some(t) = &s.arrow {
        let b = triangle_box(t);
        let y = line as f32 + 0.5;
        if y > b.1 && y < b.3 {
            let (from, to) = clip(b.0, b.2);
            for x in from..to {
                let p = (x as f32 + 0.5, y);
                let mut inside = f32::MAX;
                for i in 0..3 {
                    let (a, b, c) = (t[i], t[(i + 1) % 3], t[(i + 2) % 3]);
                    let (ex, ey) = (b.0 - a.0, b.1 - a.1);
                    let side = |q: (f32, f32)| (q.0 - a.0) * ey - (q.1 - a.1) * ex;
                    inside = inside.min(side(p) * side(c).signum() / sqrt(ex * ex + ey * ey));
                }
                let cover = (inside + 0.5).clamp(0.0, 1.0);
                if cover > 0.0 {
                    blend(&mut buf[x - start], COLOR, cover * OPACITY);
                }
            }
        }
    }
    let outer = s.r + s.half + 1.0;
    if (s.count == 0 && !s.arc.steps) || py.abs() >= outer {
        return;
    }
    let (color, opacity) = if s.arc.steps {
        (STEPS_COLOR, 1.0)
    } else {
        (COLOR, OPACITY)
    };
    let reach = sqrt(outer * outer - py * py);
    let inner = s.r - s.half - 1.0;
    let hole = if py.abs() < inner {
        sqrt(inner * inner - py * py)
    } else {
        0.0
    };
    let (left, right) = (
        clip(s.cx - reach, s.cx - hole),
        clip(s.cx + hole, s.cx + reach),
    );
    // Where the band covers whole pixels, a little less for the rounding.
    let across = |radius: f32| sqrt((radius * radius - py * py).max(0.0));
    let (near, far) = (across(s.r - s.half + 0.51), across(s.r + s.half - 0.51));
    let first = |across: f32| after(across + s.cx - 0.5);
    let whole = [(first(-far), first(-near)), (first(near), first(far))];
    for ((from, to), whole) in [left, (right.0.max(left.1), right.1)]
        .into_iter()
        .zip(whole)
    {
        let band = Band {
            state: s,
            y: py,
            whole,
            start,
            color,
            opacity,
        };
        band.paint(from, to, buf);
    }
}
