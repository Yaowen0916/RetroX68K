//! The emulation of a session: the audio paced frame, fast forward and the
//! hard reset.

use std::time::{Duration, Instant};

use common::{info, warn};

use super::{Session, SessionExit};
use crate::{
    host::Host,
    input::KeyboardForwardingState,
    machines::{initialize_machine, sdl_host_date_time_source},
};

/// The most audio steps of one emulation frame.
const MAX_AUDIO_STEPS: usize = 40;

/// The audio sample rate as a float.
const SAMPLE_RATE: f64 = audio_engine::SAMPLE_RATE as f64;

/// Emulation speed multiplier applied while fast forward is held.
const FAST_FORWARD_FACTOR: f64 = 8.0;

/// Upper bound on the wall-clock interval used to pace a fast-forward step,
/// preventing a large burst after a host stall.
const FAST_FORWARD_MAX_ELAPSED: Duration = Duration::from_millis(100);

/// Host time one boot-warp step may spend running the guest. The
/// guest runs as fast as the host allows inside this budget, so a
/// black loading screen (Dracula: 1-2 minutes) collapses to seconds
/// while the host loop still presents and polls input.
const BOOT_WARP_STEP_BUDGET: Duration = Duration::from_millis(14);

/// Guest seconds one boot-warp step runs at most, so a very fast
/// host cannot skip past the picture appearing between checks.
const BOOT_WARP_MAX_GUEST_SECONDS: f64 = 2.0;

impl Session {
    /// Runs the emulation for one frame and ticks the text extractor.
    pub(crate) fn run_frame(&mut self, host: &mut Host) {
        self.run_emulation(host);
        self.machine.tick_text_extractor();
    }

    /// Flushes the media of the machine, creates the machine again and
    /// inserts the first image of every drive. A failed flush is logged.
    pub(super) fn hard_reset(&mut self, host: &mut Host) {
        let result = super::flush_machine_media(self.machine.as_mut());
        self.keep_flush_result(result);

        let mut machine = match initialize_machine(
            &self.config,
            audio_engine::SAMPLE_RATE as u32,
            sdl_host_date_time_source(),
        ) {
            Ok(machine) => machine,
            Err(error) => {
                warn!("Hard reset failed to re-create the machine: {error:#}");
                return;
            }
        };

        if self.config.enable_extractor {
            machine.install_text_extractor(Box::new(text_extractor::ClipboardExtractor::new()));
        }

        let mut fdd1_index = None;
        if let Some(entry) = self.fdd1_entries.first() {
            match machine.insert_floppy_from_path(0, &entry.path) {
                Ok(desc) => {
                    info!("Re-inserted FDD1: {desc} from {}", entry.path.display());
                    fdd1_index = Some(0);
                }
                Err(error) => warn!("Hard reset failed to re-insert FDD1: {error}"),
            }
        }
        let mut fdd2_index = None;
        if let Some(entry) = self.fdd2_entries.first() {
            match machine.insert_floppy_from_path(1, &entry.path) {
                Ok(desc) => {
                    info!("Re-inserted FDD2: {desc} from {}", entry.path.display());
                    fdd2_index = Some(0);
                }
                Err(error) => warn!("Hard reset failed to re-insert FDD2: {error}"),
            }
        }
        let mut cdrom_index = None;
        if let Some(entry) = self.cdrom_entries.first() {
            match machine.insert_cdrom(&entry.path) {
                Ok(desc) => {
                    info!("Re-inserted CD-ROM: {desc} from {}", entry.path.display());
                    cdrom_index = Some(0);
                }
                Err(error) => warn!("Hard reset failed to re-insert CD-ROM: {error}"),
            }
        }

        self.machine = machine;
        self.fdd1_index = fdd1_index;
        self.fdd2_index = fdd2_index;
        self.cdrom_index = cdrom_index;
        self.cpu_hz = self.machine.cpu_clock_hz();
        self.cycle_overshoot = 0;
        self.keyboard_forwarding_state = KeyboardForwardingState::new();
        self.virtual_keyboard_reset();
        host.audio_engine.reset_buffer();
        info!("Hard reset complete");
    }

    /// Starts or stops fast forward. Fast forward pauses the audio.
    pub(super) fn set_fast_forward(&mut self, enabled: bool, host: &mut Host) {
        if enabled == self.fast_forward {
            return;
        }
        self.fast_forward = enabled;
        if enabled {
            self.last_emulation_tick = Instant::now();
            host.audio_engine.pause();
            // MIDI must not burst into the module at warp rate.
            self.machine.set_midi_muted(true);
        } else {
            host.audio_engine.reset_buffer();
            host.audio_engine.resume();
            if !self.boot_warping {
                self.machine.set_midi_muted(false);
            }
        }
    }

    /// Runs the machine until the audio engine holds its target buffer, or
    /// at the fast forward rate while fast forward is held.
    fn run_emulation(&mut self, host: &mut Host) {
        if self.overlay.is_some() {
            return;
        }

        // Mouse games (After Burner II): the Xbox left stick and a
        // flight stick synthesize mouse velocity, so the plane flies
        // from the stick even though the guest only knows the mouse.
        // The larger deflection wins, so a resting second device
        // never fights the one in hand.
        if self.wants_mouse_capture() {
            let now = Instant::now();
            let dt = now
                .duration_since(self.last_stick_mouse_tick)
                .as_secs_f32()
                .min(0.05);
            self.last_stick_mouse_tick = now;
            let pad = (self.gamepad_axis_x[0], self.gamepad_axis_y[0]);
            let flight = (self.flight_axis_x, self.flight_axis_y);
            let magnitude =
                |axis: (i16, i16)| (i32::from(axis.0)).pow(2) + (i32::from(axis.1)).pow(2);
            let (x, y) = if magnitude(flight) > magnitude(pad) {
                flight
            } else {
                pad
            };
            let (dx, dy) = super::analog_mouse::stick_mouse_delta(x, y, dt);
            self.mouse_dx += dx;
            self.mouse_dy += dy;
        } else {
            self.last_stick_mouse_tick = Instant::now();
        }

        if self.mouse_captured || self.wants_mouse_capture() {
            // Keep the fractional remainder: slow stick deflections
            // move less than one count per tick and would vanish.
            let dx = self.mouse_dx.trunc();
            let dy = self.mouse_dy.trunc();
            self.mouse_dx -= dx;
            self.mouse_dy -= dy;
            self.machine.push_mouse_delta(dx as i16, dy as i16);
        }

        if self.update_boot_warp(host) {
            return;
        }

        if self.fast_forward {
            self.run_emulation_fast_forward(host);
            return;
        }

        let audio_engine = &mut host.audio_engine;
        for _ in 0..MAX_AUDIO_STEPS {
            let needed_frames = audio_engine.frames_needed() as u64;
            if needed_frames == 0 {
                break;
            }
            let raw_cycles = (needed_frames as f64 * self.cpu_hz / SAMPLE_RATE).round() as u64;

            // A previous step that overshot by more cycles than this step
            // needs pays for this step. The remainder carries over.
            if self.cycle_overshoot >= raw_cycles {
                self.cycle_overshoot -= raw_cycles;
                audio_engine.push_samples(self.machine.as_mut());
                continue;
            }

            let cycles = raw_cycles - self.cycle_overshoot;
            self.cycle_overshoot = 0;

            let ran_cycles = self.machine.run_for(cycles);
            if ran_cycles > cycles {
                self.cycle_overshoot = ran_cycles - cycles;
            }
            audio_engine.push_samples(self.machine.as_mut());

            if self.machine.shutdown_requested() {
                info!("Guest triggered system shutdown");
                self.request_exit(SessionExit::GuestShutdown);
                return;
            }
        }
    }

    /// Runs the machine at the fast forward rate for the time since the last
    /// step and drops its audio.
    fn run_emulation_fast_forward(&mut self, host: &mut Host) {
        let elapsed = self
            .last_emulation_tick
            .elapsed()
            .min(FAST_FORWARD_MAX_ELAPSED);
        self.last_emulation_tick = Instant::now();

        let target_cycles = (elapsed.as_secs_f64() * self.cpu_hz * FAST_FORWARD_FACTOR) as u64;
        let chunk_cycles =
            (audio_engine::STEP_FRAMES as f64 * self.cpu_hz / SAMPLE_RATE).round() as u64;
        if chunk_cycles == 0 {
            return;
        }

        let mut ran = 0u64;
        while ran < target_cycles {
            self.machine.run_for(chunk_cycles);
            host.audio_engine.discard_samples(self.machine.as_mut());
            ran += chunk_cycles;

            if self.machine.shutdown_requested() {
                info!("Guest triggered system shutdown");
                self.request_exit(SessionExit::GuestShutdown);
                return;
            }
        }
    }

    /// Boot warp (F2 開機加速): while armed, a black screen runs as
    /// fast as the host allows and a picture resumes normal speed.
    /// Returns true when this step was consumed by warping. Manual
    /// fast forward (Right Ctrl+F, held) always works regardless.
    fn update_boot_warp(&mut self, host: &mut Host) -> bool {
        if !self.boot_warp_armed || self.fast_forward {
            return false;
        }
        if Instant::now() >= self.boot_warp_deadline {
            self.boot_warp_armed = false;
            if self.boot_warping {
                self.stop_boot_warp(host);
            }
            return false;
        }
        if self.frame_is_black() {
            self.boot_warp_black_streak += 1;
            self.boot_warp_picture_streak = 0;
        } else {
            self.boot_warp_picture_streak += 1;
            self.boot_warp_black_streak = 0;
        }
        if !self.boot_warping && self.boot_warp_black_streak >= 2 {
            self.boot_warping = true;
            host.audio_engine.pause();
            self.machine.set_midi_muted(true);
            info!("Load accel warp: black screen, running fast (audio/MIDI muted)");
        }
        if self.boot_warping && self.boot_warp_picture_streak >= 2 {
            self.stop_boot_warp(host);
            return false;
        }
        if !self.boot_warping {
            return false;
        }
        self.run_boot_warp_step(host);
        true
    }

    fn stop_boot_warp(&mut self, host: &mut Host) {
        self.boot_warping = false;
        self.boot_warp_black_streak = 0;
        self.boot_warp_picture_streak = 0;
        host.audio_engine.reset_buffer();
        host.audio_engine.resume();
        self.machine.set_midi_muted(false);
        info!("Boot warp: picture appeared, normal speed");
    }

    /// Runs the guest at host speed for one step budget, stopping
    /// early when a picture appears.
    fn run_boot_warp_step(&mut self, host: &mut Host) {
        let chunk_cycles =
            (audio_engine::STEP_FRAMES as f64 * self.cpu_hz / SAMPLE_RATE).round() as u64;
        if chunk_cycles == 0 {
            return;
        }
        let max_cycles = (self.cpu_hz * BOOT_WARP_MAX_GUEST_SECONDS) as u64;
        let start = Instant::now();
        let mut ran = 0u64;
        let mut chunks = 0u32;
        while ran < max_cycles && start.elapsed() < BOOT_WARP_STEP_BUDGET {
            self.machine.run_for(chunk_cycles);
            host.audio_engine.discard_samples(self.machine.as_mut());
            ran += chunk_cycles;
            chunks += 1;
            if self.machine.shutdown_requested() {
                info!("Guest triggered system shutdown");
                self.request_exit(SessionExit::GuestShutdown);
                return;
            }
            // A chunk is 5 ms of guest time; check for a picture
            // every 8 chunks (40 ms guest) so the logo is not
            // warped past.
            if chunks % 8 == 0 && !self.frame_is_black() {
                self.boot_warp_picture_streak = 2;
                break;
            }
        }
    }

    /// Whether the composed frame is (nearly) all black: at least
    /// 99.5% of sampled pixels with every channel <= 8. A loading
    /// screen with a tiny progress mark still counts as black.
    fn frame_is_black(&self) -> bool {
        let (width, height) = self.machine.display_dimensions();
        let frame = self.machine.display_framebuffer();
        let pixels = (width as usize).saturating_mul(height as usize);
        if pixels == 0 || frame.len() < pixels.saturating_mul(4) {
            return false;
        }
        let mut sampled = 0u64;
        let mut dark = 0u64;
        let mut i = 0usize;
        while i < pixels {
            let base = i * 4;
            sampled += 1;
            if frame[base] <= 8 && frame[base + 1] <= 8 && frame[base + 2] <= 8 {
                dark += 1;
            }
            i += 16;
        }
        sampled > 0 && dark * 1000 >= sampled * 995
    }
}
