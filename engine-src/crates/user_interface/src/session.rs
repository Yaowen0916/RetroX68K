//! One running game: the machine, its media, its input state and its
//! overlay.

mod analog_mouse;
mod display;
mod emulation;
mod input_events;
mod media;
mod mount_bezel;
mod overlay;
mod panic_guard;
mod removable_media;
mod snapshot;
#[cfg(test)]
mod test_support;

use std::{result, time::Instant};

use common::{Error, FlushError, JoystickState, Machine, StringError, error, info, warn};
use save_state::MachineStateBlob;
use sdl3_backend::DisplayAspectMode;

pub(crate) use self::panic_guard::catch_panic;
use self::{mount_bezel::MountBezel, overlay::SessionOverlay};
use crate::{
    Result,
    config::{AspectMode, Backend, EmulatorConfig, LoadAccel, ScalingMode, WindowMode},
    gui_host::run_pending_passes,
    host::{Host, graphics_display_aspect_mode, wants_large_native_target},
    input::{KeyOverrides, KeyboardForwardingState},
    machines::{initialize_machine, sdl_host_date_time_source},
    media_dialog::ImageEntry,
    shell_overlay::ShellPersisted,
};

/// The reason a session ends.
#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) enum SessionExit {
    /// The user pressed Right Ctrl + Esc.
    UserExit,
    /// The guest requested a system shutdown.
    GuestShutdown,
    /// Emulator code panicked.
    Panic {
        /// The message of the panic.
        message: String,
    },
}

/// One running game.
pub(crate) struct Session {
    /// The configuration of the game.
    config: EmulatorConfig,
    /// The emulated machine.
    machine: Box<dyn Machine>,
    /// The single in-memory runtime snapshot.
    runtime_snapshot: Option<MachineStateBlob>,
    /// The speed of the CPU on cycles per second.
    cpu_hz: f64,
    /// Tracks CPU cycle overshoot from previous audio steps for precise timing.
    cycle_overshoot: u64,
    /// Accumulated mouse X delta since last frame sync (sub-pixel).
    mouse_dx: f32,
    /// Accumulated mouse Y delta since last frame sync (sub-pixel).
    mouse_dy: f32,
    /// Whether the left mouse button is held.
    mouse_left: bool,
    /// Whether the right mouse button is held.
    mouse_right: bool,
    /// Whether the middle mouse button is held.
    mouse_middle: bool,
    /// Mouse buttons held from the gamepad / flight stick in a mouse
    /// game (A or RT = left, B or RB = right; flight stick trigger
    /// = left, grip button = right). ORed with the physical mouse.
    pad_mouse_left: bool,
    /// See `pad_mouse_left`.
    pad_mouse_right: bool,
    /// Flight stick X/Y deflection (-32768..=32767), 0 when absent.
    flight_axis_x: i16,
    /// See `flight_axis_x`.
    flight_axis_y: i16,
    /// Last instant analog-stick mouse velocity was integrated.
    last_stick_mouse_tick: Instant,
    /// Whether relative mouse mode is active (Right Ctrl + M toggles).
    mouse_captured: bool,
    /// The user released the mouse with Right Ctrl + M on purpose.
    /// Auto-capture (mouse games) must not fight that choice when the
    /// window regains focus; clicking the game area or Right Ctrl + M
    /// captures again and clears this.
    mouse_capture_released_by_user: bool,
    /// Joystick directions and triggers per player slot (0 = 1P, 1 = 2P).
    gamepad_buttons: [JoystickState; 2],
    /// Left analog stick X position per player slot (-32768..=32767).
    gamepad_axis_x: [i16; 2],
    /// Left analog stick Y position per player slot (-32768..=32767).
    gamepad_axis_y: [i16; 2],
    /// Joystick state from the keyboard fallback (used when no gamepad is connected).
    keyboard_joystick: JoystickState,
    /// Per-scancode native key-code overrides from `key.*` config bindings.
    key_overrides: KeyOverrides,
    /// The keys held on the machine keyboard and the pending key actions.
    keyboard_forwarding_state: KeyboardForwardingState,
    /// Floppy disk image entries for drive 1.
    fdd1_entries: Vec<ImageEntry>,
    /// Current index into fdd1_entries, or `None` if no floppy is loaded.
    fdd1_index: Option<usize>,
    /// Floppy disk image entries for drive 2.
    fdd2_entries: Vec<ImageEntry>,
    /// Current index into fdd2_entries, or `None` if no floppy is loaded.
    fdd2_index: Option<usize>,
    /// The last index loaded in each floppy drive. Ejecting (by the
    /// player or the guest) remembers the position, so "next disk"
    /// continues with the following entry of the shared list instead
    /// of restarting at Disk1.
    fdd_last_index: [Option<usize>; 2],
    /// CD-ROM disc image entries.
    cdrom_entries: Vec<ImageEntry>,
    /// Current index into cdrom_entries, or `None` if no disc is loaded.
    cdrom_index: Option<usize>,
    /// The open overlay over the paused game. It is the root of the pass of
    /// the session, run with `run`.
    overlay: Option<SessionOverlay>,
    /// The disk-swap panel in the right fullscreen side bar. It is
    /// the fallback swap surface when the GUI cannot draw the F11
    /// shell DISK page, which is where a needed swap pops up now.
    mount_bezel: MountBezel,
    /// Whether the CRT effect is enabled.
    crt_enabled: bool,
    /// Composite subcarrier phase select (0..3), cycled with Right Ctrl + P. It
    /// swaps the PC-6001 artifact-color pair of the composite video.
    composite_phase: u32,
    /// Scaling method of the native texture.
    scaling: ScalingMode,
    /// Whether fast forward is currently active (held).
    fast_forward: bool,
    /// Boot warp armed (`--boot-warp on`): black screens during the
    /// first minutes run as fast as the host allows.
    boot_warp_armed: bool,
    /// LoadAccel::Manual: holding Tab fast-forwards (MIDI muted).
    tab_fast_forward: bool,
    /// A Ctrl+Tab shell press is still held: its Tab release is
    /// swallowed instead of reaching the guest.
    shell_tab_held: bool,
    /// Boot warp is currently running (screen black).
    boot_warping: bool,
    /// When boot warp stops arming (start + a few minutes).
    boot_warp_deadline: Instant,
    /// Consecutive black / non-black frame checks (hysteresis).
    boot_warp_black_streak: u32,
    boot_warp_picture_streak: u32,
    /// Static-frame boot warp (Human68k HDD boot text screen is not
    /// black): signature of the last frame, how long it has been
    /// unchanged, and guest cycles warped while static (budgeted so
    /// a prompt/title is never warped forever).
    boot_warp_frame_sig: u64,
    boot_warp_static_streak: u32,
    boot_warp_static_cycles: u64,
    /// Frames since the last MIDI note-on. Warp never starts while
    /// music is playing (it would mute and skip the theme).
    boot_warp_midi_quiet_frames: u32,
    /// The disk-activity count at the last warp check, and how many
    /// consecutive frames it has not moved. A static screen with an
    /// idle disk is a prompt waiting for a key: no warp.
    boot_warp_last_disk_activity: u64,
    boot_warp_disk_idle_frames: u32,
    /// Frames warp stays suppressed after the player presses a key
    /// during a warp (they are interacting; do not fight them).
    boot_warp_suppress_frames: u32,
    /// Auto tier boot phase: from power-on until the first MIDI
    /// note-on, player key, or static screen with an idle disk
    /// (a prompt). During it, picture changes do not stop warp:
    /// the IPL/Human68k text boot screen changes every line, and
    /// stopping on each change left boot speed unchanged on real
    /// hardware (Chang 2026-12-17) while MIDI-dump loading, a
    /// black/static screen, halved. Prompts stay protected by
    /// the static+idle-disk stop.
    boot_warp_phase: bool,
    /// Wall-clock instant of the last fast-forward emulation step, used to pace
    /// emulation at a fixed multiple of real time.
    last_emulation_tick: Instant,
    /// The reason the session ends, once one is known.
    exit: Option<SessionExit>,
    /// Whether the media of the machine were flushed.
    media_flushed: bool,
    /// The failed writes of the flushes before a media swap, an eject and a
    /// hard reset. The flush at the end of the session reports them too.
    earlier_flush_errors: Vec<FlushError>,
    /// The mount-window IPC server, when the launch asked for one
    /// (`--ipc-port-file`). Its socket threads only queue commands;
    /// `poll_ipc` executes them on this loop.
    ipc: Option<crate::ipc::IpcServer>,
    /// The slot the machine booted from, as the IPC status reports it:
    /// `fd1` when a floppy was in FDD1 at start, else `hdd1` when a
    /// hard disk image was configured, else `none`. Human68k drive
    /// letters follow the boot device, so the mount window predicts
    /// them from this.
    boot_slot: &'static str,
    /// How often the mount window was asked to show itself (the
    /// fallback path: no GUI for the shell and no side bar for the
    /// panel). Reported in the IPC status; the mount child shows
    /// itself when it changes.
    mount_show_requests: u64,
    /// Effective host pause (manual or automatic): guest stepping
    /// stops, media are flushed and MIDI is panicked. P remains the
    /// game's own key. Always `manual_paused || auto_paused`.
    host_paused: bool,
    /// The player paused (mount window / bezel pause button).
    manual_paused: bool,
    /// The swap window auto-paused because the guest is waiting for
    /// another disk. `resume-auto`, minimizing the window, or a
    /// successful next-disk swap clears only this; a manual pause
    /// is never converted into an automatic one.
    auto_paused: bool,
    /// How many times the fallback swap surface auto-popped (the
    /// F11 shell DISK page handles the normal case and does not
    /// count here). Reported in the IPC status; the launcher
    /// window shows itself when it changes.
    swap_requests: u64,
    /// The drive whose swap prompt the F11 shell DISK page should
    /// open for, set by the floppy-attention handler and taken by
    /// `poll_floppy_attention`, which owns the host.
    pending_shell_disk: Option<usize>,
    /// The drive of the latest auto-pop, or `None` before the first.
    swap_drive: Option<usize>,
    /// Why the latest auto-pop happened (`none` before the first).
    swap_reason: &'static str,
    /// IPC/bezel restart asked; the shell runs `hard_reset` after
    /// `poll_ipc`.
    restart_requested: bool,
    /// The persisted F11 shell values (SOUND / CONTROL), loaded from
    /// `retrox68k-shell.ini` beside the engine executable at start and
    /// written back when the shell changes them.
    shell_persisted: ShellPersisted,
    /// Whether the persisted shell volume has reached the audio engine
    /// (the host owns it, so the first frame applies it).
    shell_volume_applied: bool,
    /// Frames until a shell-sent XF1 key is released on the guest
    /// keyboard (a short hold, like a real tap), 0 when none is held.
    xf1_release_frames: u32,
}

impl Drop for Session {
    fn drop(&mut self) {
        if !self.media_flushed {
            let _ = self.flush_media();
        }
    }
}

/// Runs one flush of the machine and logs its error or its panic. A panic
/// becomes an error of the flush.
fn flush_guarded(
    what: &str,
    flush: impl FnOnce() -> result::Result<(), FlushError>,
) -> result::Result<(), FlushError> {
    let result = catch_panic(flush).unwrap_or_else(|message| {
        Err(FlushError::new(format!(
            "the flush of the {what} panicked: {message}"
        )))
    });
    if let Err(error) = &result {
        for message in &error.messages {
            error!("Flushing the {what} failed: {message}");
        }
    }
    result
}

/// Writes the printer output, the cartridges, the floppy disks and the hard
/// disks of `machine` back. Each flush runs under its own guard. Returns the
/// errors of every flush that failed or panicked.
pub(super) fn flush_machine_media(machine: &mut dyn Machine) -> result::Result<(), FlushError> {
    let printer = flush_guarded("printer", || machine.flush_printer());
    let cartridges = flush_guarded("cartridges", || machine.flush_cartridges());
    let floppies = flush_guarded("floppy disks", || machine.flush_floppies());
    let hard_disks = flush_guarded("hard disks", || machine.flush_hdds());
    FlushError::combine([printer, cartridges, floppies, hard_disks])
}

/// The index FD2 starts on. When both drives carry the same list
/// (the launcher's shared disk list), FD2 starts on the second disk
/// so Disk1+Disk2 are mounted together, and a one-disk list leaves
/// FD2 empty rather than double-mounting. Different lists keep the
/// old behaviour: each drive starts on its first entry.
pub(super) fn initial_fdd2_index(
    fdd1_entries: &[ImageEntry],
    fdd2_entries: &[ImageEntry],
) -> Option<usize> {
    if fdd2_entries.is_empty() {
        return None;
    }
    let same_list = fdd1_entries.len() == fdd2_entries.len()
        && fdd1_entries
            .iter()
            .zip(fdd2_entries)
            .all(|(a, b)| a.path == b.path);
    if same_list {
        (fdd2_entries.len() > 1).then_some(1)
    } else {
        Some(0)
    }
}

/// The path of the F11 shell settings file, beside the engine
/// executable (`engines\retrox68k-shell.ini` in a RetroX68K install).
pub(super) fn shell_ini_path() -> Option<std::path::PathBuf> {
    std::env::current_exe()
        .ok()?
        .parent()
        .map(|dir| dir.join("retrox68k-shell.ini"))
}

/// Loads the persisted F11 shell values; a missing or unreadable file
/// keeps the defaults (volume 100, deadzone 50%, fallback on).
fn load_shell_persisted() -> ShellPersisted {
    shell_ini_path()
        .and_then(|path| std::fs::read_to_string(path).ok())
        .map(|text| ShellPersisted::parse(&text))
        .unwrap_or_default()
}

impl Session {
    /// Creates the machine of `config` and inserts the first image of every
    /// drive. `backend` decides whether the CRT effect is available.
    pub(crate) fn new(
        config: EmulatorConfig,
        key_overrides: KeyOverrides,
        backend: Backend,
        ipc_options: Option<&crate::ipc::IpcOptions>,
    ) -> Result<Self> {
        let fdd1_entries: Vec<ImageEntry> =
            config.fdd1.iter().cloned().map(ImageEntry::new).collect();
        let fdd2_entries: Vec<ImageEntry> =
            config.fdd2.iter().cloned().map(ImageEntry::new).collect();
        let cdrom_entries: Vec<ImageEntry> =
            config.cdrom.iter().cloned().map(ImageEntry::new).collect();

        let mut machine = initialize_machine(
            &config,
            audio_engine::SAMPLE_RATE as u32,
            sdl_host_date_time_source(),
        )?;

        if config.enable_extractor {
            machine.install_text_extractor(Box::new(text_extractor::ClipboardExtractor::new()));
            info!("Text extractor enabled (clipboard sink)");
        }

        let mut fdd1_index = None;
        if let Some(entry) = fdd1_entries.first() {
            match machine.insert_floppy_from_path(0, &entry.path) {
                Ok(desc) => {
                    info!("Inserted FDD1: {desc} from {}", entry.path.display());
                    fdd1_index = Some(0);
                }
                Err(e) => return Err(Error::from(StringError(e))),
            }
        }
        // One shared, naturally sorted list for both drives (the
        // launcher passes it as --fdd1 and --fdd2): FD1 starts on
        // Disk1 and FD2 on Disk2, never the same disk in both. A
        // one-disk shared list leaves FD2 empty.
        let fdd2_initial = initial_fdd2_index(&fdd1_entries, &fdd2_entries);
        let mut fdd2_index = None;
        if let Some(index) = fdd2_initial {
            let entry = &fdd2_entries[index];
            match machine.insert_floppy_from_path(1, &entry.path) {
                Ok(desc) => {
                    info!("Inserted FDD2: {desc} from {}", entry.path.display());
                    fdd2_index = Some(index);
                }
                Err(e) => return Err(Error::from(StringError(e))),
            }
        }
        let mut cdrom_index = None;
        if let Some(entry) = cdrom_entries.first() {
            match machine.insert_cdrom(&entry.path) {
                Ok(desc) => {
                    info!("Inserted CD-ROM: {desc} from {}", entry.path.display());
                    cdrom_index = Some(0);
                }
                Err(e) => return Err(Error::from(StringError(e))),
            }
        }

        let cpu_hz = machine.cpu_clock_hz();

        let boot_slot = if fdd1_index.is_some() {
            "fd1"
        } else if config.hdd1.is_some() {
            "hdd1"
        } else {
            "none"
        };
        // Start IPC only after the initial media are in, so the first
        // status the mount window reads is already the true one. A
        // failed bind warns and the game runs without the channel.
        let ipc = ipc_options.and_then(crate::ipc::start);

        let mut session = Self {
            machine,
            runtime_snapshot: None,
            cpu_hz,
            cycle_overshoot: 0,
            mouse_dx: 0.0,
            mouse_dy: 0.0,
            mouse_left: false,
            mouse_right: false,
            mouse_middle: false,
            pad_mouse_left: false,
            pad_mouse_right: false,
            flight_axis_x: 0,
            flight_axis_y: 0,
            last_stick_mouse_tick: Instant::now(),
            mouse_captured: false,
            mouse_capture_released_by_user: false,
            gamepad_buttons: [JoystickState::default(); 2],
            gamepad_axis_x: [0, 0],
            gamepad_axis_y: [0, 0],
            keyboard_joystick: JoystickState::default(),
            key_overrides,
            keyboard_forwarding_state: KeyboardForwardingState::new(),
            fdd1_entries,
            fdd1_index,
            fdd2_entries,
            fdd2_index,
            fdd_last_index: [fdd1_index, fdd2_index],
            cdrom_entries,
            cdrom_index,
            overlay: None,
            mount_bezel: MountBezel::new(),
            crt_enabled: config.crt && backend == Backend::Modern,
            composite_phase: config.pc60_composite_phase,
            scaling: config.scaling,
            fast_forward: false,
            boot_warp_armed: matches!(config.load_accel, LoadAccel::Auto | LoadAccel::Boot)
                || config.boot_warp,
            tab_fast_forward: config.load_accel == LoadAccel::Manual,
            shell_tab_held: false,
            boot_warping: false,
            boot_warp_deadline: Instant::now()
                + std::time::Duration::from_secs(if config.load_accel == LoadAccel::Auto {
                    86_400
                } else {
                    240
                }),
            boot_warp_black_streak: 0,
            boot_warp_picture_streak: 0,
            boot_warp_frame_sig: 0,
            boot_warp_static_streak: 0,
            boot_warp_static_cycles: 0,
            boot_warp_midi_quiet_frames: u32::MAX / 2,
            boot_warp_last_disk_activity: 0,
            boot_warp_disk_idle_frames: 0,
            boot_warp_suppress_frames: 0,
            boot_warp_phase: config.load_accel == LoadAccel::Auto,
            last_emulation_tick: Instant::now(),
            exit: None,
            media_flushed: false,
            earlier_flush_errors: Vec::new(),
            ipc,
            boot_slot,
            mount_show_requests: 0,
            host_paused: false,
            manual_paused: false,
            auto_paused: false,
            swap_requests: 0,
            pending_shell_disk: None,
            swap_drive: None,
            swap_reason: "none",
            restart_requested: false,
            shell_persisted: load_shell_persisted(),
            shell_volume_applied: false,
            xf1_release_frames: 0,
            config,
        };
        // Seed the IPC status snapshot before the first frame so the
        // mount window connects instantly during HDD boot.
        let status = session.execute_ipc("status");
        if let Some(server) = session.ipc.as_ref() {
            server.set_status_snapshot(status);
        }
        Ok(session)
    }

    /// Writes the printer output, the cartridges, the floppy disks and the
    /// hard disks of the machine back. Each flush runs under its own guard.
    /// Returns the errors of every flush that failed or panicked, after the
    /// errors of the earlier flushes of the session.
    pub(crate) fn flush_media(&mut self) -> result::Result<(), FlushError> {
        self.media_flushed = true;
        let earlier = std::mem::take(&mut self.earlier_flush_errors);
        let last = flush_machine_media(self.machine.as_mut());
        FlushError::combine(earlier.into_iter().map(Err).chain(std::iter::once(last)))
    }

    /// Keeps the error of a flush during the session for the end of the
    /// session.
    pub(super) fn keep_flush_result(&mut self, result: result::Result<(), FlushError>) {
        if let Err(error) = result {
            self.earlier_flush_errors.push(error);
        }
    }

    /// Writes the floppy disks back before a floppy swap or eject and keeps
    /// a failed write for the end of the session.
    pub(super) fn flush_floppies_before_swap(&mut self) {
        let machine = self.machine.as_mut();
        let result = flush_guarded("floppy disks", || machine.flush_floppies());
        self.keep_flush_result(result);
    }

    /// The display aspect mode of the graphics engine for the game.
    pub(crate) fn display_aspect_mode(&self) -> DisplayAspectMode {
        graphics_display_aspect_mode(self.config.aspect_mode)
    }

    /// Whether the frames of the game need the large native target.
    pub(crate) fn large_native_target(&self) -> bool {
        wants_large_native_target(&self.config)
    }

    /// The aspect mode of the game.
    pub(crate) fn aspect_mode(&self) -> AspectMode {
        self.config.aspect_mode
    }

    /// The window mode of the game.
    pub(crate) fn window_mode(&self) -> WindowMode {
        self.config.window_mode
    }

    /// Whether the configuration asks for the CRT effect.
    pub(crate) fn crt_requested(&self) -> bool {
        self.config.crt
    }

    /// Whether the CRT effect is enabled.
    pub(crate) fn crt_enabled(&self) -> bool {
        self.crt_enabled
    }

    /// The scaling method of the native texture.
    pub(crate) fn scaling(&self) -> ScalingMode {
        self.scaling
    }

    /// Whether an overlay is open.
    pub(crate) fn overlay_open(&self) -> bool {
        self.overlay.is_some()
    }

    /// Whether the host pause (manual or automatic) is active.
    pub(crate) fn host_paused(&self) -> bool {
        self.host_paused
    }

    /// Takes a pending IPC/bezel restart request, if any.
    pub(crate) fn take_restart_requested(&mut self) -> bool {
        std::mem::take(&mut self.restart_requested)
    }

    /// Whether the automatic swap pause is active (IPC status).
    pub(crate) fn auto_paused(&self) -> bool {
        self.auto_paused
    }

    /// Applies the manual/automatic pause pair. Pausing flushes
    /// every medium and silences MIDI first; resuming unmutes.
    fn apply_pause_state(&mut self, manual: bool, auto: bool) {
        let paused = manual || auto;
        if paused && !self.host_paused {
            let result = flush_machine_media(self.machine.as_mut());
            self.keep_flush_result(result);
            self.machine.midi_panic();
            self.machine.set_midi_muted(true);
        }
        if !paused && self.host_paused {
            self.machine.set_midi_muted(false);
        }
        self.manual_paused = manual;
        self.auto_paused = auto;
        self.host_paused = paused;
        self.mount_bezel.dirty = true;
    }

    /// The player's pause button / IPC `pause`: manual pause only.
    /// It never clears or converts an automatic pause.
    pub(super) fn set_manual_paused(&mut self, paused: bool) {
        self.apply_pause_state(paused, self.auto_paused);
    }

    /// The swap window's automatic pause. A manual pause already in
    /// effect stays manual: auto-pause is not layered over it, so
    /// `resume-auto` can never resume a game the player paused.
    pub(super) fn set_auto_paused(&mut self, paused: bool) {
        if paused && self.manual_paused {
            return;
        }
        self.apply_pause_state(self.manual_paused, paused);
    }

    /// IPC `resume-auto` / minimizing the swap window / a successful
    /// next-disk swap: clears only the automatic pause.
    pub(super) fn resume_auto(&mut self) {
        if self.auto_paused {
            self.apply_pause_state(self.manual_paused, false);
        }
    }

    /// IPC `resume` / restart: clears manual and automatic pause.
    pub(super) fn resume_all(&mut self) {
        self.apply_pause_state(false, false);
    }

    /// The reason the session ends, once one is known.
    pub(crate) fn exit(&self) -> Option<&SessionExit> {
        self.exit.as_ref()
    }

    /// Ends the session with `exit` unless it already has a reason.
    fn request_exit(&mut self, exit: SessionExit) {
        if self.exit.is_none() {
            self.exit = Some(exit);
        }
    }

    /// Whether emulator code of this session panicked.
    fn panicked(&self) -> bool {
        matches!(self.exit, Some(SessionExit::Panic { .. }))
    }

    /// Ends the session after a panic with `message`.
    pub(crate) fn record_panic(&mut self, message: String) {
        error!("The emulation stopped after a panic: {message}");
        self.exit = Some(SessionExit::Panic { message });
    }

    /// Runs `call` on the session and catches a panic of it. A panic ends the
    /// session. After a panic no further call runs and the result is `None`.
    /// The session state after a panic is never used for emulation again.
    /// The only machine calls after it are the flushes of the teardown.
    pub(crate) fn guarded<R>(&mut self, call: impl FnOnce(&mut Self) -> R) -> Option<R> {
        if self.panicked() {
            return None;
        }
        match catch_panic(|| call(self)) {
            Ok(result) => Some(result),
            Err(message) => {
                self.record_panic(message);
                None
            }
        }
    }

    /// Runs the pending passes of the open overlay, the gamepad key repeat
    /// and the edge repeat of a text drag of the GUI. The passes run until the
    /// GUI settles, so the next frame shows the settled overlay.
    pub(crate) fn update_overlay(&mut self, host: &mut Host) {
        if self.overlay.is_none() {
            return;
        }
        let repeat = host
            .gui
            .as_mut()
            .and_then(|gui| gui.gamepad.poll(Instant::now()));
        if let Some(gui_event) = repeat {
            self.handle_gui_event(gui_event, host);
        }
        if let Some(gui) = host.gui.as_mut() {
            gui.poll_edge_repeat(Instant::now());
        }
        run_pending_passes(|| {
            let due = self.overlay.is_some() && host.gui.as_ref().is_some_and(|gui| gui.pending());
            if due {
                self.overlay_pass(host);
            }
            due
        });
    }

    /// Stops fast forward when the window loses the focus.
    pub(crate) fn focus_lost(&mut self, host: &mut Host) {
        self.set_fast_forward(false, host);
        self.release_mouse_buttons();
        // External MIDI: silence held notes now; the guest sequencer
        // is paused with the window, so note-offs would otherwise
        // never arrive and the module drones on the last note.
        self.machine.midi_panic();
    }

    /// Releases one player slot's gamepad state after it disconnected.
    pub(crate) fn gamepad_disconnected(&mut self, host: &Host, slot: usize) {
        if slot < 2 {
            self.gamepad_buttons[slot] = JoystickState::default();
            self.gamepad_axis_x[slot] = 0;
            self.gamepad_axis_y[slot] = 0;
        }
        self.update_joystick(host);
    }

    /// Recomputes both joystick ports and pushes them to the machine.
    /// Player 1: a connected gamepad takes precedence over the keyboard
    /// fallback. Player 2: second gamepad only (no keyboard fallback),
    /// so two-player games (Bubble Bobble, Garou Special VS) get a real
    /// port B while single-player behaviour is unchanged.
    fn update_joystick(&mut self, host: &Host) {
        for slot in 0..2 {
            let connected = host.gamepad_connected(slot);
            let state = if connected {
                let mut state = self.gamepad_buttons[slot];
                // F11 shell CONTROL: Swap A/B exchanges trigger 1/2.
                if self.shell_persisted.swap_ab {
                    std::mem::swap(&mut state.trigger1, &mut state.trigger2);
                }
                // F11 shell CONTROL: the left-stick deadzone is a
                // percent of full deflection (default 50% = 16384).
                let deadzone = (32767 * self.shell_persisted.deadzone as i32 / 100) as i16;
                state.left |= self.gamepad_axis_x[slot] <= -deadzone;
                state.right |= self.gamepad_axis_x[slot] >= deadzone;
                state.up |= self.gamepad_axis_y[slot] <= -deadzone;
                state.down |= self.gamepad_axis_y[slot] >= deadzone;
                state
            } else if slot == 0 && self.shell_persisted.keyboard_fallback {
                self.keyboard_joystick
            } else {
                JoystickState::default()
            };
            self.machine.set_joystick(slot, state);
            let axes = connected.then_some((self.gamepad_axis_x[slot], self.gamepad_axis_y[slot]));
            self.machine.set_joystick_axes(slot, axes);
        }
    }

    /// Whether relative mouse capture is actually in effect: the user
    /// captured the mouse and the mount panel has not suspended the
    /// capture to show the OS cursor.
    pub(super) fn mouse_capture_active(&self) -> bool {
        self.mouse_captured && !self.mount_bezel.capture_suspended
    }

    /// Toggles mouse capture (relative mouse mode) on the window.
    fn toggle_mouse_capture(&mut self, host: &Host) {
        let desired = !self.mouse_captured;
        if self.set_mouse_capture(desired, host) {
            // Remember an explicit release so auto-capture on focus
            // gain does not immediately trap the mouse again.
            self.mouse_capture_released_by_user = !desired;
        }
    }

    /// Sets mouse capture to `desired`. Returns whether it took effect.
    pub(super) fn set_mouse_capture(&mut self, desired: bool, host: &Host) -> bool {
        if let Err(error) = host.window.set_relative_mouse_mode(desired) {
            warn!("Failed to set relative mouse mode: {error}");
            return false;
        }

        self.mouse_captured = desired;
        // An explicit toggle wins over the panel suspension: capturing
        // again while the panel is shown returns the mouse to the guest,
        // and releasing clears a pending suspension.
        self.mount_bezel.capture_suspended = false;

        if !self.mouse_captured {
            self.release_mouse_buttons();
        }

        info!(
            "Mouse {}",
            if self.mouse_captured {
                "captured"
            } else {
                "released"
            }
        );
        true
    }

    /// Whether this game wants the mouse captured without being asked
    /// (`--mouse-capture on`, e.g. After Burner II, which has no
    /// digital-pad or keyboard movement at all).
    pub(super) fn wants_mouse_capture(&self) -> bool {
        self.config.mouse_capture
    }

    /// Captures the mouse at session start for mouse games, so the
    /// player never faces a running game that ignores every key.
    /// Right Ctrl + M still releases it.
    pub(crate) fn begin_mouse_capture(&mut self, host: &Host) {
        if self.wants_mouse_capture() && !self.mouse_captured {
            info!("Mouse game: capturing the mouse (Right Ctrl + M releases)");
            self.set_mouse_capture(true, host);
        }
    }

    /// Re-applies relative mouse mode when the window regains focus:
    /// SDL drops it while unfocused, and a mouse game would otherwise
    /// silently stop responding after Alt+Tab. An explicit Right
    /// Ctrl + M release is respected.
    pub(crate) fn focus_gained(&mut self, host: &Host) {
        if self.overlay.is_some() || self.mouse_capture_released_by_user {
            return;
        }
        if self.mouse_captured || self.wants_mouse_capture() {
            self.set_mouse_capture(true, host);
        }
    }

    /// Releases the held mouse buttons of the machine and drops the pending
    /// mouse movement.
    fn release_mouse_buttons(&mut self) {
        self.mouse_left = false;
        self.mouse_right = false;
        self.mouse_middle = false;
        self.pad_mouse_left = false;
        self.pad_mouse_right = false;
        self.machine.set_mouse_buttons(false, false, false);
        self.mouse_dx = 0.0;
        self.mouse_dy = 0.0;
    }

    /// Pushes the OR of the physical mouse and the pad / flight
    /// stick mouse buttons to the machine.
    pub(super) fn refresh_mouse_buttons(&mut self) {
        self.machine.set_mouse_buttons(
            self.mouse_left || self.pad_mouse_left,
            self.mouse_right || self.pad_mouse_right,
            self.mouse_middle,
        );
    }

    /// Forgets the flight stick state after it disconnected, so a
    /// held deflection cannot keep flying the plane.
    pub(crate) fn flight_stick_disconnected(&mut self) {
        self.flight_axis_x = 0;
        self.flight_axis_y = 0;
        self.pad_mouse_left = false;
        self.pad_mouse_right = false;
        self.refresh_mouse_buttons();
    }
}

#[cfg(test)]
mod tests {
    use super::{
        SessionExit,
        test_support::{CallLog, FakeMachine, fake_machine, session_with},
    };

    #[test]
    fn a_panic_ends_the_session_and_skips_later_calls() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));

        assert_eq!(session.guarded(|_| 3), Some(3));
        assert_eq!(session.exit(), None);

        let result: Option<()> = session.guarded(|_| panic!("opcode 0x0F is broken"));
        assert_eq!(result, None);
        assert_eq!(
            session.exit(),
            Some(&SessionExit::Panic {
                message: "opcode 0x0F is broken".to_owned()
            })
        );

        let mut ran = false;
        assert_eq!(session.guarded(|_| ran = true), None);
        assert!(!ran);
    }

    #[test]
    fn a_panic_replaces_an_earlier_exit_reason() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));
        session.request_exit(SessionExit::UserExit);
        session.request_exit(SessionExit::GuestShutdown);
        assert_eq!(session.exit(), Some(&SessionExit::UserExit));

        let _: Option<()> = session.guarded(|_| panic!("late panic"));
        assert_eq!(
            session.exit(),
            Some(&SessionExit::Panic {
                message: "late panic".to_owned()
            })
        );
    }

    #[test]
    fn dropping_the_session_flushes_every_medium_once() {
        let log = CallLog::default();
        drop(session_with(fake_machine(&log)));
        assert_eq!(
            *log.borrow(),
            ["printer", "cartridges", "floppies", "hard disks"]
        );
    }

    #[test]
    fn a_session_after_a_panic_still_flushes_every_medium() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));
        let _: Option<()> = session.guarded(|_| panic!("core halted"));
        assert!(session.panicked());
        drop(session);
        assert_eq!(
            *log.borrow(),
            ["printer", "cartridges", "floppies", "hard disks"]
        );
    }

    #[test]
    fn a_panicking_flush_does_not_stop_the_other_flushes() {
        let log = CallLog::default();
        let machine = FakeMachine {
            panic_on_floppy_flush: true,
            ..fake_machine(&log)
        };
        let mut session = session_with(machine);
        let error = session
            .flush_media()
            .expect_err("the floppy flush panicked");
        assert_eq!(
            error.messages,
            ["the flush of the floppy disks panicked: the floppy image is gone"]
        );
        drop(session);
        assert_eq!(
            *log.borrow(),
            ["printer", "cartridges", "floppies", "hard disks"]
        );
    }

    /// Verifies that a failed write of a medium reaches the result of the flush.
    #[test]
    fn a_failed_write_reaches_the_flush_result() {
        let log = CallLog::default();
        let machine = FakeMachine {
            hard_disk_flush_error: Some("hard disk image /games/a.hdi could not be written"),
            ..fake_machine(&log)
        };
        let mut session = session_with(machine);
        let error = session
            .flush_media()
            .expect_err("the hard disk flush failed");
        assert_eq!(
            error.messages,
            ["hard disk image /games/a.hdi could not be written"]
        );
    }

    /// Verifies that a failed write before an eject reaches the flush at the end of the session.
    #[test]
    fn a_failed_write_before_an_eject_reaches_the_end_of_the_session() {
        let log = CallLog::default();
        let machine = FakeMachine {
            floppy_flush_error: Some("floppy image /games/b.d88 could not be written"),
            ..fake_machine(&log)
        };
        let mut session = session_with(machine);
        session.eject_floppy(0);
        let error = session.flush_media().expect_err("the writes failed");
        assert_eq!(
            error.messages,
            ["floppy image /games/b.d88 could not be written"]
        );
    }

    /// Verifies that three swaps with one unwritable image in another drive report it once.
    #[test]
    fn repeated_swaps_report_an_unwritable_image_once() {
        let log = CallLog::default();
        let machine = FakeMachine {
            floppy_flush_error: Some("floppy image /games/b.d88 could not be written"),
            ..fake_machine(&log)
        };
        let mut session = session_with(machine);
        for _ in 0..3 {
            session.eject_floppy(0);
        }
        assert_eq!(
            log.borrow()
                .iter()
                .filter(|call| **call == "floppies")
                .count(),
            3
        );
        let error = session.flush_media().expect_err("the writes failed");
        assert_eq!(
            error.messages,
            ["floppy image /games/b.d88 could not be written"]
        );
    }

    /// Verifies that the drop of a flushed session flushes nothing again.
    #[test]
    fn an_explicit_flush_replaces_the_flush_of_the_drop() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));
        assert_eq!(session.flush_media(), Ok(()));
        drop(session);
        assert_eq!(
            *log.borrow(),
            ["printer", "cartridges", "floppies", "hard disks"]
        );
    }
}
