//! The overlay of a session over the paused game: the media dialog or the
//! help overlay.

use std::convert::Infallible;

use common::{JoystickState, warn};
use gui::component::{Status, run};

use super::Session;
use crate::{
    config::ScalingMode,
    gui_host::GuiEvent,
    help_overlay::HelpOverlay,
    host::{Host, graphics_scaling},
    media_dialog::MediaDialog,
    shell_overlay::{
        ShellDisks, ShellDrive, ShellEffect, ShellOverlay, ShellPersisted, ShellSettings,
    },
};

/// The open overlay of a session. The session shows at most one.
pub(super) enum SessionOverlay {
    /// The media dialog of the removable drives.
    Media(Box<MediaDialog>),
    /// The list of the hotkeys.
    Help(Box<HelpOverlay>),
    /// The shell menu (VIDEO / SOUND / CONTROL / DISK / CHEAT).
    Shell(Box<ShellOverlay>),
}

impl Session {
    /// Opens `overlay` over the game. With no overlay open, it pauses the
    /// emulation and the audio, and releases the relative mouse mode and the
    /// held joystick and mouse buttons of the machine. An open overlay gives
    /// way to `overlay` and the pause continues.
    pub(super) fn open_overlay(&mut self, overlay: SessionOverlay, host: &mut Host) {
        if self.overlay.is_none() {
            self.set_fast_forward(false, host);
            host.audio_engine.pause();
            if self.mouse_captured
                && let Err(error) = host.window.set_relative_mouse_mode(false)
            {
                warn!("Failed to release the relative mouse mode: {error}");
            }
            self.release_mouse_buttons();
            self.gamepad_buttons = [JoystickState::default(); 2];
            self.gamepad_axis_x = [0, 0];
            self.gamepad_axis_y = [0, 0];
            self.keyboard_joystick = JoystickState::default();
            self.update_joystick(host);
        }
        if let Some(gui) = host.gui.as_mut() {
            gui.stop_text_input(Some(&host.window));
            gui.reset();
        }
        self.overlay = Some(overlay);
        host.update_gui_window();
        self.overlay_pass(host);
    }

    /// Closes the overlay. Restores the relative mouse mode and resumes the
    /// audio. Closing a shell that auto-opened for a disk swap
    /// without swapping dismisses the prompt: the automatic pause
    /// clears and the game resumes (the detector asks again after
    /// its cooldown if the guest still waits).
    pub(super) fn close_overlay(&mut self, host: &mut Host) {
        let dismiss_swap = matches!(
            &self.overlay,
            Some(SessionOverlay::Shell(shell)) if shell.swap_drive().is_some()
        );
        self.overlay = None;
        if dismiss_swap {
            self.resume_auto();
        }
        if let Some(gui) = host.gui.as_mut() {
            gui.stop_text_input(Some(&host.window));
            gui.gamepad.clear();
        }
        // The side-bar scene was overwritten by the overlay; draw it again.
        self.mount_bezel_mark_dirty();
        if self.mouse_captured
            && !self.mount_bezel.capture_suspended
            && let Err(error) = host.window.set_relative_mouse_mode(true)
        {
            warn!("Failed to restore the relative mouse mode: {error}");
        }
        host.audio_engine.resume();
    }

    /// Adds `gui_event` to the input of the overlay and runs a pass when the
    /// event is discrete.
    pub(super) fn handle_gui_event(&mut self, gui_event: GuiEvent, host: &mut Host) {
        let Some(gui) = host.gui.as_mut() else {
            return;
        };
        if gui.apply(gui_event) {
            self.overlay_pass(host);
        }
    }

    /// Runs one pass of the open overlay.
    pub(super) fn overlay_pass(&mut self, host: &mut Host) {
        match self.overlay {
            Some(SessionOverlay::Media(_)) => self.media_pass(host),
            Some(SessionOverlay::Help(_)) => self.help_pass(host),
            Some(SessionOverlay::Shell(_)) => self.shell_pass(host),
            None => {}
        }
    }

    /// Opens the help overlay, or closes it when it shows already. An open
    /// media dialog gives way to the help overlay.
    pub(super) fn help_hotkey(&mut self, host: &mut Host) {
        if !host.gui_available() {
            return;
        }
        if matches!(self.overlay, Some(SessionOverlay::Help(_))) {
            self.close_overlay(host);
            return;
        }
        let hotkeys = self.hotkey_features(host).hotkeys();
        self.open_overlay(
            SessionOverlay::Help(Box::new(HelpOverlay::new(hotkeys))),
            host,
        );
    }

    /// Opens the shell menu, or closes it when it shows already.
    /// An open media or help overlay gives way to the shell.
    pub(super) fn shell_hotkey(&mut self, host: &mut Host) {
        if !host.gui_available() {
            return;
        }
        if matches!(self.overlay, Some(SessionOverlay::Shell(_))) {
            self.close_overlay(host);
            return;
        }
        let shell = ShellOverlay::new(self.shell_settings(host), self.shell_disks());
        self.open_overlay(SessionOverlay::Shell(Box::new(shell)), host);
    }

    /// Opens the shell on its DISK page because the guest is
    /// waiting for the next disk of `drive`. This replaces the old
    /// second swap window: the disk state lives inside the shell.
    /// Any open overlay gives way; a visible side-bar panel shrinks
    /// to its tab so only one swap surface is up.
    pub(super) fn open_shell_disk(&mut self, drive: usize, host: &mut Host) {
        if self.mount_bezel.visible {
            self.mount_bezel.visible = false;
            self.mount_bezel.minimized = true;
            self.mount_bezel.highlight = None;
            self.mount_bezel.stop_armed = false;
            // The shell owns the cursor now; closing it restores
            // the capture instead of the minimized panel.
            self.mount_bezel.capture_suspended = false;
            self.mount_bezel_mark_dirty();
        }
        let shell =
            ShellOverlay::new_for_swap(self.shell_settings(host), self.shell_disks(), drive);
        self.open_overlay(SessionOverlay::Shell(Box::new(shell)), host);
    }

    /// The shell values built from the live session state.
    fn shell_settings(&self, host: &Host) -> ShellSettings {
        ShellSettings {
            crt: self.crt_enabled,
            scaling: match self.scaling {
                ScalingMode::Nearest => 0,
                ScalingMode::Bilinear => 1,
                ScalingMode::Pixelart => 2,
            },
            crt_scan: self.config.crt_scan,
            crt_curve: self.config.crt_curve,
            crt_mask: self.config.crt_mask,
            crt_glow: self.config.crt_glow,
            crt_vignette: self.config.crt_vignette,
            fullscreen: host.fullscreen,
            volume: self.shell_persisted.volume,
            mute: self.shell_persisted.mute,
            deadzone: self.shell_persisted.deadzone,
            swap_ab: self.shell_persisted.swap_ab,
            keyboard_fallback: self.shell_persisted.keyboard_fallback,
            mouse_capture: self.mouse_captured,
        }
    }

    /// The DISK page state from the live swap lists: the mounted
    /// disk, its place in the list, and what Next Disk would
    /// insert, per drive.
    pub(super) fn shell_disks(&self) -> ShellDisks {
        ShellDisks {
            drives: [0, 1].map(|drive| {
                let entries = self.floppy_entries(drive);
                let index = self.floppy_index(drive);
                ShellDrive {
                    current: index
                        .and_then(|index| entries.get(index))
                        .map(|entry| entry.name.clone()),
                    next: self
                        .next_floppy_index(drive)
                        .and_then(|next| entries.get(next))
                        .map(|entry| entry.name.clone()),
                    index,
                    total: entries.len(),
                }
            }),
        }
    }

    /// Runs one pass of the shell menu and applies its effects: a
    /// changed row applies at once, the CHEAT actions run as the shell
    /// closes (quick save stays open).
    fn shell_pass(&mut self, host: &mut Host) {
        let (Some(gui), Some(SessionOverlay::Shell(shell))) =
            (host.gui.as_mut(), self.overlay.as_mut())
        else {
            return;
        };
        let mut effects = Vec::new();
        let status = gui.pass(|context| {
            let area = context.bounds();
            run(shell.as_mut(), context, area, (), &mut |effect| {
                effects.push(effect)
            })
        });
        gui.sync_text_input(&host.window);
        let closed = !matches!(status, Status::Open);
        if closed {
            self.close_overlay(host);
        }
        let mut close_after = false;
        for effect in effects {
            close_after |= self.apply_shell_effect(effect, host);
        }
        // A successful next-disk swap returns to the game at once,
        // like clicking Next on the old swap window did.
        if close_after && matches!(self.overlay, Some(SessionOverlay::Shell(_))) {
            self.close_overlay(host);
        }
    }

    /// Applies one shell effect to the live session. Returns
    /// whether the shell should close afterwards (a next-disk swap
    /// that took).
    fn apply_shell_effect(&mut self, effect: ShellEffect, host: &mut Host) -> bool {
        match effect {
            ShellEffect::Changed(settings) => {
                self.apply_shell_settings(settings, host);
                false
            }
            ShellEffect::NextDisk(drive) => {
                // The same next-disk operation as the swap window
                // and IPC: shared list, other drive skipped, the
                // automatic pause cleared on success.
                if self.next_removable(drive) {
                    true
                } else {
                    self.refresh_shell_disks();
                    false
                }
            }
            ShellEffect::EjectDisk(drive) => {
                self.eject_floppy(drive);
                self.refresh_shell_disks();
                false
            }
            ShellEffect::QuickSave => {
                self.quick_save();
                false
            }
            ShellEffect::QuickLoad => {
                self.quick_load(host);
                false
            }
            ShellEffect::SendXf1 => {
                self.send_xf1();
                false
            }
            ShellEffect::HardReset => {
                self.hard_reset(host);
                false
            }
        }
    }

    /// Pushes the live disk state into the open shell, after a
    /// next/eject that keeps it open.
    fn refresh_shell_disks(&mut self) {
        let disks = self.shell_disks();
        if let Some(SessionOverlay::Shell(shell)) = self.overlay.as_mut() {
            shell.set_disks(disks);
        }
    }

    /// Applies the shell values: IMAGE live for this session (the
    /// launcher F2 defaults return on the next launch), SOUND and
    /// CONTROL live and persisted beside the engine executable.
    fn apply_shell_settings(&mut self, settings: ShellSettings, host: &mut Host) {
        self.crt_enabled = settings.crt;
        self.config.crt_scan = settings.crt_scan;
        self.config.crt_curve = settings.crt_curve;
        self.config.crt_mask = settings.crt_mask;
        self.config.crt_glow = settings.crt_glow;
        self.config.crt_vignette = settings.crt_vignette;
        let scaling = match settings.scaling {
            0 => ScalingMode::Nearest,
            1 => ScalingMode::Bilinear,
            _ => ScalingMode::Pixelart,
        };
        if scaling != self.scaling {
            self.scaling = scaling;
            host.graphics_engine
                .set_scaling(graphics_scaling(self.scaling));
        }
        if settings.fullscreen != host.fullscreen {
            host.set_fullscreen(settings.fullscreen);
        }
        let persisted = ShellPersisted::from_settings(&settings);
        if persisted != self.shell_persisted {
            self.shell_persisted = persisted;
            self.save_shell_persisted();
            self.update_joystick(host);
        }
        self.apply_shell_volume(host);
        if settings.mouse_capture != self.mouse_captured {
            // The shell overlay holds the OS cursor; the capture takes
            // effect when the shell closes (close_overlay restores the
            // relative mode of a captured mouse).
            self.mouse_captured = settings.mouse_capture;
            self.mouse_capture_released_by_user = !settings.mouse_capture;
        }
    }

    /// Pushes the shell volume (and mute) to the audio engine. This is
    /// the FM/ADPCM level; external MIDI is set on the module itself.
    pub(super) fn apply_shell_volume(&mut self, host: &mut Host) {
        let volume = if self.shell_persisted.mute {
            0.0
        } else {
            self.shell_persisted.volume as f32 / 100.0
        };
        host.audio_engine.set_volume(volume);
        self.shell_volume_applied = true;
    }

    /// Writes the persisted shell values beside the engine executable.
    /// A failed write only warns: the values still apply this session.
    fn save_shell_persisted(&self) {
        let Some(path) = super::shell_ini_path() else {
            return;
        };
        if let Err(error) = std::fs::write(&path, self.shell_persisted.to_ini()) {
            warn!(
                "Failed to write the shell settings {}: {error}",
                path.display()
            );
        }
    }

    /// Sends the XF1 key to the guest keyboard and holds it briefly
    /// (released in `run_frame`), like a real tap. Plain F11 also
    /// sends XF1 directly; the shell opens with Ctrl+Tab.
    fn send_xf1(&mut self) {
        use common::{HostKey, KeyModifiers};
        use sdl3::keyboard::Scancode;
        self.keyboard_forwarding_state.handle_key_down(
            Some(Scancode::F11),
            false,
            Some(HostKey::F11),
            KeyModifiers::default(),
            None,
            false,
        );
        self.keyboard_forwarding_state
            .apply_pending_actions(self.machine.as_mut());
        self.xf1_release_frames = 6;
    }

    /// Releases a shell-sent XF1 after its short hold. Called once per
    /// frame from `run_frame`.
    pub(super) fn tick_xf1_release(&mut self) {
        if self.xf1_release_frames == 0 {
            return;
        }
        self.xf1_release_frames -= 1;
        if self.xf1_release_frames == 0 {
            self.keyboard_forwarding_state
                .handle_key_up(Some(sdl3::keyboard::Scancode::F11), false);
            self.keyboard_forwarding_state
                .apply_pending_actions(self.machine.as_mut());
        }
    }

    /// Runs one pass of the help overlay and closes it when the pass ends it.
    fn help_pass(&mut self, host: &mut Host) {
        let (Some(gui), Some(SessionOverlay::Help(help))) =
            (host.gui.as_mut(), self.overlay.as_mut())
        else {
            return;
        };
        let status = gui.pass(|context| {
            let area = context.bounds();
            run(
                help.as_mut(),
                context,
                area,
                (),
                &mut |never: Infallible| match never {},
            )
        });
        gui.sync_text_input(&host.window);
        match status {
            Status::Open => {}
            Status::Closed => self.close_overlay(host),
            Status::Done(never) => match never {},
        }
    }
}
