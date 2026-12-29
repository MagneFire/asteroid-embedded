// The fonts text falls back to for characters the UI's own fonts lack, and which of them each
// character needs, for src/fallback.rs to inflate a font when a text needs it.
use skrifa::{FontRef, MetadataProvider};
use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::Path;
use unicode_normalization::char::decompose_canonical;

/// Each family and its font, in the order text falls back to them.
const FONTS: [(&str, &str); 10] = [
    ("Noto Sans SC", "NotoSansSC-Regular.otf"),
    ("Noto Sans KR", "NotoSansKR-Regular.otf"),
    ("Noto Sans Arabic", "NotoSansArabic-Regular.ttf"),
    ("Noto Sans Hebrew", "NotoSansHebrew-Regular.ttf"),
    ("Noto Sans Thai", "NotoSansThai-Regular.ttf"),
    ("Noto Sans Devanagari", "NotoSansDevanagari-Regular.ttf"),
    ("Noto Sans Symbols 2", "NotoSansSymbols2-Regular.ttf"),
    ("Noto Sans Symbols", "NotoSansSymbols-Regular.ttf"),
    ("Noto Sans Math", "NotoSansMath-Regular.ttf"),
    ("Noto Emoji", "NotoEmoji-Regular.ttf"),
];
const EMOJI: usize = FONTS.len() - 1;
const NONE: usize = FONTS.len();

/// Up to this many characters no font has go with the font around them: that keeps the table
/// small, and a font too many does not change the text.
const MAX_GAP: u32 = 128;

const JOINER: u32 = 0x200d;
const EMOJI_SELECTOR: u32 = 0xfe0f;

/// The font each character needs: the first that has it, or has it composed with another one.
fn needed(own: &[u8]) -> BTreeMap<u32, usize> {
    let mut needed = BTreeMap::new();
    let mut add = |font: &[u8], index| {
        for (character, _) in FontRef::new(font).unwrap().charmap().mappings() {
            needed.entry(character).or_insert(index);
        }
    };
    add(own, NONE);
    for (index, (_, file)) in FONTS.iter().enumerate() {
        add(&std::fs::read(format!("fonts/{file}")).unwrap(), index);
    }
    for (character, index) in needed.clone() {
        decompose_canonical(char::from_u32(character).unwrap(), |part| {
            needed.entry(part as u32).or_insert(index);
        });
    }
    // Text prefers a font with both an emoji and the joiner after it to an earlier one with the
    // emoji alone. It ignores the selector after an emoji when it looks for a font.
    needed.insert(JOINER, EMOJI);
    needed.insert(EMOJI_SELECTOR, NONE);
    needed
}

/// fallback.rs: the fonts, and each character from which on another font is needed, as the
/// character << 8 | the font's index, or the number of fonts for none.
pub fn write(out: &Path, own: &str) {
    let own = std::fs::read(format!("fonts/{own}")).unwrap();
    let mut starts = vec![(0, NONE)];
    let mut end = 0;
    for (character, index) in needed(&own) {
        let last = starts.last().unwrap().1;
        if character > end && (last != index || character - end > MAX_GAP) {
            starts.push((end, NONE));
        }
        starts.push((character, index));
        end = character + 1;
    }
    starts.push((end, NONE));
    starts.dedup_by_key(|start| start.1);

    let mut rust = format!(
        "pub(crate) static FONTS: [(&str, Packed); {}] = [\n",
        FONTS.len()
    );
    for (family, file) in FONTS {
        let size = std::fs::metadata(format!("fonts/{file}")).unwrap().len();
        writeln!(
            rust,
            "    (\"{family}\", Packed {{ stream: include_bytes!(\"{file}.z\"), size: {size} }}),"
        )
        .unwrap();
    }
    writeln!(rust, "];\nstatic STARTS: [u32; {}] = [", starts.len()).unwrap();
    for (character, index) in starts {
        writeln!(rust, "    {:#x},", character << 8 | index as u32).unwrap();
    }
    rust.push_str("];\n");
    std::fs::write(out.join("fallback.rs"), rust).unwrap();
}
