//! The emulation of a session: the audio paced frame, fast forward and the
//! hard reset.

use std::time::{Duration, Instant};

use common::{info, warn};

use super::{Session, SessionExit};
use crate::{
    config::LoadAccel,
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

/// How hard warp may run, by load-acceleration mode (RetroX68K F2
/// three-tier preset, Chang 2026-12-17): the efficiency tier picks
/// Auto, so Auto is the aggressive pace for low-speed PCs -- a
/// much larger host-time slice per host frame (the picture is a
/// black/loading screen, presenting at full rate buys nothing, and
/// input is still polled between slices), a shorter static-screen
/// streak before warp starts, and a shorter music-quiet wait before
/// warp may restart. Boot (high/balanced tiers) keeps the gentle
/// pace. Stop conditions are identical in both: a picture change,
/// a MIDI note-on, an idle disk behind a static screen, or a player
/// key always stops warp, checked every 20 guest-ms inside a slice.
struct WarpPace {
    /// Host time one warp step may spend running the guest.
    step_budget: Duration,
    /// Guest seconds one warp step runs at most, so a very fast
    /// host cannot skip past the picture appearing between checks.
    max_guest_seconds: f64,
    /// Static frames before a loading screen may warp.
    static_streak_required: u32,
    /// Host frames without a MIDI note-on before warp may start.
    midi_quiet_required: u32,
}

fn warp_pace(mode: LoadAccel) -> WarpPace {
    if mode == LoadAccel::Auto {
        WarpPace {
            step_budget: Duration::from_millis(48),
            max_guest_seconds: 4.0,
            static_streak_required: 6,
            midi_quiet_required: 90,
        }
    } else {
        WarpPace {
            step_budget: Duration::from_millis(14),
            max_guest_seconds: 2.0,
            static_streak_required: 15,
            midi_quiet_required: MIDI_QUIET_FRAMES_REQUIRED,
        }
    }
}

/// Guest seconds one static screen may warp while its disk stays
/// active. A static screen with an idle disk never warps at all,
/// so this only bounds a very long load behind one picture.
const STATIC_WARP_BUDGET_SECONDS: f64 = 20.0;

/// Host frames without a MIDI note-on before boot warp may start
/// (about three seconds; Auto warp uses half of this, see
/// WarpPace): music playing means the game has arrived somewhere
/// the player should hear at normal speed.
const MIDI_QUIET_FRAMES_REQUIRED: u32 = 180;

/// Host frames a static screen's disk may be idle before it counts
/// as waiting for input instead of loading (about half a second).
const DISK_IDLE_FRAMES_LIMIT: u32 = 30;

/// Host frames warp stays off after the player presses a key
/// during a warp (about three seconds).
const WARP_SUPPRESS_FRAMES: u32 = 180;

/// Whether warp is wanted this frame. Pure, so the stop conditions
/// are unit-tested: black screens warp; static screens warp only
/// with a recently active disk and inside their budget; recent
/// music or a recent player key press always wins.
fn warp_wanted(
    boot_phase: bool,
    black_streak: u32,
    static_streak: u32,
    static_cycles: u64,
    static_budget: u64,
    midi_quiet_frames: u32,
    disk_idle_frames: u32,
    suppress_frames: u32,
    pace: &WarpPace,
) -> bool {
    if suppress_frames > 0 || midi_quiet_frames < pace.midi_quiet_required {
        return false;
    }
    if black_streak >= 2 {
        return true;
    }
    // Boot phase (Auto tier, before any music/prompt): the boot
    // text screen changes constantly, so warp through picture
    // changes while the disk is recently active. A static screen
    // whose disk goes idle is a prompt and ends the phase.
    if boot_phase && disk_idle_frames <= DISK_IDLE_FRAMES_LIMIT {
        return true;
    }
    static_streak >= pace.static_streak_required
        && disk_idle_frames <= DISK_IDLE_FRAMES_LIMIT
        && static_cycles < static_budget
}

impl Session {
    /// Runs the emulation for one frame and ticks the text extractor.
    pub(crate) fn run_frame(&mut self, host: &mut Host) {
        // The persisted F11 shell volume reaches the audio engine on
        // the first frame (the host is built before the session).
        if !self.shell_volume_applied {
            self.apply_shell_volume(host);
        }
        self.tick_xf1_release();
        self.run_emulation(host);
        self.machine.tick_text_extractor();
    }

    /// Flushes the media of the machine, creates the machine again and
    /// inserts the first image of every drive. A failed flush is logged.
    pub(crate) fn hard_reset(&mut self, host: &mut Host) {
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
        // Back to Disk1/Disk2 of the shared list, as at start.
        let mut fdd2_index = None;
        if let Some(index) = super::initial_fdd2_index(&self.fdd1_entries, &self.fdd2_entries) {
            let entry = &self.fdd2_entries[index];
            match machine.insert_floppy_from_path(1, &entry.path) {
                Ok(desc) => {
                    info!("Re-inserted FDD2: {desc} from {}", entry.path.display());
                    fdd2_index = Some(index);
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
        self.boot_slot = if fdd1_index.is_some() {
            "fd1"
        } else if self.config.hdd1.is_some() {
            "hdd1"
        } else {
            "none"
        };
        self.fdd1_index = fdd1_index;
        self.fdd2_index = fdd2_index;
        self.fdd_last_index = [fdd1_index, fdd2_index];
        self.cdrom_index = cdrom_index;
        // Restart clears both pauses and any pending swap request,
        // and re-arms boot warp for the fresh boot.
        self.resume_all();
        self.swap_drive = None;
        self.swap_reason = "none";
        self.mount_bezel.highlight = None;
        self.mount_bezel.dirty = true;
        self.boot_warping = false;
        self.boot_warp_black_streak = 0;
        self.boot_warp_picture_streak = 0;
        self.boot_warp_static_streak = 0;
        self.boot_warp_static_cycles = 0;
        self.boot_warp_midi_quiet_frames = u32::MAX / 2;
        self.boot_warp_disk_idle_frames = 0;
        self.boot_warp_suppress_frames = 0;
        self.boot_warp_phase = self.config.load_accel == crate::config::LoadAccel::Auto;
        self.boot_warp_deadline = Instant::now()
            + Duration::from_secs(
                if self.config.load_accel == crate::config::LoadAccel::Auto {
                    86_400
                } else {
                    240
                },
            );
        self.cpu_hz = self.machine.cpu_clock_hz();
        self.cycle_overshoot = 0;
        self.keyboard_forwarding_state = KeyboardForwardingState::new();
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
        if self.overlay.is_some() || self.host_paused {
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

    /// Boot/load warp (F2 載入加速, default on for X68000): a PC
    /// boot does not need its slowness emulated. IPL, Human68k,
    /// driver loading and disk waits run as fast as the host
    /// allows, and warp stops the moment the game reaches a title,
    /// a music selection, or a key wait:
    /// - a picture appearing (black -> non-black) or any non-black
    ///   frame change stops warp within a few guest milliseconds;
    /// - a MIDI note-on stops warp immediately, and warp never
    ///   starts while music has played in the last few seconds, so
    ///   a theme is never muted or skipped;
    /// - a static non-black screen warps only while the disk is
    ///   active (loading text, a loading picture). A static screen
    ///   with an idle disk is a prompt waiting for a key - the
    ///   Dracula music selection is exactly that - and never warps;
    /// - a key press from the player stops warp and suppresses it
    ///   briefly.
    /// The disk-swap detector is suppressed during warp and reset
    /// when warp ends, so warp-rate retries never pop the swap
    /// window and a still-waiting guest re-triggers at normal speed.
    /// Returns true when this step was consumed by warping. Manual
    /// fast forward (Right Ctrl+F, held) always works regardless.
    fn frame_signature(&self) -> u64 {
        let (width, height) = self.machine.display_dimensions();
        let frame = self.machine.display_framebuffer();
        let pixels = (width as usize).saturating_mul(height as usize);
        let mut sig = 0xCBF29CE484222325u64;
        let mut i = 0usize;
        while i < pixels && i * 4 + 2 < frame.len() {
            let v = u64::from(frame[i * 4])
                | u64::from(frame[i * 4 + 1]) << 8
                | u64::from(frame[i * 4 + 2]) << 16;
            sig ^= v;
            sig = sig.wrapping_mul(0x100000001B3);
            i += 16;
        }
        sig
    }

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
        // Music starting stops warp at once; music recently playing
        // keeps warp from starting over a title theme.
        if self.machine.take_midi_note_on() {
            self.boot_warp_midi_quiet_frames = 0;
            self.boot_warp_phase = false;
            if self.boot_warping {
                self.stop_boot_warp(host);
                return false;
            }
        } else {
            self.boot_warp_midi_quiet_frames = self.boot_warp_midi_quiet_frames.saturating_add(1);
        }
        // Disk activity tells loading from waiting.
        let activity = self.machine.disk_activity_count();
        if activity != self.boot_warp_last_disk_activity {
            self.boot_warp_last_disk_activity = activity;
            self.boot_warp_disk_idle_frames = 0;
        } else {
            self.boot_warp_disk_idle_frames = self.boot_warp_disk_idle_frames.saturating_add(1);
        }
        self.boot_warp_suppress_frames = self.boot_warp_suppress_frames.saturating_sub(1);

        let black = self.frame_is_black();
        if black {
            self.boot_warp_black_streak += 1;
            self.boot_warp_picture_streak = 0;
        } else {
            self.boot_warp_picture_streak += 1;
            self.boot_warp_black_streak = 0;
        }
        let sig = self.frame_signature();
        if sig == self.boot_warp_frame_sig {
            self.boot_warp_static_streak += 1;
        } else {
            self.boot_warp_frame_sig = sig;
            self.boot_warp_static_streak = 0;
            self.boot_warp_static_cycles = 0;
            if self.boot_warping && !black && !self.boot_warp_phase {
                // The picture changed: a title, a selection screen
                // or new loading text. Stop and let it be seen; a
                // still-loading screen re-warps once it is static
                // with the disk active again.
                self.stop_boot_warp(host);
                return false;
            }
        }
        if self.boot_warp_phase
            && !black
            && self.boot_warp_static_streak >= 6
            && self.boot_warp_disk_idle_frames > DISK_IDLE_FRAMES_LIMIT
        {
            // Static screen, idle disk: a prompt (music selection,
            // title waiting for a key). Boot phase is over.
            self.boot_warp_phase = false;
        }
        let pace = warp_pace(self.config.load_accel);
        let want_warp = warp_wanted(
            self.boot_warp_phase,
            self.boot_warp_black_streak,
            self.boot_warp_static_streak,
            self.boot_warp_static_cycles,
            (self.cpu_hz * STATIC_WARP_BUDGET_SECONDS) as u64,
            self.boot_warp_midi_quiet_frames,
            self.boot_warp_disk_idle_frames,
            self.boot_warp_suppress_frames,
            &pace,
        );
        if !self.boot_warping && want_warp {
            self.boot_warping = true;
            host.audio_engine.pause();
            self.machine.set_midi_muted(true);
            info!("Load accel warp: boot/loading, running fast (audio/MIDI muted)");
        }
        if self.boot_warping && !want_warp {
            self.stop_boot_warp(host);
            return false;
        }
        if !self.boot_warping {
            return false;
        }
        let before = self.boot_warp_static_cycles;
        let stopped_early = self.run_boot_warp_step(host, black, &pace);
        if !black {
            // run_boot_warp_step caps at pace.max_guest_seconds.
            self.boot_warp_static_cycles = before + (self.cpu_hz * pace.max_guest_seconds) as u64;
        }
        if stopped_early {
            self.stop_boot_warp(host);
        }
        true
    }

    fn stop_boot_warp(&mut self, host: &mut Host) {
        self.boot_warping = false;
        self.boot_warp_black_streak = 0;
        self.boot_warp_picture_streak = 0;
        self.boot_warp_static_streak = 0;
        host.audio_engine.reset_buffer();
        host.audio_engine.resume();
        self.machine.set_midi_muted(false);
        // Re-arm the disk-swap detector from scratch: retries the
        // guest made at warp rate do not count.
        self.machine.reset_floppy_attention();
        info!("Boot warp: title/music/input reached, normal speed");
    }

    /// The player pressed a key (or pad button) during warp: stop
    /// and do not fight them for a few seconds.
    pub(super) fn note_user_input_during_warp(&mut self, host: &mut Host) {
        self.boot_warp_phase = false;
        if self.boot_warping {
            self.stop_boot_warp(host);
            self.boot_warp_suppress_frames = WARP_SUPPRESS_FRAMES;
        }
    }

    /// Runs the guest at host speed for one step budget. Returns
    /// whether warp must stop now: a picture appeared, the frame
    /// changed, music started, or (on a static screen) the disk
    /// went idle, which means the guest is waiting for input.
    fn run_boot_warp_step(
        &mut self,
        host: &mut Host,
        black_at_start: bool,
        pace: &WarpPace,
    ) -> bool {
        let chunk_cycles =
            (audio_engine::STEP_FRAMES as f64 * self.cpu_hz / SAMPLE_RATE).round() as u64;
        if chunk_cycles == 0 {
            return false;
        }
        let max_cycles = (self.cpu_hz * pace.max_guest_seconds) as u64;
        let start = Instant::now();
        let start_sig = self.frame_signature();
        let mut last_activity = self.machine.disk_activity_count();
        let mut idle_cycles = 0u64;
        let mut ran = 0u64;
        let mut chunks = 0u32;
        while ran < max_cycles && start.elapsed() < pace.step_budget {
            self.machine.run_for(chunk_cycles);
            host.audio_engine.discard_samples(self.machine.as_mut());
            ran += chunk_cycles;
            chunks += 1;
            if self.machine.shutdown_requested() {
                info!("Guest triggered system shutdown");
                self.request_exit(SessionExit::GuestShutdown);
                return true;
            }
            // A chunk is 5 ms of guest time; check every 4 chunks
            // (20 ms guest) so a title or music selection is never
            // warped past.
            if chunks % 4 != 0 {
                continue;
            }
            if self.machine.take_midi_note_on() {
                self.boot_warp_midi_quiet_frames = 0;
                return true;
            }
            let black = self.frame_is_black();
            if black_at_start && !black {
                self.boot_warp_picture_streak = 2;
                return true;
            }
            if !black && !self.boot_warp_phase && self.frame_signature() != start_sig {
                return true;
            }
            if !black_at_start {
                let activity = self.machine.disk_activity_count();
                if activity != last_activity {
                    last_activity = activity;
                    idle_cycles = 0;
                } else {
                    idle_cycles += chunk_cycles * 4;
                    if idle_cycles > self.cpu_hz as u64 {
                        // One guest second of static screen with an
                        // idle disk: waiting for a key.
                        return true;
                    }
                }
            }
        }
        false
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

#[cfg(test)]
mod warp_tests {
    use super::{warp_pace, warp_wanted};
    use crate::config::LoadAccel;

    const BUDGET: u64 = 200_000_000;
    const QUIET: u32 = 10_000;

    fn boot() -> super::WarpPace {
        warp_pace(LoadAccel::Boot)
    }

    #[test]
    fn auto_warp_pace_is_the_aggressive_efficiency_tier() {
        let auto = warp_pace(LoadAccel::Auto);
        let boot = boot();
        // Bigger host slice, sooner start: fastest boot on slow PCs.
        assert!(auto.step_budget > boot.step_budget);
        assert!(auto.max_guest_seconds > boot.max_guest_seconds);
        assert!(auto.static_streak_required < boot.static_streak_required);
        assert!(auto.midi_quiet_required < boot.midi_quiet_required);
        // A static loading screen warps sooner under Auto...
        assert!(warp_wanted(false, 0, 6, 0, BUDGET, QUIET, 0, 0, &auto));
        assert!(!warp_wanted(false, 0, 6, 0, BUDGET, QUIET, 0, 0, &boot));
        // ...but the stop conditions are identical: idle disk
        // (waiting for a key), recent music and player input win.
        assert!(!warp_wanted(
            false, 0, 10_000, 0, BUDGET, QUIET, 31, 0, &auto
        ));
        assert!(!warp_wanted(false, 100, 100, 0, BUDGET, 89, 0, 0, &auto));
        assert!(warp_wanted(false, 100, 0, 0, BUDGET, 90, 0, 0, &auto));
        assert!(!warp_wanted(false, 100, 100, 0, BUDGET, QUIET, 0, 1, &auto));
    }

    #[test]
    fn boot_phase_warps_through_changing_text_screen() {
        let auto = warp_pace(LoadAccel::Auto);
        // Changing non-black boot text, disk recently active: warp.
        assert!(warp_wanted(true, 0, 0, 0, BUDGET, QUIET, 0, 0, &auto));
        assert!(warp_wanted(true, 0, 0, 0, BUDGET, QUIET, 30, 0, &auto));
        // Disk idle behind the screen: prompt, no warp.
        assert!(!warp_wanted(true, 0, 0, 0, BUDGET, QUIET, 31, 0, &auto));
        // Recent music / player key still win in boot phase.
        assert!(!warp_wanted(true, 0, 0, 0, BUDGET, 89, 0, 0, &auto));
        assert!(!warp_wanted(true, 0, 0, 0, BUDGET, QUIET, 0, 1, &auto));
    }

    #[test]
    fn black_boot_screen_warps() {
        assert!(warp_wanted(
            false,
            2,
            0,
            0,
            BUDGET,
            QUIET,
            10_000,
            0,
            &boot()
        ));
        assert!(
            !warp_wanted(false, 1, 0, 0, BUDGET, QUIET, 0, 0, &boot()),
            "hysteresis"
        );
    }

    #[test]
    fn static_loading_text_warps_only_while_the_disk_is_active() {
        // Human68k driver text, disk busy: warp.
        assert!(warp_wanted(false, 0, 15, 0, BUDGET, QUIET, 0, 0, &boot()));
        // The same static text with an idle disk is a prompt
        // waiting for a key (music selection): never warp, however
        // long it sits there.
        assert!(!warp_wanted(
            false,
            0,
            10_000,
            0,
            BUDGET,
            QUIET,
            31,
            0,
            &boot()
        ));
        // Budget spent behind one picture: stop.
        assert!(!warp_wanted(
            false,
            0,
            15,
            BUDGET,
            BUDGET,
            QUIET,
            0,
            0,
            &boot()
        ));
    }

    #[test]
    fn music_and_player_input_always_stop_warp() {
        // A note-on just played: no warp even on a black screen.
        assert!(!warp_wanted(false, 100, 100, 0, BUDGET, 0, 0, 0, &boot()));
        assert!(!warp_wanted(false, 100, 100, 0, BUDGET, 179, 0, 0, &boot()));
        assert!(warp_wanted(false, 100, 0, 0, BUDGET, 180, 0, 0, &boot()));
        // The player pressed a key during warp: suppressed.
        assert!(!warp_wanted(
            false,
            100,
            100,
            0,
            BUDGET,
            QUIET,
            0,
            1,
            &boot()
        ));
    }
}
