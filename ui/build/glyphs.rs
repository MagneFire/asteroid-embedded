// The Cortex-M build's text: each face's glyphs as distance fields at one size, which the
// renderer scales to whatever size the text asks for, written as Slint bitmap fonts (fonts.rs).
use crate::sdf::{self, Flatten, Outline};
use skrifa::instance::{Location, Size};
use skrifa::outline::{DrawSettings, OutlinePen};
use skrifa::raw::TableProvider;
use skrifa::raw::tables::glyf;
use skrifa::{FontRef, GlyphId, MetadataProvider};
use std::fmt::Write as _;

pub enum Chars {
    /// Printable ASCII, the Latin-1 letters and the common typographic punctuation: text from
    /// anywhere in western Europe.
    Text,
    /// Only these.
    Only(&'static str),
}

/// A face: its file in fonts/, the instance where that is a variable font, the family and weight
/// the UI asks for, the size in pixels its fields are made at, its characters, and the other
/// families the UI asks for that are drawn with its glyphs.
pub struct Face {
    pub file: &'static str,
    pub axes: &'static [(&'static str, f32)],
    pub family: &'static str,
    pub weight: u16,
    pub px: f32,
    pub chars: Chars,
    pub also: &'static [&'static str],
}

impl Chars {
    fn list(&self) -> Vec<char> {
        let mut v: Vec<char> = match self {
            Chars::Text => (' '..='~')
                .chain('À'..='ÿ')
                .filter(|&c| c != '×' && c != '÷')
                .chain("·°‘’“”–—…•€●\u{fffd}".chars())
                .collect(),
            Chars::Only(s) => s.chars().chain([' ']).collect(),
        };
        v.sort();
        v.dedup();
        v
    }
}

impl OutlinePen for Flatten {
    fn move_to(&mut self, x: f32, y: f32) {
        Flatten::move_to(self, (x, y));
    }
    fn line_to(&mut self, x: f32, y: f32) {
        Flatten::line_to(self, (x, y));
    }
    fn quad_to(&mut self, cx0: f32, cy0: f32, x: f32, y: f32) {
        Flatten::quad_to(self, (cx0, cy0), (x, y));
    }
    fn curve_to(&mut self, cx0: f32, cy0: f32, cx1: f32, cy1: f32, x: f32, y: f32) {
        Flatten::cubic_to(self, (cx0, cy0), (cx1, cy1), (x, y));
    }
    fn close(&mut self) {
        Flatten::close(self);
    }
}

fn bounds(segs: &[(sdf::Pt, sdf::Pt)]) -> (f32, f32, f32, f32) {
    let points = segs.iter().flat_map(|seg| [seg.0, seg.1]);
    let none = (f32::MAX, f32::MAX, f32::MIN, f32::MIN);
    points.fold(none, |(x0, y0, x1, y1), (x, y)| {
        (x0.min(x), y0.min(y), x1.max(x), y1.max(y))
    })
}

fn fixed_point(px: f32) -> i16 {
    (px * 64.0).ceil() as i16
}

/// The pixels of a field: where its lower left corner is, up from the baseline, and its size.
struct Grid {
    x: f32,
    y: f32,
    w: usize,
    h: usize,
}

impl Grid {
    fn around(segs: &[(sdf::Pt, sdf::Pt)]) -> Grid {
        let (x0, y0, x1, y1) = bounds(segs);
        // A pixel of margin all round, as the renderer expects.
        Grid {
            x: x0 - 1.0,
            y: y0 - 1.0,
            w: (x1 - x0 + 2.0).ceil() as usize,
            h: (y1 - y0 + 2.0).ceil() as usize,
        }
    }

    fn field(&self, segs: Vec<(sdf::Pt, sdf::Pt)>) -> Vec<u8> {
        let shape = Outline {
            segs,
            evenodd: false,
        };
        sdf::field(&[shape], self.w, self.h, |column, row| {
            (
                self.x + column as f32 + 0.5,
                self.y + (self.h - 1 - row) as f32 + 0.5,
            )
        })
    }
}

/// A face at the size its fields are made at.
struct Instance<'a> {
    font: FontRef<'a>,
    size: Size,
    location: Location,
}

impl Instance<'_> {
    fn segs(&self, glyph: GlyphId) -> Vec<(sdf::Pt, sdf::Pt)> {
        let mut pen = Flatten::default();
        self.font
            .outline_glyphs()
            .get(glyph)
            .unwrap()
            .draw(DrawSettings::unhinted(self.size, &self.location), &mut pen)
            .unwrap();
        pen.close();
        pen.segs
    }

    fn advance(&self, glyph: GlyphId) -> i16 {
        let metrics = self.font.glyph_metrics(self.size, &self.location);
        (metrics.advance_width(glyph).unwrap_or(0.0) * 64.0).round() as i16
    }

    /// The two glyphs that the font makes this one of by only moving the second one, and by how
    /// much, if they do not touch: the renderer blends them one after the other, so where they
    /// overlap translucent text would be too bright.
    fn parts(&self, glyph: GlyphId) -> Option<(GlyphId, GlyphId, sdf::Pt)> {
        let loca = self.font.loca(None).ok()?;
        let glyf::Glyph::Composite(composite) =
            loca.get_glyf(glyph, &self.font.glyf().ok()?).ok()??
        else {
            return None;
        };
        let parts: Vec<GlyphId> = composite
            .components()
            .map(|part| part.glyph.into())
            .collect();
        let &[base, mark] = &parts[..] else {
            return None;
        };
        let whole = self.segs(glyph);
        let (base_segs, mut mark_segs) = (self.segs(base), self.segs(mark));
        let (from, to) = (mark_segs.last()?.1, whole.last()?.1);
        let offset = (to.0 - from.0, to.1 - from.1);
        for point in mark_segs
            .iter_mut()
            .flat_map(|seg| [&mut seg.0, &mut seg.1])
        {
            *point = (point.0 + offset.0, point.1 + offset.1);
        }
        let near = |left: f32, right: f32| (left - right).abs() < 0.01;
        let both = bounds(&[&base_segs[..], &mark_segs].concat());
        let expected = bounds(&whole);
        if !(near(both.0, expected.0)
            && near(both.1, expected.1)
            && near(both.2, expected.2)
            && near(both.3, expected.3))
        {
            return None;
        }
        let grid = Grid::around(&whole);
        // Up to a quarter of a pixel outside.
        let covered = |byte: u8| byte as i8 > -11;
        let touching = std::iter::zip(grid.field(base_segs), grid.field(mark_segs))
            .take(grid.w * grid.h)
            .any(|(base, mark)| covered(base) && covered(mark));
        (!touching).then_some((base, mark, offset))
    }
}

/// fonts.rs: FONTS, every face and its other families. Returns the characters every text face
/// has.
pub fn write(out: &std::path::Path, faces: &[Face]) -> std::collections::BTreeSet<char> {
    let mut rust = String::from(
        "use i_slint_core::graphics::{BitmapFont, BitmapGlyph, BitmapGlyphs, ComposedGlyph};\n\
         use i_slint_core::slice::Slice;\n",
    );
    let mut fonts = Vec::new();
    let mut text_chars: Option<Vec<char>> = None;
    let mut maps: Vec<Vec<char>> = Vec::new();
    for (n, face) in faces.iter().enumerate() {
        let data = std::fs::read(format!("fonts/{}", face.file)).unwrap();
        let font = FontRef::new(&data).unwrap();
        let instance = Instance {
            size: Size::new(face.px),
            location: font.axes().location(face.axes.iter().copied()),
            font,
        };
        let font = &instance.font;
        let charmap = font.charmap();
        let all_chars: Vec<char> = face
            .chars
            .list()
            .into_iter()
            .filter(|&c| charmap.map(c).is_some())
            .collect();
        let glyph_of = |char: char| charmap.map(char).unwrap();
        let (composed, chars): (Vec<char>, Vec<char>) = all_chars
            .iter()
            .partition(|&&char| instance.parts(glyph_of(char)).is_some());
        let mut glyphs: Vec<GlyphId> = chars.iter().map(|&char| glyph_of(char)).collect();
        let mut index = |glyph: GlyphId| {
            glyphs
                .iter()
                .position(|&known| known == glyph)
                .unwrap_or_else(|| {
                    glyphs.push(glyph);
                    glyphs.len() - 1
                }) as u8
        };
        writeln!(
            rust,
            "static COMPOSED_{n}: [ComposedGlyph; {}] = [",
            composed.len()
        )
        .unwrap();
        for &char in &composed {
            let (base, mark, (x, y)) = instance.parts(glyph_of(char)).unwrap();
            writeln!(
                rust,
                "    ComposedGlyph {{ character: {}, x_advance: {}, mark_x: {}, mark_y: {}, base: {}, mark: {} }},",
                char as u32,
                instance.advance(glyph_of(char)),
                (x * 64.0).round() as i16,
                (y * 64.0).round() as i16,
                index(base),
                index(mark)
            )
            .unwrap();
        }
        rust.push_str("];\n");
        writeln!(
            rust,
            "static GLYPHS_{n}: [BitmapGlyph; {}] = [",
            glyphs.len()
        )
        .unwrap();
        for &glyph in &glyphs {
            let advance = instance.advance(glyph);
            let segs = instance.segs(glyph);
            if segs.is_empty() {
                writeln!(rust, "    BitmapGlyph {{ x: 0, y: 0, width: 0, height: 0, x_advance: {advance}, data: Slice::from_slice(&[]) }},").unwrap();
                continue;
            }
            let grid = Grid::around(&segs);
            writeln!(
                rust,
                "    BitmapGlyph {{ x: {}, y: {}, width: {}, height: {}, x_advance: {advance}, data: Slice::from_slice({} as &[u8]) }},",
                fixed_point(grid.x),
                fixed_point(grid.y),
                grid.w,
                grid.h,
                sdf::bytes(&grid.field(segs))
            )
            .unwrap();
        }
        rust.push_str("];\n");
        writeln!(rust, "static SIZES_{n}: [BitmapGlyphs; 1] = [BitmapGlyphs {{ pixel_size: {}, glyph_data: Slice::from_slice(&GLYPHS_{n}), composed: Slice::from_slice(&COMPOSED_{n}) }}];", face.px as i16).unwrap();
        // Sorted, as the list is: a code point's position is its glyph's.
        let codes: Vec<u16> = chars
            .iter()
            .map(|&char| u16::try_from(char).unwrap())
            .collect();
        let map = maps
            .iter()
            .position(|map| *map == chars)
            .unwrap_or_else(|| {
                let map = maps.len();
                writeln!(
                    rust,
                    "static MAP_{map}: [u16; {}] = {codes:?};",
                    codes.len()
                )
                .unwrap();
                maps.push(chars.clone());
                map
            });
        if let Chars::Text = face.chars {
            match &text_chars {
                None => {
                    let font = fonts.len();
                    writeln!(rust, "static TEXT_FONT: &BitmapFont = &FONTS[{font}];").unwrap();
                    text_chars = Some(all_chars.clone());
                }
                Some(first) => assert_eq!(first, &all_chars, "{} lacks text characters", face.file),
            }
        }
        let m = font.metrics(Size::unscaled(), &instance.location);
        for family in std::iter::once(&face.family).chain(face.also) {
            fonts.push(format!(
                "    BitmapFont {{ family_name: Slice::from_slice({family:?}.as_bytes()), character_map: Slice::from_slice(&MAP_{map}), \
                 units_per_em: {:?}, ascent: {:?}, descent: {:?}, x_height: {:?}, cap_height: {:?}, glyphs: Slice::from_slice(&SIZES_{n}), \
                 weight: {}, italic: false, sdf: true }},",
                m.units_per_em as f32,
                m.ascent,
                m.descent,
                m.x_height.unwrap_or_default(),
                m.cap_height.unwrap_or_default(),
                face.weight
            ));
        }
    }
    writeln!(
        rust,
        "pub static FONTS: [BitmapFont; {}] = [\n{}\n];",
        fonts.len(),
        fonts.join("\n")
    )
    .unwrap();
    std::fs::write(out.join("fonts.rs"), rust).unwrap();
    text_chars.unwrap().into_iter().collect()
}
