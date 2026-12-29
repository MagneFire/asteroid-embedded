// Icons drawn from their outlines (build.rs's icons.rs) at the size the screen shows them, once:
// drawing a path every frame costs about a millisecond per icon here, a cached image almost
// nothing. The images are a byte of coverage per pixel, for Slint's colorize. The cache keeps
// the most recently used up to CACHE_BYTES; an image still shown stays alive until it is not.
use crate::packed::Packed;
use alloc::collections::BTreeMap;
use alloc::rc::Rc;
use core::cell::RefCell;
use i_slint_core::graphics::{
    ImageInner, IntRect, OwnedStorage, StaticTexture, StaticTextures, TexturePixelFormat,
};
use slint::Image;
use zeno::{Fill, Mask, Vector, Verb};

include!(concat!(env!("OUT_DIR"), "/icons.rs"));

pub struct Path {
    pub points: alloc::vec::Vec<Vector>,
    pub verbs: alloc::vec::Vec<Verb>,
    pub evenodd: bool,
}

/// The next number of the outline, and data after it.
fn number(data: &mut &[u8]) -> i32 {
    let mut value = 0;
    let mut shift = 0;
    while let Some((&byte, rest)) = data.split_first() {
        *data = rest;
        value |= ((byte & 0x7f) as i32) << shift;
        shift += 7;
        if byte < 0x80 {
            break;
        }
    }
    value >> 1 ^ -(value & 1)
}

/// The outline's paths, scaled to w x h pixels.
fn paths(mut data: &[u8], w: f32, h: f32) -> alloc::vec::Vec<Path> {
    let mut out: alloc::vec::Vec<Path> = alloc::vec::Vec::new();
    let unit = ICON_UNIT as f32;
    let (mut x, mut y) = (0, 0);
    while let Some((&op, rest)) = data.split_first() {
        data = rest;
        let (verb, count) = match op & 7 {
            ICON_MOVE => (Verb::MoveTo, 1),
            ICON_LINE => (Verb::LineTo, 1),
            ICON_QUAD => (Verb::QuadTo, 2),
            ICON_CUBIC => (Verb::CurveTo, 3),
            ICON_CLOSE => (Verb::Close, 0),
            rule @ (ICON_NONZERO | ICON_EVENODD) => {
                out.push(Path {
                    points: alloc::vec::Vec::new(),
                    verbs: alloc::vec::Vec::new(),
                    evenodd: rule == ICON_EVENODD,
                });
                continue;
            }
            _ => break,
        };
        let run = (op >> 3) as usize;
        if let Some(path) = out.last_mut() {
            path.verbs.extend(core::iter::repeat_n(verb, run));
            path.points.extend((0..run * count).map(|_| {
                x += number(&mut data);
                y += number(&mut data);
                Vector::new(x as f32 * w / unit, y as f32 * h / unit)
            }));
        }
    }
    out
}

/// How much of each of w x h pixels a path covers.
pub fn coverage(path: &Path, w: u32, h: u32) -> alloc::vec::Vec<u8> {
    let mut mask = alloc::vec![0u8; (w * h) as usize];
    Mask::new((&path.points[..], &path.verbs[..]))
        .size(w, h)
        .style(if path.evenodd {
            Fill::EvenOdd
        } else {
            Fill::NonZero
        })
        .render_into(&mut mask, None);
    mask
}

/// The paths filled on w x h pixels.
fn fill(paths: &[Path], w: u32, h: u32) -> Image {
    let mut paths = paths.iter();
    let Some(first) = paths.next() else {
        return Image::default();
    };
    let mut alpha = coverage(first, w, h);
    for path in paths {
        for (alpha, covered) in alpha.iter_mut().zip(coverage(path, w, h)) {
            *alpha = (*alpha).max(covered);
        }
    }
    image(alpha, w, h)
}

/// An image of w x h pixels of coverage.
pub fn image(alpha: alloc::vec::Vec<u8>, w: u32, h: u32) -> Image {
    let size = [w, h].into();
    Image::from(ImageInner::OwnedTextures(Rc::new(StaticTextures::<
        OwnedStorage,
    > {
        size,
        original_size: size,
        data: alpha,
        textures: alloc::vec![StaticTexture {
            rect: IntRect::from_size(size.cast()),
            format: TexturePixelFormat::AlphaMap,
            color: 0xffffffff,
            index: 0,
        }],
    })))
}

const CACHE_BYTES: u32 = 1 << 20;

/// What an image shows: the icon at an index in ICONS, or a piece of an arc from and to some
/// degrees.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum Key {
    Icon(usize),
    Arc(i32, i32, i32),
}

/// The icons' outlines, and the images by (key, width, height), each with when it was last used.
struct Cache {
    outlines: &'static [u8],
    images: BTreeMap<(Key, u32, u32), (Image, u32)>,
    bytes: u32,
    uses: u32,
    drawn: u32,
}

struct Shared(RefCell<Cache>);
// The UI runs on one thread.
unsafe impl Sync for Shared {}
static CACHE: Shared = Shared(RefCell::new(Cache {
    outlines: &[],
    images: BTreeMap::new(),
    bytes: 0,
    uses: 0,
    drawn: 0,
}));

/// Inflates the outlines, for icon to draw from.
pub fn init() {
    CACHE.0.borrow_mut().outlines = OUTLINES.inflate();
}

/// Whether there is an icon called name.
pub fn exists(name: &str) -> bool {
    ICONS.binary_search_by(|e| e.0.cmp(name)).is_ok()
}

/// The icon at w x h logical pixels, which are the screen's (the UI is not scaled), cached.
pub fn icon(name: &str, w: f32, h: f32) -> Image {
    let (w, h) = ((w.max(0.0) + 0.5) as u32, (h.max(0.0) + 0.5) as u32);
    let Ok(i) = ICONS.binary_search_by(|e| e.0.cmp(name)) else {
        return Image::default();
    };
    if w == 0 || h == 0 {
        return Image::default();
    }
    let (_, start, len) = ICONS[i];
    let outlines = CACHE.0.borrow().outlines;
    let data = &outlines[start as usize..(start + len) as usize];
    cached((Key::Icon(i), w, h), &|| {
        fill(&paths(data, w as f32, h as f32), w, h)
    })
}

/// How many images were drawn so far.
pub fn drawn() -> u32 {
    CACHE.0.borrow().drawn
}

/// The image of key, drawn if it is not in the cache.
pub fn cached(key: (Key, u32, u32), draw: &dyn Fn() -> Image) -> Image {
    let (_, w, h) = key;
    let mut cache = CACHE.0.borrow_mut();
    cache.uses += 1;
    let now = cache.uses;
    if let Some((img, used)) = cache.images.get_mut(&key) {
        *used = now;
        return img.clone();
    }
    while cache.bytes + w * h > CACHE_BYTES {
        let Some(old) = cache.images.iter().min_by_key(|e| e.1.1).map(|e| *e.0) else {
            break;
        };
        cache.images.remove(&old);
        cache.bytes -= old.1 * old.2;
    }
    let img = draw();
    cache.images.insert(key, (img.clone(), now));
    cache.bytes += w * h;
    cache.drawn = cache.drawn.wrapping_add(1);
    img
}

#[cfg(test)]
mod tests {
    #[test]
    fn outlines_inflate_to_what_was_packed() {
        assert!(super::OUTLINES.inflate() == include_bytes!(concat!(env!("OUT_DIR"), "/icons")));
    }
}
