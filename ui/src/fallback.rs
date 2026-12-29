// The fonts text falls back to for characters the UI's own fonts lack.
use crate::packed::{Packed, packed_font};
use i_slint_common::sharedfontique::fontique::{Collection, GenericFamily};

/// The family text falls back to first, for the characters of the languages written in Latin,
/// Greek and Cyrillic.
const FIRST: &str = "Noto Sans";

/// Each family and its font, in the order text falls back to them.
pub(crate) static FONTS: [(&str, Packed); 10] = [
    ("Noto Sans SC", packed_font!("NotoSansSC-Regular.otf")),
    ("Noto Sans KR", packed_font!("NotoSansKR-Regular.otf")),
    (
        "Noto Sans Arabic",
        packed_font!("NotoSansArabic-Regular.ttf"),
    ),
    (
        "Noto Sans Hebrew",
        packed_font!("NotoSansHebrew-Regular.ttf"),
    ),
    ("Noto Sans Thai", packed_font!("NotoSansThai-Regular.ttf")),
    (
        "Noto Sans Devanagari",
        packed_font!("NotoSansDevanagari-Regular.ttf"),
    ),
    (
        "Noto Sans Symbols 2",
        packed_font!("NotoSansSymbols2-Regular.ttf"),
    ),
    (
        "Noto Sans Symbols",
        packed_font!("NotoSansSymbols-Regular.ttf"),
    ),
    ("Noto Sans Math", packed_font!("NotoSansMath-Regular.ttf")),
    ("Noto Emoji", packed_font!("NotoEmoji-Regular.ttf")),
];

/// Points the generic families, which Slint appends to every text's own family, at the fonts
/// above, once they are registered.
pub(crate) fn chain(collection: &mut Collection) {
    let families: alloc::vec::Vec<_> = core::iter::once(FIRST)
        .chain(FONTS.iter().map(|(family, _)| *family))
        .filter_map(|family| collection.family_id(family))
        .collect();
    for generic in [
        GenericFamily::SansSerif,
        GenericFamily::SystemUi,
        GenericFamily::UiSansSerif,
    ] {
        collection.set_generic_families(generic, families.iter().copied());
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use super::*;
    use alloc::sync::Arc;
    use alloc::vec::Vec;
    use i_slint_common::sharedfontique::fontique::{Blob, CollectionOptions, FamilyId};
    use i_slint_common::sharedfontique::skrifa::{FontRef, MetadataProvider, string::StringId};
    use i_slint_core::graphics::font_instance;

    /// The UI's fonts and the fallback fonts registered and chained as the firmware does it,
    /// with each family's fonts.
    fn collection() -> (Collection, Vec<(FamilyId, &'static [u8])>) {
        let mut collection = Collection::new(CollectionOptions {
            shared: false,
            system_fonts: false,
        });
        let mut faces = Vec::new();
        let all = crate::watch::FONTS
            .iter()
            .chain(FONTS.iter().map(|(_, font)| font))
            .map(Packed::inflate);
        for font in all {
            for (family, _) in collection.register_fonts(Blob::new(Arc::new(font)), None) {
                faces.push((family, font));
            }
        }
        chain(&mut collection);
        (collection, faces)
    }

    #[test]
    fn fonts_inflate_to_their_files() {
        let mut files: Vec<_> = std::fs::read_dir("fonts")
            .unwrap()
            .map(|file| file.unwrap().path())
            .filter(|path| {
                path.extension()
                    .is_some_and(|ext| ext == "ttf" || ext == "otf")
            })
            .map(|path| std::fs::read(path).unwrap())
            .collect();
        let own = crate::watch::FONTS.iter();
        let mut fonts: Vec<_> = own
            .chain(FONTS.iter().map(|(_, font)| font))
            .map(|font| font.inflate().to_vec())
            .collect();
        files.sort();
        fonts.sort();
        assert!(fonts == files);
    }

    #[test]
    fn every_family_is_chained() {
        let (mut collection, _) = collection();
        let chained: Vec<_> = collection
            .generic_families(GenericFamily::SansSerif)
            .collect();
        let names: Vec<_> = chained
            .iter()
            .map(|id| alloc::string::String::from(collection.family_name(*id).unwrap_or_default()))
            .collect();
        let want: Vec<_> = core::iter::once(FIRST)
            .chain(FONTS.iter().map(|(family, _)| *family))
            .collect();
        assert_eq!(names, want);
        for generic in [GenericFamily::SystemUi, GenericFamily::UiSansSerif] {
            assert!(
                collection
                    .generic_families(generic)
                    .eq(chained.iter().copied())
            );
        }
    }

    #[test]
    fn no_character_missing() {
        let (mut collection, faces) = collection();
        let chained: Vec<_> = collection
            .generic_families(GenericFamily::SansSerif)
            .collect();
        let samples = [
            "Zażółć gęślą jaźń. Árvíztűrő tükörfúrógép. Şoşea, ţară, Øresund, Straße, ĳ",
            "Ελληνικά: Γειά σου κόσμε",
            "Кириллица: Съешь же ещё этих мягких булок. Ґанок, Ўзбек, Ђорђе",
            "Tiếng Việt: Người ta không thể đặt chân xuống cùng một dòng sông hai lần",
            "° · × ÷ – — … − ∞ € £ ¥ ₹ ‘’ “” • → ← ↑ ↓ ≤ ≥ ≠ ± ™ © ®",
            "中文：今天天气很好，我们去公园吧。",
            "日本語：今日は良い天気ですね。カタカナとひらがな。",
            "한국어: 안녕하세요, 오늘 날씨가 좋네요.",
            "العربية: مرحبا بالعالم",
            "עברית: שלום עולם",
            "ภาษาไทย: สวัสดีชาวโลก",
            "हिन्दी: नमस्ते दुनिया",
            "★ ☆ ♥ ♪ ☀ ☁ ☂ ✓ ✗ ■ □ ▲ ◆ ⌚ ⏰ ⚡",
            "😀 👍 ❤ 🎉 🔥 🙏 👨‍👩‍👧 🏳️‍🌈 🇳🇱",
        ];
        let mut missing = Vec::new();
        for c in samples.iter().flat_map(|s| s.chars()) {
            if c == ' ' || ('\u{fe00}'..='\u{fe0f}').contains(&c) || c == '\u{200d}' {
                continue;
            }
            let found = chained.iter().any(|id| {
                faces.iter().any(|(family, font)| {
                    family == id && FontRef::new(font).unwrap().charmap().map(c).is_some()
                })
            });
            if !found {
                missing.push(c);
            }
        }
        assert!(missing.is_empty(), "no font has {missing:?}");
    }

    /// The UI's own fonts are cut down to a few character sets: each keeps what the UI and the
    /// languages written in Latin, Greek and Cyrillic draw with it.
    #[test]
    fn own_fonts_keep_their_characters() {
        let noto = "AÿĀžƀɏ ǅ ș ț ΆΩω ЁЯёяЄҐѢ Ằẻ ỹ ° · × ÷ – — … ‘ ’ “ ” • € − ™ ◌ fi\r";
        let roboto = "0123456789: hms AMP\r";
        let has = |font: &[u8], c: char| FontRef::new(font).unwrap().charmap().map(c).is_some();
        let mut checked = (0, 0);
        for font in crate::watch::FONTS.iter().map(Packed::inflate) {
            let family: std::string::String = FontRef::new(font)
                .unwrap()
                .localized_strings(StringId::FAMILY_NAME)
                .english_or_first()
                .unwrap()
                .chars()
                .collect();
            let want = if family.starts_with("Noto Sans") {
                checked.0 += 1;
                noto
            } else if family == "Roboto" {
                checked.1 += 1;
                roboto
            } else {
                continue;
            };
            let missing: Vec<_> = want.chars().filter(|&c| !has(font, c)).collect();
            assert!(missing.is_empty(), "{family} lacks {missing:?}");
        }
        assert_eq!(checked, (1, 2));
    }

    /// Slint knows the width and weight of each Noto Sans family the UI names, and the font has
    /// them.
    #[test]
    fn noto_sans_has_the_families_of_the_ui() {
        let font = FontRef::new(crate::watch::FONTS[0].inflate()).unwrap();
        let has = |tag: &str, value: f32| {
            let axis = font.axes().iter().find(|axis| axis.tag() == tag).unwrap();
            (axis.min_value()..=axis.max_value()).contains(&value)
        };
        let mut checked = 0;
        for file in std::fs::read_dir("ui").unwrap() {
            let source = std::fs::read_to_string(file.unwrap().path()).unwrap();
            for family in source
                .split('"')
                .filter(|text| text.starts_with("Noto Sans "))
            {
                let (instance, width, weight) = font_instance(Some(family), None);
                assert_eq!(instance, Some(FIRST), "{family}");
                assert!(has("wdth", width.percentage()), "{family}");
                assert!(has("wght", weight.unwrap().value()), "{family}");
                checked += 1;
            }
        }
        assert!(checked > 0);
    }

    #[test]
    fn noto_sans_is_light_or_bold() {
        for (weight, want) in [(None, 300.), (Some(500), 300.), (Some(600), 700.)] {
            for family in [None, Some(FIRST)] {
                let instance = font_instance(family, weight);
                assert_eq!((instance.0, instance.2.unwrap().value()), (family, want));
            }
        }
        let (family, _, weight) = font_instance(Some("Roboto"), Some(500));
        assert_eq!((family, weight.unwrap().value()), (Some("Roboto"), 500.));
    }
}
