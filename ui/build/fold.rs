// The Cortex-M build's text faces hold few characters. fold.rs maps each other character of the
// Latin blocks and the punctuation to what the faces can draw: a letter to itself with fewer
// accents (ấ to â, ą to a), a compatibility form to its plain one (ﬁ to fi, ² to 2), joiners to
// nothing. src/fonts.rs drops accents left alone and draws any other character as REPLACEMENT.
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use unicode_normalization::UnicodeNormalization;
use unicode_normalization::char::is_combining_mark;

const RANGES: &[(char, char)] = &[
    ('\u{a0}', '\u{24f}'),
    ('\u{2b0}', '\u{2ff}'),
    ('\u{1e00}', '\u{1eff}'),
    ('\u{2000}', '\u{2192}'),
    ('\u{fb00}', '\u{fb06}'),
    ('\u{feff}', '\u{feff}'),
];

/// Letters, marks and symbols that decompose to nothing the faces have.
const PLAIN: &[(char, &str)] = &[
    ('ł', "l"),
    ('Ł', "L"),
    ('đ', "d"),
    ('Đ', "D"),
    ('ħ', "h"),
    ('Ħ', "H"),
    ('ı', "i"),
    ('ŧ', "t"),
    ('Ŧ', "T"),
    ('ø', "o"),
    ('Ø', "O"),
    ('ß', "ss"),
    ('œ', "oe"),
    ('Œ', "OE"),
    ('ƒ', "f"),
    ('¡', "!"),
    ('¿', "?"),
    ('«', "\""),
    ('»', "\""),
    ('©', "(C)"),
    ('®', "(R)"),
    ('±', "+-"),
    ('×', "x"),
    ('÷', "/"),
    ('·', "."),
    ('¬', "!"),
    ('¢', "c"),
    ('£', "GBP"),
    ('¥', "JPY"),
    ('µ', "u"),
    ('§', "S"),
    ('¶', "P"),
    ('‰', "o/oo"),
    ('←', "<-"),
    ('→', "->"),
    ('‐', "-"),
    ('‑', "-"),
    ('‒', "-"),
    ('―', "-"),
    ('‘', "'"),
    ('’', "'"),
    ('‚', ","),
    ('‛', "'"),
    ('“', "\""),
    ('”', "\""),
    ('„', "\""),
    ('‟', "\""),
    ('–', "-"),
    ('—', "-"),
    ('…', "..."),
    ('′', "'"),
    ('″', "\""),
    ('‹', "<"),
    ('›', ">"),
    ('⁄', "/"),
    ('\u{ad}', ""),
    ('\u{200b}', ""),
    ('\u{200c}', ""),
    ('\u{200d}', ""),
    ('\u{2060}', ""),
    ('\u{feff}', ""),
];

/// c as the faces can draw it, if they can.
fn fold(c: char, known: &BTreeSet<char>) -> Option<String> {
    let all_known = |s: &str| s.chars().all(|c| known.contains(&c));
    if is_combining_mark(c) {
        return Some(String::new());
    }
    if c.is_whitespace() {
        return Some(" ".into());
    }
    if let Some((_, to)) = PLAIN.iter().find(|(from, _)| *from == c) {
        return all_known(to).then(|| to.to_string());
    }
    // Keep as many of the accents as the faces have composed.
    let decomposed: Vec<char> = c.nfd().collect();
    let (base, marks) = decomposed.split_first()?;
    let mut keep: Vec<u32> = (0..(1u32 << marks.len()) - 1).collect();
    keep.sort_by_key(|m| std::cmp::Reverse(m.count_ones()));
    for m in keep {
        let kept = marks.iter().enumerate().filter(|(i, _)| m >> i & 1 == 1);
        let s: String = std::iter::once(*base)
            .chain(kept.map(|(_, &mark)| mark))
            .nfc()
            .collect();
        if all_known(&s) {
            return Some(s);
        }
    }
    let mut s = String::new();
    for d in c.nfkd().filter(|&d| !is_combining_mark(d)) {
        if known.contains(&d) {
            s.push(d);
        } else {
            let (_, to) = PLAIN.iter().find(|(from, _)| *from == d)?;
            s.push_str(to);
        }
    }
    (!s.trim().is_empty() && all_known(&s)).then_some(s)
}

/// fold.rs: FOLD_FROM, the characters folded (all in the Basic Multilingual Plane), FOLD_TO,
/// the index of each one's text in FOLD_AT, its start in FOLDS, and REPLACEMENT.
pub fn write(out: &std::path::Path, known: &BTreeSet<char>) {
    let mut folds = BTreeMap::new();
    for &(first, last) in RANGES {
        for c in first..=last {
            if known.contains(&c) {
                continue;
            }
            if let Some(to) = fold(c, known) {
                folds.insert(c, to);
            }
        }
    }
    let mut texts: Vec<&str> = folds.values().map(String::as_str).collect();
    texts.sort();
    texts.dedup();
    assert!(texts.len() <= 256);
    let mut at = vec![0u16];
    let mut all = String::new();
    for text in &texts {
        all.push_str(text);
        at.push(all.len() as u16);
    }
    let replacement = if known.contains(&'\u{fffd}') {
        '\u{fffd}'
    } else {
        '?'
    };
    let from: Vec<u16> = folds.keys().map(|&c| c as u16).collect();
    let to: Vec<u8> = folds
        .values()
        .map(|v| texts.binary_search(&v.as_str()).unwrap() as u8)
        .collect();
    let mut rust = String::new();
    writeln!(rust, "pub const REPLACEMENT: char = {replacement:?};").unwrap();
    writeln!(rust, "static FOLD_FROM: [u16; {}] = {from:?};", from.len()).unwrap();
    writeln!(rust, "static FOLD_TO: [u8; {}] = {to:?};", to.len()).unwrap();
    writeln!(rust, "static FOLD_AT: [u16; {}] = {at:?};", at.len()).unwrap();
    writeln!(rust, "static FOLDS: &str = {all:?};").unwrap();
    std::fs::write(out.join("fold.rs"), rust).unwrap();
}
