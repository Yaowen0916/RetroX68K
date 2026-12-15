//! SDL3 rendering backends: GPU API primary, 2D renderer fallback.
#![deny(missing_docs)]

mod device;
mod gpu;
mod legacy;
mod overlay;
mod pipeline;
mod ui_pipeline;

pub use common::Error;
pub use gpu::ModernSdlGpuBackend;
use gui::{Scene, SlugData};
pub use legacy::LegacySdlBackend;
use sdl3::video::Window;

/// Native rendering target width in pixels.
pub const PC98_NATIVE_WIDTH: u32 = 640;
/// Native rendering target height in pixels.
pub const PC98_NATIVE_HEIGHT: u32 = 480;
/// Size in bytes of the native framebuffer.
pub const PC98_FRAMEBUFFER_BYTES: u64 = (PC98_NATIVE_WIDTH * PC98_NATIVE_HEIGHT * 4) as u64;
/// Maximum large-target width in pixels (covers the PC-88VA GA and the FM Towns
/// MX 1024x768 high-resolution mode).
pub const GA_MAX_WIDTH: u32 = 1600;
/// Maximum large-target height in pixels.
pub const GA_MAX_HEIGHT: u32 = 1024;

/// Backend result type.
pub type Result<T> = common::Result<T>;

/// The letterbox / pillarbox fill outside the fitted picture: deep
/// coffee, sRGB 26, 17, 11 (`0x1A110B`), the same side-bar color as
/// RetroDOS and RetroPC98 (Chang, 2026-12-15). Fullscreen 1920x1080
/// shows it as the two 240-pixel bars beside the central 1440x1080
/// 4:3 picture, and a window dragged wider than 4:3 shows it on the
/// sides too. The mount panel paints its side strip the
/// same color (`BEZEL_FILL` in `user_interface`), so toggling the
/// bezel never changes the bar color. Black remains only inside the
/// picture rectangle, where CRT curvature corners fall outside the
/// tube.
pub(crate) const LETTERBOX_FILL_SRGB: [u8; 3] = [26, 17, 11];

/// [`LETTERBOX_FILL_SRGB`] as sRGB-encoded floats, for the SDR
/// swapchain fallback and other byte-oriented clear paths.
pub(crate) fn letterbox_fill_srgb() -> [f32; 3] {
    LETTERBOX_FILL_SRGB.map(|channel| f32::from(channel) / 255.0)
}

/// [`LETTERBOX_FILL_SRGB`] as linear floats, for an sRGB swapchain
/// whose hardware encodes linear shader/clear output back to sRGB.
pub(crate) fn letterbox_fill_linear() -> [f32; 3] {
    letterbox_fill_srgb().map(gui::srgb_to_linear)
}

/// The instructions to render a frame.
pub struct RenderInstructions<'a> {
    /// Packed `R, G, B, A` sRGB pixels. The slice may be larger than
    /// `width * height * 4`; only the top-left `width * height` region is read.
    pub framebuffer: &'a [u8],
    /// Active output width in pixels.
    pub width: u32,
    /// Active output height in pixels.
    pub height: u32,
    /// Framebuffer row stride in pixels (>= width; larger when the
    /// active picture is cropped out of a wider frame, RetroX68K
    /// black-border crop).
    pub stride: u32,
    /// Left edge of the active picture inside the framebuffer.
    pub offset_x: u32,
    /// Top edge of the active picture inside the framebuffer.
    pub offset_y: u32,
    /// Whether the CRT upscale effect is enabled.
    pub crt: bool,
    /// Parameters of the CRT effect. Only meaningful when `crt` is set.
    pub crt_params: CrtParams,
    /// Whether to use the composite (NTSC) CRT variant instead of the sharp
    /// RGB-monitor one. Only meaningful when `crt` is set.
    pub composite: bool,
    /// Composite subcarrier phase select (0..3, in 90-degree steps). Swaps the
    /// complementary artifact-color pair, mimicking the random boot-time phase of
    /// a real MC6847. Only meaningful when `composite` is set.
    pub composite_phase: u32,
}

/// Parameters of the CRT effect (Retro F2 settings, SSF2T-style defaults).
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub struct CrtParams {
    /// Scanline strength in percent (0..=100).
    pub scan: u32,
    /// Screen curvature in percent (0..=100).
    pub curve: u32,
    /// Phosphor dot-triad mask.
    pub mask: bool,
    /// Glow (bloom approximation).
    pub glow: bool,
    /// Corner vignette.
    pub vignette: bool,
}

impl Default for CrtParams {
    fn default() -> Self {
        Self {
            scan: 60,
            curve: 30,
            mask: true,
            glow: true,
            vignette: true,
        }
    }
}

impl CrtParams {
    /// Packs the parameters into the present shader's `crt_params` uniform
    /// word (the former padding word, so the uniform layout is unchanged):
    /// scan in bits 0..7, curve in bits 7..14, mask/glow/vignette in bits
    /// 14/15/16. Must match the unpacking in `present.frag.slang`.
    #[must_use]
    pub fn pack(self) -> u32 {
        (self.scan.min(100))
            | (self.curve.min(100) << 7)
            | (u32::from(self.mask) << 14)
            | (u32::from(self.glow) << 15)
            | (u32::from(self.vignette) << 16)
    }
}

/// The user interface drawn over the emulator frame.
///
/// The scene is laid out in the physical pixels of the render output and
/// covers the whole output, independent of the scaling of the emulator frame.
#[derive(Clone, Copy)]
pub struct Overlay<'a> {
    /// The draw items in painter's order.
    pub scene: &'a Scene,
    /// The glyph and path data the scene refers to.
    pub slug: &'a SlugData,
}

/// Returns the backing texture dimensions for a backend configuration.
pub fn native_target_size(large_native_target: bool) -> (u32, u32) {
    if large_native_target {
        (GA_MAX_WIDTH, GA_MAX_HEIGHT)
    } else {
        (PC98_NATIVE_WIDTH, PC98_NATIVE_HEIGHT)
    }
}

/// Returns the backing texture byte length for a backend configuration.
pub fn native_target_bytes(large_native_target: bool) -> u64 {
    let (width, height) = native_target_size(large_native_target);
    u64::from(width) * u64::from(height) * 4
}

/// A backend-neutral interface for the graphics engine.
pub trait GraphicsEngine {
    /// Called when the window is resuming.
    fn on_resume(&mut self, window: &mut Window, vsync_enabled: bool) -> Result<()>;

    /// Called when the rendering surface should be torn down (e.g., Android suspend).
    fn on_destroy_surface(&mut self);

    /// Renders the next frame and draws the overlay over it. Without render
    /// instructions only the overlay draws over the letterbox fill
    /// ([`LETTERBOX_FILL_SRGB`]). Returns whether the
    /// frame is stale: drawn at an output size that differs from the pixel
    /// size of the window, or skipped because the window had no image to
    /// draw into, for example while it is minimized.
    fn render_frame(
        &mut self,
        window: &Window,
        render_instructions: Option<&RenderInstructions>,
        overlay: Option<Overlay<'_>>,
    ) -> Result<bool>;

    /// Selects the scaling method applied.
    fn set_scaling(&mut self, scaling: Scaling);

    /// Selects the display aspect mode of the emulator frame.
    fn set_display_aspect_mode(&mut self, aspect_mode: DisplayAspectMode);

    /// Selects the large native target or the PC-98 sized one. A change
    /// rebuilds the native target texture and its upload buffer.
    fn set_large_native_target(&mut self, large_native_target: bool) -> Result<()>;
}

/// Scaling method used to scale the native image.
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Scaling {
    /// Nearest-neighbour sampling: blocky pixels, no blending.
    Nearest,
    /// Hardware bilinear sampling: smooth but blurry.
    Bilinear,
    /// Pixel-art filter: single hardware bilinear sample
    /// produces crisp pixel art at arbitrary (non-integer) scale.
    Pixelart,
}

/// Display aspect mode for scaling and startup dimensions.
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum DisplayAspectMode {
    /// Pixel aspect correction: 640x400 is presented as 4:3.
    Aspect4By3,
    /// Square pixels: native 640x400 maps to 1:1 pixel aspect.
    Aspect1By1,
}

impl DisplayAspectMode {
    /// Source-size vector passed to the present shader for aspect-ratio fitting.
    ///
    /// For 4:3 mode the display aspect is fixed (the height is derived from
    /// the width times 3/4), so any content shape is stretched to 4:3. For 1:1
    /// (square-pixel) mode the display aspect tracks the live content
    /// dimensions.
    pub fn source_size(self, width: u32, height: u32) -> [f32; 2] {
        let width = width.max(1) as f32;
        let height = height.max(1) as f32;
        match self {
            Self::Aspect4By3 => [width, width * 3.0 / 4.0],
            Self::Aspect1By1 => [width, height],
        }
    }

    /// Returns the displayed aspect ratio for the given content dimensions.
    pub fn display_aspect_ratio(self, width: u32, height: u32) -> f64 {
        let source = self.source_size(width, height);
        f64::from(source[0]) / f64::from(source[1])
    }
}

/// Computes the fitted color-target extent for a given surface size and aspect ratio.
///
/// Picks the largest (width, height) within (surface_width, surface_height) that
/// matches `aspect_ratio` exactly. Used to letterbox/pillarbox the rendered image.
pub fn compute_color_target_extent(
    surface_width: u32,
    surface_height: u32,
    aspect_ratio: f64,
) -> (u32, u32) {
    let surface_aspect = surface_width as f64 / surface_height as f64;
    if surface_aspect > aspect_ratio {
        let height = surface_height;
        let width = (surface_height as f64 * aspect_ratio).round() as u32;
        (width, height)
    } else {
        let width = surface_width;
        let height = (surface_width as f64 / aspect_ratio).round() as u32;
        (width, height)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn four_by_three_aspect_stretches_to_4_3() {
        assert_eq!(
            DisplayAspectMode::Aspect4By3.source_size(640, 400),
            [640.0, 480.0]
        );
        assert_eq!(
            DisplayAspectMode::Aspect4By3.source_size(1280, 1024),
            [1280.0, 960.0]
        );
        assert_eq!(
            DisplayAspectMode::Aspect4By3.source_size(1600, 1024),
            [1600.0, 1200.0]
        );
    }

    #[test]
    fn one_to_one_aspect_uses_active_dimensions() {
        assert_eq!(
            DisplayAspectMode::Aspect1By1.source_size(1024, 768),
            [1024.0, 768.0]
        );
        assert_eq!(
            DisplayAspectMode::Aspect1By1.source_size(1280, 1024),
            [1280.0, 1024.0]
        );
        assert_eq!(
            DisplayAspectMode::Aspect1By1.source_size(1600, 1024),
            [1600.0, 1024.0]
        );
    }

    #[test]
    fn crt_params_pack_the_retro_defaults() {
        // scan 60 | curve 30 << 7 | mask/glow/vignette bits.
        assert_eq!(
            CrtParams::default().pack(),
            60 | (30 << 7) | (1 << 14) | (1 << 15) | (1 << 16)
        );
        assert_eq!(
            CrtParams {
                scan: 250,
                curve: 0,
                mask: false,
                glow: false,
                vignette: false,
            }
            .pack(),
            100
        );
    }

    /// RetroX68K 4:3 rule (Chang, 2026-12-15): every X68000 display
    /// mode is presented as a 4:3 picture, whatever its pixel shape:
    /// 384x224 arcade windows, 512x512, 768x512 and 256x256 alike.
    #[test]
    fn four_by_three_presents_every_x68k_mode_as_4_3() {
        for (width, height) in [
            (384, 224),
            (384, 256),
            (512, 512),
            (512, 240),
            (768, 512),
            (256, 256),
            (1024, 1024),
        ] {
            assert_eq!(
                DisplayAspectMode::Aspect4By3.source_size(width, height),
                [width as f32, width as f32 * 3.0 / 4.0],
                "{width}x{height}"
            );
            assert_eq!(
                DisplayAspectMode::Aspect4By3.display_aspect_ratio(width, height),
                4.0 / 3.0,
                "{width}x{height}"
            );
        }
    }

    /// The fitted picture rectangle: fullscreen 1920x1080 centers a
    /// 1440x1080 picture with 240-pixel solid bars on both sides; a
    /// 4:3 window is filled exactly, with no bars on any side.
    #[test]
    fn fitted_extent_centers_4_3_with_side_bars_only() {
        let aspect = 4.0 / 3.0;
        assert_eq!(
            compute_color_target_extent(1920, 1080, aspect),
            (1440, 1080)
        );
        assert_eq!(
            compute_color_target_extent(2560, 1440, aspect),
            (1920, 1440)
        );
        assert_eq!(compute_color_target_extent(1280, 960, aspect), (1280, 960));
        assert_eq!(compute_color_target_extent(800, 600, aspect), (800, 600));
        assert_eq!(
            compute_color_target_extent(1600, 1200, aspect),
            (1600, 1200)
        );
        // A taller-than-4:3 output letterboxes top/bottom instead.
        assert_eq!(compute_color_target_extent(1080, 1920, aspect), (1080, 810));
    }

    /// The side bars are the Retro coffee sRGB 26, 17, 11 on every
    /// path: the linear form an sRGB swapchain encodes must round-trip
    /// back to exactly those bytes, and the present shader must return
    /// the coffee outside the fitted rectangle while keeping exactly
    /// one black return, the CRT curvature corners inside it.
    #[test]
    fn letterbox_fill_is_the_retro_coffee_on_every_path() {
        assert_eq!(LETTERBOX_FILL_SRGB, [26, 17, 11]);
        for (linear, byte) in letterbox_fill_linear().into_iter().zip(LETTERBOX_FILL_SRGB) {
            let encoded = (gui::linear_to_srgb(linear) * 255.0).round();
            assert_eq!(encoded, f32::from(byte));
        }
        let shader = include_str!("../shaders/passes/present/present.frag.slang");
        assert!(
            shader.contains("float3(26.0, 17.0, 11.0) / 255.0"),
            "present shader must fill outside the 4:3 rect with the coffee"
        );
        assert_eq!(
            shader.matches("return float4(0.0, 0.0, 0.0, 1.0);").count(),
            1,
            "only the CRT curvature corners inside the rect stay black"
        );
    }

    #[test]
    fn display_aspect_ratio_uses_corrected_source_size() {
        let ratio = DisplayAspectMode::Aspect4By3.display_aspect_ratio(1600, 1024);
        assert_eq!(ratio, 4.0 / 3.0);
    }
}
