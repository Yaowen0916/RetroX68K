//! The display settings of a session and the frame of its machine.

use common::{LineDoubling, info};
use machine_factory::config::settings::{LINE_DOUBLING_KEY, find_setting};
use sdl3_backend::{CrtParams, RenderInstructions};

use super::{Session, catch_panic};
use crate::{
    config::{EmulatorConfig, ScalingMode},
    host::{Host, graphics_scaling},
    on_off,
};

/// The number of composite artifact phases.
const COMPOSITE_PHASE_COUNT: u32 = 4;

/// Whether the machine of `config` reads the line doubling setting.
pub(super) fn reads_line_doubling(config: &EmulatorConfig) -> bool {
    let model = config.model();
    find_setting(LINE_DOUBLING_KEY)
        .is_some_and(|setting| setting.is_read_by(model.target(), model.name()))
}

/// The line doubling mode after `line_doubling`: auto, on, off and auto again.
fn next_line_doubling(line_doubling: LineDoubling) -> LineDoubling {
    match line_doubling {
        LineDoubling::Auto => LineDoubling::On,
        LineDoubling::On => LineDoubling::Off,
        LineDoubling::Off => LineDoubling::Auto,
    }
}

/// Crops symmetric pure-black border columns and rows from a frame,
/// returning `(offset_x, offset_y, width, height)` of the active
/// picture. Conservative on purpose, so ordinary scenes never jump:
/// a border counts only when both sides are pure black for the whole
/// frame, near-equal (within 2 px), at least 4 px and at most an
/// eighth of the frame on each side, and the remaining picture is not
/// itself all black. Content touching an edge (1UP / HIGH SCORE at
/// the very top) keeps that axis uncropped, so nothing is cut off.
fn black_border_crop(frame: &[u8], width: u32, height: u32) -> (u32, u32, u32, u32) {
    let full = (0, 0, width, height);
    if width < 64 || height < 64 || frame.len() < (width * height * 4) as usize {
        return full;
    }
    let black = |x: u32, y: u32| {
        let i = ((y * width + x) * 4) as usize;
        frame[i] == 0 && frame[i + 1] == 0 && frame[i + 2] == 0
    };
    let column_black = |x: u32| (0..height).all(|y| black(x, y));
    let row_black = |y: u32| (0..width).all(|x| black(x, y));
    let left = (0..width).take_while(|&x| column_black(x)).count() as u32;
    let right = (0..width)
        .take_while(|&i| column_black(width - 1 - i))
        .count() as u32;
    let top = (0..height).take_while(|&y| row_black(y)).count() as u32;
    let bottom = (0..height)
        .take_while(|&i| row_black(height - 1 - i))
        .count() as u32;
    let symmetric = |a: u32, b: u32, limit: u32| {
        a >= 4 && b >= 4 && a <= limit && b <= limit && a.abs_diff(b) <= 2
    };
    let (crop_x, crop_w) = if symmetric(left, right, width / 8) {
        let side = left.min(right);
        (side, width - 2 * side)
    } else {
        (0, width)
    };
    let (crop_y, crop_h) = if symmetric(top, bottom, height / 8) {
        let side = top.min(bottom);
        (side, height - 2 * side)
    } else {
        (0, height)
    };
    if crop_x == 0 && crop_y == 0 {
        return full;
    }
    // Never crop an all-black (or near-empty) frame: a fade or a
    // loading screen must keep the full geometry.
    let any_content = (crop_y..crop_y + crop_h)
        .step_by(4)
        .any(|y| (crop_x..crop_x + crop_w).step_by(4).any(|x| !black(x, y)));
    if any_content {
        (crop_x, crop_y, crop_w, crop_h)
    } else {
        full
    }
}

impl Session {
    /// The frame of the machine for the graphics engine, or the message of a
    /// panic while reading it.
    pub(crate) fn render_instructions(&self) -> Result<RenderInstructions<'_>, String> {
        let machine = self.machine.as_ref();
        let (frame_width, frame_height) = catch_panic(|| machine.display_dimensions())?;
        let framebuffer = catch_panic(|| machine.display_framebuffer())?;
        // RetroX68K (Chang, 2026-12-15): the window is already 4:3, so
        // black border columns/rows inside the frame (an arcade port
        // drawing a narrower active picture centered in its CRTC
        // geometry, e.g. Detana TwinBee) must not leave black bars
        // inside the window. Crop symmetric pure-black borders and let
        // the present layer fill the whole 4:3 client area.
        let (offset_x, offset_y, width, height) =
            black_border_crop(framebuffer, frame_width, frame_height);
        Ok(RenderInstructions {
            framebuffer,
            width,
            height,
            stride: frame_width,
            offset_x,
            offset_y,
            crt: self.crt_enabled,
            crt_params: CrtParams {
                scan: self.config.crt_scan,
                curve: self.config.crt_curve,
                mask: self.config.crt_mask,
                glow: self.config.crt_glow,
                vignette: self.config.crt_vignette,
            },
            composite: self.config.target.has_composite_video(),
            composite_phase: self.composite_phase,
        })
    }

    /// Switches the CRT effect on or off.
    pub(super) fn toggle_crt(&mut self) {
        self.crt_enabled = !self.crt_enabled;
        info!("CRT effect set to {}", on_off(self.crt_enabled));
    }

    /// Selects the next composite artifact phase.
    pub(super) fn cycle_composite_phase(&mut self) {
        self.composite_phase = (self.composite_phase + 1) % COMPOSITE_PHASE_COUNT;
        info!("Composite artifact phase set to {}", self.composite_phase);
    }

    /// Selects the next line doubling mode on the machine. The session
    /// configuration keeps the mode for the machine of a hard reset.
    pub(super) fn cycle_line_doubling(&mut self) {
        self.config.line_doubling = next_line_doubling(self.config.line_doubling);
        self.machine.set_line_doubling(self.config.line_doubling);
        info!("Line doubling set to {}", self.config.line_doubling);
    }

    /// Selects the next scaling method of the native texture.
    pub(super) fn toggle_scaling(&mut self, host: &mut Host) {
        self.scaling = match self.scaling {
            ScalingMode::Nearest => ScalingMode::Bilinear,
            ScalingMode::Bilinear => ScalingMode::Pixelart,
            ScalingMode::Pixelart => ScalingMode::Nearest,
        };
        host.graphics_engine
            .set_scaling(graphics_scaling(self.scaling));
        info!("Scaling set to {}", self.scaling);
    }
}

#[cfg(test)]
mod tests {
    use common::LineDoubling;
    use machine_factory::config::settings::{Families, compiled_model_names};

    use super::{black_border_crop, next_line_doubling, reads_line_doubling};
    use crate::{
        config::EmulatorConfig,
        session::test_support::{CallLog, FakeMachine, fake_machine, session_with},
    };

    #[test]
    fn line_doubling_cycles_from_auto_to_on_to_off_and_back_to_auto() {
        assert_eq!(next_line_doubling(LineDoubling::Auto), LineDoubling::On);
        assert_eq!(next_line_doubling(LineDoubling::On), LineDoubling::Off);
        assert_eq!(next_line_doubling(LineDoubling::Off), LineDoubling::Auto);
    }

    #[test]
    fn cycling_the_line_doubling_sets_the_machine_and_the_configuration_of_a_hard_reset() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));
        assert_eq!(session.config.line_doubling, LineDoubling::Auto);

        session.cycle_line_doubling();
        assert_eq!(session.config.line_doubling, LineDoubling::On);
        session.cycle_line_doubling();
        assert_eq!(session.config.line_doubling, LineDoubling::Off);
        session.cycle_line_doubling();
        assert_eq!(session.config.line_doubling, LineDoubling::Auto);

        assert_eq!(
            *log.borrow(),
            [
                "line doubling on",
                "line doubling off",
                "line doubling auto"
            ]
        );
    }

    #[test]
    fn only_the_pc98_and_the_pc88va_models_read_the_line_doubling() {
        let families = Families::PC98.with(Families::PC88VA);
        for name in compiled_model_names() {
            let config = EmulatorConfig::for_model(name.parse().expect("the model is compiled"));
            assert_eq!(
                reads_line_doubling(&config),
                families.contains_target(config.target),
                "{name}"
            );
        }
    }

    #[test]
    fn reading_the_frame_reports_a_panic() {
        let log = CallLog::default();
        let session = session_with(fake_machine(&log));
        let instructions = session.render_instructions().unwrap();
        assert_eq!((instructions.width, instructions.height), (2, 1));
        assert_eq!(instructions.framebuffer.len(), 8);

        let broken = session_with(FakeMachine {
            panic_on_framebuffer: true,
            ..fake_machine(&log)
        });
        assert_eq!(
            broken.render_instructions().err(),
            Some("the frame is unreadable".to_owned())
        );
    }

    fn frame_with_borders(
        width: u32,
        height: u32,
        left: u32,
        right: u32,
        top: u32,
        bottom: u32,
    ) -> Vec<u8> {
        let mut frame = vec![0u8; (width * height * 4) as usize];
        for y in top..height - bottom {
            for x in left..width - right {
                let i = ((y * width + x) * 4) as usize;
                frame[i + 2] = 200;
                frame[i + 3] = 255;
            }
        }
        frame
    }

    #[test]
    fn symmetric_black_borders_crop_to_the_active_picture() {
        // Detana TwinBee shape: 320-wide geometry, ~286-wide picture.
        let frame = frame_with_borders(320, 240, 17, 17, 0, 0);
        assert_eq!(black_border_crop(&frame, 320, 240), (17, 0, 286, 240));
        // Top/bottom borders crop the same way.
        let frame = frame_with_borders(320, 240, 0, 0, 12, 12);
        assert_eq!(black_border_crop(&frame, 320, 240), (0, 12, 320, 216));
    }

    #[test]
    fn content_touching_an_edge_is_never_cropped() {
        // 1UP at the very top: no row crop; full-width picture: no crop.
        let frame = frame_with_borders(320, 240, 0, 0, 0, 0);
        assert_eq!(black_border_crop(&frame, 320, 240), (0, 0, 320, 240));
        // One-sided black (a dark scene edge) is not a border.
        let frame = frame_with_borders(320, 240, 20, 0, 0, 0);
        assert_eq!(black_border_crop(&frame, 320, 240), (0, 0, 320, 240));
        // Borders wider than an eighth are scene, not overscan.
        let frame = frame_with_borders(320, 240, 60, 60, 0, 0);
        assert_eq!(black_border_crop(&frame, 320, 240), (0, 0, 320, 240));
        // All-black frame keeps full geometry.
        let frame = vec![0u8; 320 * 240 * 4];
        assert_eq!(black_border_crop(&frame, 320, 240), (0, 0, 320, 240));
    }
}
