// The Cortex-M build's text, glyphs made at build time (build/glyphs.rs).
use i_slint_core::window::WindowAdapter;
use slint::platform::software_renderer::MinimalSoftwareWindow;

include!(concat!(env!("OUT_DIR"), "/fonts.rs"));
include!(concat!(env!("OUT_DIR"), "/fold.rs"));

pub fn register(window: &MinimalSoftwareWindow) {
    for font in &FONTS {
        window.renderer().register_bitmap_font(font);
    }
}

fn drawable(c: char) -> bool {
    c < ' ' || u16::try_from(c).is_ok_and(|code| TEXT_CHARS.binary_search(&code).is_ok())
}

/// s with the characters the text faces lack folded to ones they have (build/fold.rs), or
/// drawn as REPLACEMENT; None if it has none.
pub fn fold(s: &str) -> Option<alloc::string::String> {
    if s.chars().all(drawable) {
        return None;
    }
    let mut out = alloc::string::String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            _ if drawable(c) => out.push(c),
            // Accents left alone, and what changes the emoji before it.
            '\u{300}'..='\u{36f}'
            | '\u{fe00}'..='\u{fe0f}'
            | '\u{1f3fb}'..='\u{1f3ff}'
            | '\u{e0020}'..='\u{e007f}' => {}
            '\u{ff01}'..='\u{ff5e}' => out.extend(char::from_u32(c as u32 - 0xfee0)),
            _ => match u16::try_from(c as u32).map(|key| FOLD_FROM.binary_search(&key)) {
                Ok(Ok(i)) => {
                    let text = FOLD_TO[i] as usize;
                    out.push_str(&FOLDS[FOLD_AT[text] as usize..FOLD_AT[text + 1] as usize]);
                }
                _ => out.push(REPLACEMENT),
            },
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::fold;

    #[test]
    fn latin_letters_lose_accents_the_faces_lack() {
        assert_eq!(
            fold("Zażółć gęślą jaźń").as_deref(),
            Some("Zazólc gesla jazn")
        );
        assert_eq!(
            fold("Árvíztűrő tükörfúrógép").as_deref(),
            Some("Árvízturo tükörfúrógép")
        );
        assert_eq!(fold("Știință, țară").as_deref(), Some("Stiinta, tara"));
        assert_eq!(
            fold("Łódź, Đà Nẵng, Ħal").as_deref(),
            Some("Lódz, Dà Nãng, Hal")
        );
        assert_eq!(fold("Tiếng Việt").as_deref(), Some("Tiêng Viêt"));
        assert_eq!(
            fold("ǅ ½ ² ﬁ ＡＢＣ ™").as_deref(),
            Some("Dz 1/2 2 fi ABC TM")
        );
        assert_eq!(fold("e\u{301}\u{a0}x\u{200b}y").as_deref(), Some("e xy"));
    }

    #[test]
    fn symbols_the_faces_lack_are_spelled_out() {
        assert_eq!(fold("2×3 → 6, £5").as_deref(), Some("2x3 -> 6, GBP5"));
    }

    #[test]
    fn drawable_text_is_left_alone() {
        assert_eq!(fold("Ça va? Très bien, à bientôt!\n“Ok” – 20°"), None);
    }

    #[test]
    fn other_scripts_and_emoji_are_replaced() {
        let r = super::REPLACEMENT;
        let want = |n: usize| core::iter::repeat_n(r, n).collect::<alloc::string::String>();
        assert_eq!(fold("中文").unwrap(), want(2));
        assert_eq!(fold("한국").unwrap(), want(2));
        assert_eq!(fold("مرحبا").unwrap(), want(5));
        assert_eq!(fold("👍🏽❤\u{fe0f}").unwrap(), want(2));
        assert_eq!(fold("Hi 😀").unwrap(), alloc::format!("Hi {r}"));
        let scotland = "🏴\u{e0067}\u{e0062}\u{e0073}\u{e0063}\u{e0074}\u{e007f}";
        assert_eq!(fold(scotland).unwrap(), want(1));
    }
}
