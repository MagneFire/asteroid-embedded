// The Cortex-A build's arc of the Heart Rate app: asteroid-hrm's, radius 1/2.9 of the screen and
// 3.4 % wide. It is drawn at 40 % opacity and the renderer has no group opacity, so its pieces must
// not overlap: a run of it is a piece with a round start, segments and a piece with a round end,
// and each pixel on a cut between two of them is in one only, so that the cuts do not show.
// Activity's ring on the same circle is a single band.
use crate::icons::{Key, Path, cached, coverage, image};
use crate::watch::{ArcBox, ArcPiece};
use i_slint_core::builtin_functions::{cos, sin};
use slint::Image;
use zeno::{Vector, Verb};

/// The sides of a round end.
const SIDES: i32 = 16;

/// What is round at the start and at the end of a piece, and cut at a degree where it is not.
fn round_ends(piece: ArcPiece) -> (bool, bool) {
    (
        matches!(piece, ArcPiece::Start | ArcPiece::Band),
        matches!(piece, ArcPiece::End | ArcPiece::Band),
    )
}

fn at(degrees: i32, radius: f32) -> Vector {
    let degrees = degrees as f32;
    Vector::new(cos(degrees), sin(degrees)) * radius
}

/// The outline of a piece from the corner of the square the app is laid out in, for a hundredth
/// of the square's side of unit pixels. It goes on for a degree past a cut.
fn outline(piece: ArcPiece, from: i32, to: i32, unit: f32) -> alloc::vec::Vec<Vector> {
    let (radius, half) = (100.0 * unit / 2.9, 1.7 * unit);
    let centre = Vector::new(50.0 * unit, 50.0 * unit);
    // By the previous rate, pointing at the centre.
    if let ArcPiece::Arrow = piece {
        let middle = centre + at(from, radius);
        let base = middle - at(from, 9.5 * unit);
        let side = at(from + 90, 2.75 * unit);
        return alloc::vec![middle - at(from, 14.5 * unit), base + side, base - side];
    }
    let half_disc = |degrees: i32, first: i32| {
        (0..=SIDES).map(move |side| {
            let turn = first as f32 + (side * 180) as f32 / SIDES as f32;
            centre + at(degrees, radius) + Vector::new(cos(turn), sin(turn)) * half
        })
    };
    let (round_start, round_end) = round_ends(piece);
    let (first, last) = (from - !round_start as i32, to + !round_end as i32);
    let mut points: alloc::vec::Vec<Vector> = (first..=last)
        .map(|degrees| centre + at(degrees, radius + half))
        .collect();
    if round_end {
        points.extend(half_disc(to, to));
    }
    points.extend(
        (first..=last)
            .rev()
            .map(|degrees| centre + at(degrees, radius - half)),
    );
    if round_start {
        points.extend(half_disc(from, from + 180));
    }
    points
}

/// The whole pixels around an outline: its corner, width and height.
fn bounds(outline: &[Vector]) -> (Vector, f32, f32) {
    let (mut low, mut high) = (outline[0], outline[0]);
    for point in outline {
        low = Vector::new(low.x.min(point.x), low.y.min(point.y));
        high = Vector::new(high.x.max(point.x), high.y.max(point.y));
    }
    let low = Vector::new(libm::floorf(low.x), libm::floorf(low.y));
    (
        low,
        libm::ceilf(high.x) - low.x,
        libm::ceilf(high.y) - low.y,
    )
}

/// Where a piece is in the square.
pub fn bounding_box(piece: ArcPiece, from: i32, to: i32, unit: f32) -> ArcBox {
    let (corner, width, height) = bounds(&outline(piece, from, to, unit));
    ArcBox {
        x: corner.x,
        y: corner.y,
        width,
        height,
    }
}

/// The coverage of a piece in its box, and the box's corner, width and height.
fn mask(piece: ArcPiece, from: i32, to: i32, unit: f32) -> (alloc::vec::Vec<u8>, Vector, u32, u32) {
    let outline = outline(piece, from, to, unit);
    let (corner, width, height) = bounds(&outline);
    let (width, height) = (width as u32, height as u32);
    let mut verbs = alloc::vec![Verb::LineTo; outline.len()];
    verbs[0] = Verb::MoveTo;
    verbs.push(Verb::Close);
    let path = Path {
        points: outline.iter().map(|point| *point - corner).collect(),
        verbs,
        evenodd: false,
    };
    let mut alpha = coverage(&path, width, height);
    if let ArcPiece::Arrow = piece {
        return (alpha, corner, width, height);
    }
    let (round_start, round_end) = round_ends(piece);
    let (start, end) = (at(from, 1.0), at(to, 1.0));
    for (i, coverage) in (0u32..).zip(alpha.iter_mut()) {
        let x = corner.x + (i % width) as f32 + 0.5 - 50.0 * unit;
        let y = corner.y + (i / width) as f32 + 0.5 - 50.0 * unit;
        let past = |cut: Vector| cut.x * y - cut.y * x >= 0.0;
        if (!round_start && !past(start)) || (!round_end && past(end)) {
            *coverage = 0;
        }
    }
    (alpha, corner, width, height)
}

/// The piece's image, which fills its box, cached.
pub fn draw(piece: ArcPiece, from: i32, to: i32, unit: f32) -> Image {
    let place = bounding_box(piece, from, to, unit);
    let key = Key::Arc(piece as i32, from, to);
    cached((key, place.width as u32, place.height as u32), &|| {
        let (alpha, _, width, height) = mask(piece, from, to, unit);
        image(alpha, width, height)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pieces_make_up_the_band() {
        for (unit, from, to) in [(4.0, 115, 425), (2.9, 121, 302), (4.02, 118, 137)] {
            let side = (100.0 * unit) as usize;
            let draw = |pieces: &[(ArcPiece, i32, i32)]| {
                let mut sum = alloc::vec![0u32; side * side];
                for &(piece, from, to) in pieces {
                    let (alpha, corner, width, _) = mask(piece, from, to, unit);
                    for (i, coverage) in alpha.iter().enumerate() {
                        let (x, y) = (i % width as usize, i / width as usize);
                        sum[(y + corner.y as usize) * side + x + corner.x as usize] +=
                            *coverage as u32;
                    }
                }
                sum
            };
            let (head, tail) = (from - (from - 115) % 10 + 10, to - (to - 116) % 10 - 1);
            let mut pieces = alloc::vec![(ArcPiece::Start, from, head), (ArcPiece::End, tail, to)];
            pieces.extend(
                (head..tail)
                    .step_by(10)
                    .map(|degrees| (ArcPiece::Segment, degrees, degrees + 10)),
            );
            let (whole, parts) = (draw(&[(ArcPiece::Band, from, to)]), draw(&pieces));
            assert!(
                whole
                    .iter()
                    .zip(&parts)
                    .all(|(whole, sum)| whole.abs_diff(*sum) <= 1)
            );
        }
    }
}
