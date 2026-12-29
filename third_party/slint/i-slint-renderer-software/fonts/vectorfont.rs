// Copyright © SixtyFPS GmbH <info@slint.dev>
// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Slint-Royalty-free-2.0 OR LicenseRef-Slint-Software-3.0

// cspell:ignore COLR CBDT sbix

use core::num::NonZeroU16;

use alloc::vec::Vec;
#[allow(unused_imports)]
use num_traits::Float as _;
use skrifa::MetadataProvider;

use crate::fixed::Fixed;
use crate::{PhysicalLength, TextLength};
use i_slint_common::sharedfontique::fontique;
use i_slint_core::graphics::{Rgba8Pixel, SharedPixelBuffer};
use i_slint_core::lengths::PhysicalPx;
use i_slint_core::textlayout::{Glyph, TextShaper};

use super::{RenderableVectorGlyph, VectorGlyphPixels};

// A length in font design space.
struct FontUnit;
type FontLength = euclid::Length<i32, FontUnit>;
type FontScaleFactor = euclid::Scale<f32, FontUnit, PhysicalPx>;

/// Number of horizontal sub-pixel positions a glyph can be placed at. The
/// shaper produces sub-pixel accurate pen positions, but glyph bitmaps live on
/// the integer pixel grid; rendering each glyph at the nearest 1/N pixel bin
/// (instead of snapping the pen to a whole pixel) keeps inter-glyph spacing
/// even. 4 bins (quarter-pixel) is enough to remove the visible unevenness at
/// UI text sizes while keeping the glyph cache small.
pub(crate) const SUBPIXEL_BIN_COUNT: i32 = 4;

/// Steps per physical pixel that a glyph stroke width is quantized to.
/// Quantizing keeps an animated `stroke-width` from filling the glyph cache with
/// one entry per frame.
const STROKE_WIDTH_STEPS_PER_PIXEL: f32 = 8.;

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub struct StrokeWidth(NonZeroU16);

impl StrokeWidth {
    /// Rounds `physical_width` to the nearest step. Zero, negative, and `NaN` widths become
    /// the smallest step.
    pub fn from_physical(physical_width: f32) -> Self {
        let steps = (physical_width * STROKE_WIDTH_STEPS_PER_PIXEL).round() as u16;
        Self(NonZeroU16::new(steps).unwrap_or(NonZeroU16::MIN))
    }

    fn to_physical(self) -> f32 {
        self.0.get() as f32 / STROKE_WIDTH_STEPS_PER_PIXEL
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
struct GlyphCacheKey {
    /// Font blob id.
    font_blob_id: u64,
    /// Font index within the blob.
    font_index: u32,
    /// Rendered pixel size.
    pixel_size: PhysicalLength,
    /// Glyph id.
    glyph_id: core::num::NonZeroU16,
    /// Hash of the normalized variation coordinates.
    coords_hash: u64,
    /// Horizontal sub-pixel bin.
    subpixel_bin: u8,
    /// Faux-italic skew angle in degrees, bit-cast for `Eq`/`Hash`; `None` when the font has
    /// (or doesn't need) a real italic/oblique face.
    skew_bits: Option<u32>,
    /// Outline stroke width; `None` for a filled glyph.
    stroke_width: Option<StrokeWidth>,
    /// Whether a color glyph was asked for, where the font has one, and for a font with color
    /// layers the text's color, which layers drawn in the text's color use (`[0; 3]` otherwise).
    color: Option<[u8; 3]>,
}

/// Least recently used glyph cache bounded by the alpha map bytes it holds.
struct GlyphCache {
    map: hashbrown::HashMap<GlyphCacheKey, (RenderableVectorGlyph, u64)>,
    weight: usize,
    limit: usize,
    tick: u64,
    /// How many glyphs were rendered because they were not in the cache.
    rendered: u32,
}

impl GlyphCache {
    fn new(limit: usize) -> Self {
        Self { map: Default::default(), weight: 0, limit, tick: 0, rendered: 0 }
    }

    fn get(&mut self, key: &GlyphCacheKey) -> Option<&RenderableVectorGlyph> {
        self.tick += 1;
        let tick = self.tick;
        self.map.get_mut(key).map(|entry| {
            entry.1 = tick;
            &entry.0
        })
    }

    fn put(&mut self, key: GlyphCacheKey, glyph: RenderableVectorGlyph) {
        let weight = glyph.byte_size();
        if weight > self.limit {
            return;
        }
        // Drop the older half at once: finding the oldest entry is a scan of the whole map, too
        // slow to repeat for every glyph rendered while text animates through sizes.
        while self.weight + weight > self.limit && !self.map.is_empty() {
            let mut ticks: Vec<u64> = self.map.values().map(|entry| entry.1).collect();
            let middle = ticks.len() / 2;
            let cutoff = *ticks.select_nth_unstable(middle).1;
            let total = &mut self.weight;
            self.map.retain(|_, entry| {
                let keep = entry.1 > cutoff;
                if !keep {
                    *total -= entry.0.byte_size();
                }
                keep
            });
        }
        self.tick += 1;
        if self.map.insert(key, (glyph, self.tick)).is_none() {
            self.weight += weight;
        }
    }
}

i_slint_core::thread_local!(static GLYPH_CACHE: core::cell::RefCell<GlyphCache>  =
    core::cell::RefCell::new(GlyphCache::new(1024 * 1024))
);

/// How many glyphs were rendered so far. As long as it stays the same, the pixels of a glyph at an
/// address are the same too.
pub fn rendered_glyphs() -> u32 {
    GLYPH_CACHE.with(|cache| cache.borrow().rendered)
}

pub struct VectorFont {
    font_index: u32,
    font_blob: fontique::Blob<u8>,
    swash_key: swash::CacheKey,
    swash_offset: u32,
    ascender: TextLength,
    descender: TextLength,
    height: TextLength,
    pixel_size: PhysicalLength,
    x_height: TextLength,
    cap_height: TextLength,
    /// Normalized variation coordinates (F2Dot14, fvar axis order) for variable font rendering.
    normalized_coords: Vec<i16>,
    /// Hash of normalized_coords for use in the glyph cache key.
    coords_hash: u64,
    /// Faux-italic/faux-bold hints from fontique, applied at render time via
    /// [`with_synthesis`](Self::with_synthesis). Left at the default (no-op) for instances used
    /// only for shaping and metrics, where synthesis is irrelevant.
    synthesis: fontique::Synthesis,
}

/// FNV-1a. It has to be the same for every call: a randomly seeded hasher gives each
/// `VectorFont` its own key space and the glyph cache never hits.
fn hash_coords(coords: &[i16]) -> u64 {
    coords.iter().fold(0xcbf2_9ce4_8422_2325, |hash, &coord| {
        (hash ^ coord as u16 as u64).wrapping_mul(0x0100_0000_01b3)
    })
}

impl VectorFont {
    fn swash_font_ref(&self) -> swash::FontRef<'_> {
        swash::FontRef {
            data: self.font_blob.data(),
            offset: self.swash_offset,
            key: self.swash_key,
        }
    }

    pub fn new(
        font: fontique::QueryFont,
        swash_key: swash::CacheKey,
        swash_offset: u32,
        pixel_size: PhysicalLength,
    ) -> Self {
        Self::new_from_blob_and_index(font.blob, font.index, swash_key, swash_offset, pixel_size)
    }

    pub fn new_from_blob_and_index(
        font_blob: fontique::Blob<u8>,
        font_index: u32,
        swash_key: swash::CacheKey,
        swash_offset: u32,
        pixel_size: PhysicalLength,
    ) -> Self {
        Self::new_from_blob_and_index_with_coords(
            font_blob,
            font_index,
            swash_key,
            swash_offset,
            pixel_size,
            &[],
        )
    }

    pub fn new_from_blob_and_index_with_coords(
        font_blob: fontique::Blob<u8>,
        font_index: u32,
        swash_key: swash::CacheKey,
        swash_offset: u32,
        pixel_size: PhysicalLength,
        normalized_coords: &[i16],
    ) -> Self {
        let face = skrifa::FontRef::from_index(font_blob.data(), font_index).unwrap();

        let skrifa_coords: Vec<skrifa::instance::NormalizedCoord> = normalized_coords
            .iter()
            .map(|&c| skrifa::instance::NormalizedCoord::from_bits(c))
            .collect();
        let location = skrifa::instance::LocationRef::new(&skrifa_coords);

        let metrics = face.metrics(skrifa::instance::Size::unscaled(), location);

        let ascender = FontLength::new(metrics.ascent as _);
        let descender = FontLength::new(metrics.descent as _);
        let height = FontLength::new((metrics.ascent - metrics.descent) as _);
        let x_height = FontLength::new(metrics.x_height.unwrap_or_default() as _);
        let cap_height = FontLength::new(metrics.cap_height.unwrap_or_default() as _);
        let units_per_em = metrics.units_per_em;
        let scale = FontScaleFactor::new(pixel_size.get() as f32 / units_per_em as f32);
        let coords_hash = hash_coords(normalized_coords);
        Self {
            font_index,
            font_blob,
            swash_key,
            swash_offset,
            ascender: (ascender.cast() * scale).cast(),
            descender: (descender.cast() * scale).cast(),
            height: (height.cast() * scale).cast(),
            pixel_size,
            x_height: (x_height.cast() * scale).cast(),
            cap_height: (cap_height.cast() * scale).cast(),
            normalized_coords: normalized_coords.to_vec(),
            coords_hash,
            synthesis: fontique::Synthesis::default(),
        }
    }

    /// Renders a glyph. With `color` (the text's red, green and blue), a glyph the font draws in
    /// color (an emoji's layers or bitmap) comes back as [`VectorGlyphPixels::Color`], its layers
    /// that use the text's color drawn in `color`; otherwise, and for a stroke, it's the
    /// outline's coverage.
    pub fn render_vector_glyph(
        &self,
        glyph_id: core::num::NonZeroU16,
        subpixel_bin: u8,
        stroke_width: Option<StrokeWidth>,
        color: Option<[u8; 3]>,
        slint_context: &i_slint_core::SlintContext,
    ) -> Option<RenderableVectorGlyph> {
        GlyphSource {
            font_blob: &self.font_blob,
            font_index: self.font_index,
            swash_key: self.swash_key,
            swash_offset: self.swash_offset,
            pixel_size: self.pixel_size,
            normalized_coords: &self.normalized_coords,
            coords_hash: self.coords_hash,
            synthesis: self.synthesis,
        }
        .render_vector_glyph(glyph_id, subpixel_bin, stroke_width, color, slint_context)
    }
}

/// What rendering glyphs takes of a font. Unlike a [`VectorFont`] it has no metrics, which
/// cost parsing the font's tables, so it is cheap to make for every glyph run drawn.
pub struct GlyphSource<'a> {
    font_blob: &'a fontique::Blob<u8>,
    font_index: u32,
    swash_key: swash::CacheKey,
    swash_offset: u32,
    pixel_size: PhysicalLength,
    normalized_coords: &'a [i16],
    coords_hash: u64,
    synthesis: fontique::Synthesis,
}

impl<'a> GlyphSource<'a> {
    fn swash_font_ref(&self) -> swash::FontRef<'a> {
        swash::FontRef { data: self.font_blob.data(), offset: self.swash_offset, key: self.swash_key }
    }

    pub fn new(
        font_blob: &'a fontique::Blob<u8>,
        font_index: u32,
        swash_key: swash::CacheKey,
        swash_offset: u32,
        pixel_size: PhysicalLength,
        normalized_coords: &'a [i16],
    ) -> Self {
        Self {
            font_blob,
            font_index,
            swash_key,
            swash_offset,
            pixel_size,
            normalized_coords,
            coords_hash: hash_coords(normalized_coords),
            synthesis: fontique::Synthesis::default(),
        }
    }

    /// Attaches fontique's synthesis suggestions (currently only faux-italic skew is applied,
    /// see [`render_vector_glyph`](Self::render_vector_glyph)) to use when rasterizing glyphs.
    /// Synthesis changes the glyph outline, not its advance width.
    pub fn with_synthesis(mut self, synthesis: fontique::Synthesis) -> Self {
        self.synthesis = synthesis;
        self
    }

    /// See [`VectorFont::render_vector_glyph`].
    pub fn render_vector_glyph(
        &self,
        glyph_id: core::num::NonZeroU16,
        subpixel_bin: u8,
        stroke_width: Option<StrokeWidth>,
        color: Option<[u8; 3]>,
        slint_context: &i_slint_core::SlintContext,
    ) -> Option<RenderableVectorGlyph> {
        GLYPH_CACHE.with(|cache| {
            let mut cache = cache.borrow_mut();

            let skew_degrees = self.synthesis.skew();
            // A stroke is drawn from the outline, so color makes no difference to it. Only color
            // layers (a `COLR` table) can use the text's color: other glyphs keep one cache entry
            // whatever the text's color is.
            let color = color.filter(|_| stroke_width.is_none()).map(|rgb| {
                let has_layers =
                    self.swash_font_ref().table(swash::tag_from_bytes(b"COLR")).is_some();
                if has_layers { rgb } else { [0; 3] }
            });

            let cache_key = GlyphCacheKey {
                font_blob_id: self.font_blob.id(),
                font_index: self.font_index,
                pixel_size: self.pixel_size,
                glyph_id,
                coords_hash: self.coords_hash,
                subpixel_bin,
                skew_bits: skew_degrees.map(f32::to_bits),
                stroke_width,
                color,
            };

            if let Some(entry) = cache.get(&cache_key) {
                return Some(entry.clone());
            }

            cache.rendered = cache.rendered.wrapping_add(1);
            let subpixel_offset_x = subpixel_bin as f32 / SUBPIXEL_BIN_COUNT as f32;

            let glyph = {
                let font_ref = swash::FontRef {
                    data: self.font_blob.data(),
                    offset: self.swash_offset,
                    key: self.swash_key,
                };
                let mut ctx = slint_context.swash_scale_context().borrow_mut();
                let mut scaler = ctx
                    .builder(font_ref)
                    .size(self.pixel_size.get() as f32)
                    .normalized_coords(self.normalized_coords)
                    .build();
                // Faux italic, for fonts fontique picked as the closest match to an `italic`
                // request but that carry neither a true italic face nor an `ital`/`slnt`
                // variation axis (common for CJK fonts, see issue #10178). This transform runs
                // in the outline's own font-design space (Y-up: ascenders have larger Y), not
                // device pixels, so the sign that leans glyphs forward here is the opposite of
                // the device-space renderers -- verified by rendering both ways and comparing
                // which one actually leans right, not derived from a convention doc alone.
                let transform = skew_degrees.map(|degrees| {
                    swash::zeno::Transform::skew(
                        swash::zeno::Angle::from_degrees(degrees),
                        swash::zeno::Angle::ZERO,
                    )
                });
                // Color first: the layers of a `COLR` font (version 0), then the bitmaps of a
                // `CBDT` or `sbix` font, scaled to the pixel size. A font without either, and a
                // stroke, gives the outline.
                use swash::scale::{Source, StrikeWith};
                let sources: &[Source] = if color.is_some() {
                    &[
                        Source::ColorOutline(0),
                        Source::ColorBitmap(StrikeWith::BestFit),
                        Source::Outline,
                    ]
                } else {
                    &[Source::Outline]
                };
                let mut render = swash::scale::Render::new(sources);
                render
                    .format(swash::zeno::Format::Alpha)
                    .offset(swash::zeno::Vector::new(subpixel_offset_x, 0.0))
                    .transform(transform);
                if let Some([r, g, b]) = color {
                    // Opaque: the text's alpha applies when the glyph is drawn.
                    render.default_color([r, g, b, 255]);
                }
                if let Some(stroke_width) = stroke_width {
                    let mut stroke = swash::zeno::Stroke::new(stroke_width.to_physical());
                    // Matches the Skia and FemtoVG text stroke.
                    stroke
                        .join(swash::zeno::Join::Miter)
                        .miter_limit(10.)
                        .cap(swash::zeno::Cap::Butt);
                    render.style(stroke);
                }
                let image = render.render(&mut scaler, glyph_id.get())?;

                let placement = image.placement;
                let pixels = match image.content {
                    swash::scale::image::Content::Color => {
                        let mut buffer = SharedPixelBuffer::<Rgba8Pixel>::clone_from_slice(
                            &image.data,
                            placement.width,
                            placement.height,
                        );
                        // Layers come composited over transparent, so premultiplied; bitmaps
                        // are decoded from PNG with straight alpha.
                        if matches!(image.source, Source::ColorBitmap(_)) {
                            for pixel in buffer.make_mut_slice() {
                                let alpha = pixel.a as u16;
                                pixel.r = ((pixel.r as u16 * alpha + 127) / 255) as u8;
                                pixel.g = ((pixel.g as u16 * alpha + 127) / 255) as u8;
                                pixel.b = ((pixel.b as u16 * alpha + 127) / 255) as u8;
                            }
                        }
                        VectorGlyphPixels::Color(buffer)
                    }
                    _ => VectorGlyphPixels::AlphaMap(image.data.into()),
                };

                Some(RenderableVectorGlyph {
                    x: Fixed::from_integer(placement.left),
                    y: Fixed::from_integer(placement.top - placement.height as i32),
                    width: PhysicalLength::new(placement.width.try_into().unwrap()),
                    height: PhysicalLength::new(placement.height.try_into().unwrap()),
                    pixels,
                    pixel_stride: placement.width.try_into().unwrap(),
                    glyph_origin_x: placement.left as f32,
                })
            };

            if let Some(ref glyph) = glyph {
                cache.put(cache_key, glyph.clone());
            }
            glyph
        })
    }
}

impl TextShaper for VectorFont {
    type LengthPrimitive = i32;
    type Length = TextLength;
    fn shape_text<GlyphStorage: core::iter::Extend<Glyph<TextLength>>>(
        &self,
        text: &str,
        glyphs: &mut GlyphStorage,
    ) {
        let font_ref = self.swash_font_ref();
        let charmap = font_ref.charmap();
        let gm = font_ref.glyph_metrics(&[]);
        let metrics = font_ref.metrics(&[]);
        let scale = self.pixel_size.get() as f32 / metrics.units_per_em as f32;

        glyphs.extend(text.char_indices().map(|(byte_offset, char)| {
            let glyph_id = NonZeroU16::try_from(charmap.map(char)).ok();
            let x_advance = glyph_id.map_or_else(
                || self.pixel_size.get().into(),
                |id| (gm.advance_width(id.get()) * scale) as _,
            );

            Glyph {
                glyph_id,
                advance: TextLength::new(x_advance),
                text_byte_offset: byte_offset,
                ..Default::default()
            }
        }));
    }

    fn glyph_for_char(&self, ch: char) -> Option<Glyph<TextLength>> {
        let font_ref = self.swash_font_ref();
        let charmap = font_ref.charmap();
        let gm = font_ref.glyph_metrics(&[]);
        let metrics = font_ref.metrics(&[]);
        let scale = self.pixel_size.get() as f32 / metrics.units_per_em as f32;

        NonZeroU16::try_from(charmap.map(ch)).ok().map(|glyph_id| Glyph {
            glyph_id: Some(glyph_id),
            advance: TextLength::new((gm.advance_width(glyph_id.get()) * scale) as _),
            ..Default::default()
        })
    }
}

impl i_slint_core::textlayout::FontMetrics<TextLength> for VectorFont {
    fn ascent(&self) -> TextLength {
        self.ascender
    }

    fn height(&self) -> TextLength {
        self.height
    }

    fn descent(&self) -> TextLength {
        self.descender
    }

    fn x_height(&self) -> TextLength {
        self.x_height
    }

    fn cap_height(&self) -> TextLength {
        self.cap_height
    }
}

impl super::GlyphRenderer for VectorFont {
    fn render_glyph(
        &self,
        glyph_id: core::num::NonZeroU16,
        slint_context: &i_slint_core::SlintContext,
    ) -> Option<super::RenderableGlyph> {
        // A coverage map, like the bitmap fonts' glyphs this path also draws.
        self.render_vector_glyph(glyph_id, 0, None, None, slint_context).and_then(|glyph| {
            let VectorGlyphPixels::AlphaMap(alpha_map) = glyph.pixels else { return None };
            Some(super::RenderableGlyph {
                x: glyph.x,
                y: glyph.y,
                width: glyph.width,
                height: glyph.height,
                alpha_map: alpha_map.into(),
                pixel_stride: glyph.pixel_stride,
                sdf: false,
            })
        })
    }

    fn scale_delta(&self) -> super::Fixed<u16, 8> {
        super::Fixed::from_integer(1)
    }
}

/// With `cfg(glyph_bins)` text of at least a size can be placed at fewer
/// positions, 2 or 1 of the bins: fewer bitmaps for text that moves. The
/// bitmaps keep the quarter-pixel offsets of their bin.
#[cfg(glyph_bins)]
static COARSE: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(SUBPIXEL_BIN_COUNT as u32);

/// Text of `min_px` and over at `bins` positions per pixel (1, 2 or 4).
#[cfg(glyph_bins)]
pub fn set_subpixel_bins(bins: u32, min_px: u32) {
    let bins = if bins == 1 || bins == 2 { bins } else { SUBPIXEL_BIN_COUNT as u32 };
    COARSE.store(bins | min_px << 8, core::sync::atomic::Ordering::Relaxed);
}

/// The positions per pixel for text of `pixel_size`.
#[cfg(glyph_bins)]
pub(crate) fn subpixel_bins(pixel_size: i32) -> i32 {
    let c = COARSE.load(core::sync::atomic::Ordering::Relaxed);
    if pixel_size >= (c >> 8) as i32 { (c & 0xff) as i32 } else { SUBPIXEL_BIN_COUNT }
}

/// Without `cfg(glyph_bins)` always all of the bins.
#[cfg(not(glyph_bins))]
#[inline(always)]
pub(crate) const fn subpixel_bins(_pixel_size: i32) -> i32 {
    SUBPIXEL_BIN_COUNT
}
