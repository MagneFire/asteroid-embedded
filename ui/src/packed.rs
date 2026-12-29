// Files the image has as zlib streams (build.rs), inflated with the firmware's own code
// (src/lib/inflate.c).
unsafe extern "C" {
    fn zlib_inflate(
        input: *const u8,
        in_len: usize,
        out: *mut u8,
        out_cap: usize,
        out_len: *mut usize,
    ) -> i32;
}

pub struct Packed {
    pub stream: &'static [u8],
    pub size: usize,
}

/// A font of ui/fonts.
macro_rules! packed_font {
    ($file:literal) => {
        $crate::packed::Packed {
            stream: include_bytes!(concat!(env!("OUT_DIR"), "/", $file, ".z")),
            size: include_bytes!(concat!("../fonts/", $file)).len(),
        }
    };
}
pub(crate) use packed_font;

impl Packed {
    /// The file, in memory that is never freed.
    pub fn inflate(&self) -> &'static [u8] {
        let out = alloc::vec![0; self.size].leak();
        let mut size = 0;
        let error = unsafe {
            zlib_inflate(
                self.stream.as_ptr(),
                self.stream.len(),
                out.as_mut_ptr(),
                out.len(),
                &mut size,
            )
        };
        assert!(error == 0 && size == self.size, "zlib_inflate: {error}");
        out
    }
}
