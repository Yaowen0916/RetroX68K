//! The keyboard, mouse and gamepad events of a session and its hotkeys.

use std::time::Instant;

use common::{KeyModifiers, info};
use sdl3::{
    event::Event,
    gamepad::{GamepadAxis, GamepadButton},
    keyboard::{Mod, Scancode},
    mouse::MouseButton,
};

use super::{Session, SessionExit, display::reads_line_doubling};
use crate::{
    config::Backend,
    gui_host::keys::pointer_or_text_event,
    host::Host,
    hotkeys::{Hotkey, HotkeyFeatures},
    input::{JoystickKey, host_key_from_scancode},
};

impl Session {
    /// Handles one keyboard, text, mouse or gamepad event.
    pub(crate) fn handle_event(&mut self, event: &Event, host: &mut Host) {
        match event {
            Event::KeyDown {
                scancode,
                keymod,
                repeat,
                ..
            } => self.handle_key_down(*scancode, keymod, *repeat, host),
            Event::KeyUp {
                scancode, repeat, ..
            } => self.handle_key_up(*scancode, *repeat, host),
            Event::TextInput { .. } if host.right_control_held() => {}
            Event::TextInput { .. }
            | Event::TextEditing { .. }
            | Event::MouseMotion { .. }
            | Event::MouseButtonDown { .. }
            | Event::MouseButtonUp { .. }
            | Event::MouseWheel { .. }
                if self.overlay.is_some() =>
            {
                if let Some(gui_event) = pointer_or_text_event(event, host.shift_held) {
                    self.handle_gui_event(gui_event, host);
                }
            }
            // The mount panel takes pointer motion and left clicks in
            // the right side bar; they never reach the guest mouse. The
            // game area and the physical keyboard are untouched.
            Event::MouseMotion { x, y, .. }
                if self.overlay.is_none() && self.mount_bezel_mouse_motion(*x, *y, host) => {}
            Event::MouseButtonDown {
                mouse_btn: MouseButton::Left,
                x,
                y,
                ..
            } if self.overlay.is_none() && self.mount_bezel_mouse_button(*x, *y, true, host) => {}
            Event::MouseButtonUp {
                mouse_btn: MouseButton::Left,
                x,
                y,
                ..
            } if self.overlay.is_none() && self.mount_bezel_mouse_button(*x, *y, false, host) => {}
            Event::MouseMotion { xrel, yrel, .. } if self.mouse_capture_active() => {
                self.mouse_dx += xrel;
                self.mouse_dy += yrel;
            }
            // Mouse games: clicking the game area captures the mouse
            // (the click itself is not forwarded, so it cannot fire).
            // This is the recovery path if auto-capture lost the
            // window focus race at launch.
            Event::MouseButtonDown { .. }
                if self.overlay.is_none()
                    && !self.mouse_capture_active()
                    && self.wants_mouse_capture() =>
            {
                if self.set_mouse_capture(true, host) {
                    self.mouse_capture_released_by_user = false;
                }
            }
            Event::MouseButtonDown { mouse_btn, .. } if self.mouse_capture_active() => {
                self.set_mouse_button(*mouse_btn, true);
            }
            Event::MouseButtonUp { mouse_btn, .. } if self.mouse_capture_active() => {
                self.set_mouse_button(*mouse_btn, false);
            }
            Event::GamepadButtonDown { which, button } => {
                self.handle_gamepad_button(*which, *button, true, host);
            }
            Event::GamepadButtonUp { which, button } => {
                self.handle_gamepad_button(*which, *button, false, host);
            }
            Event::GamepadAxisMotion { which, axis, value } => {
                self.handle_gamepad_axis(*which, *axis, *value, host);
            }
            Event::JoystickAxisMotion { which, axis, value } => {
                self.handle_joystick_axis(*which, *axis, *value, host);
            }
            Event::JoystickButtonDown { which, button } => {
                self.handle_joystick_button(*which, *button, true, host);
            }
            Event::JoystickButtonUp { which, button } => {
                self.handle_joystick_button(*which, *button, false, host);
            }
            _ => {}
        }
    }

    /// Handles a key press: the overlay keys while an overlay is open,
    /// otherwise the machine keyboard, the keyboard joystick and the hotkeys.
    fn handle_key_down(
        &mut self,
        scancode: Option<Scancode>,
        keymod: &Mod,
        repeat: bool,
        host: &mut Host,
    ) {
        if self.overlay.is_some() {
            self.handle_overlay_key(scancode, keymod, repeat, host);
            return;
        }
        if !repeat {
            // The player is interacting: boot warp stops and stays
            // off briefly instead of fighting the key press.
            self.note_user_input_during_warp(host);
        }
        // Alt+Enter toggles fullscreen, as in RetroDOS; Right Ctrl+Enter
        // does the same. Ctrl+Tab opens the shell menu
        // (VIDEO / SOUND / CONTROL / DISK / CHEAT, Chang 2026-12-20).
        // F11 is NOT claimed: some games use it, and it reaches the
        // guest as its XF1 key exactly as before. Plain Tab still
        // reaches the guest (or fast-forwards in LoadAccel::Manual).
        // Key repeats are swallowed too, so holding Ctrl+Tab down
        // never toggles the shell over and over.
        let shell_key = scancode == Some(Scancode::Tab)
            && keymod.ctrl()
            && !keymod.shift()
            && !keymod.alt();
        if shell_key {
            if !repeat {
                if scancode == Some(Scancode::Tab) {
                    // The matching Tab release is swallowed as well
                    // (see handle_key_up), so the guest never sees a
                    // Tab press or release for the shell key.
                    self.shell_tab_held = true;
                }
                self.shell_hotkey(host);
            }
            return;
        }
        // LoadAccel::Manual: hold Tab to fast-forward (audio/MIDI
        // muted by set_fast_forward). Tab is claimed only in this
        // mode, so Human68k typing keeps Tab in every other mode.
        if self.tab_fast_forward && scancode == Some(Scancode::Tab) {
            self.set_fast_forward(true, host);
            return;
        }
        if !repeat && keymod.alt() && scancode == Some(Scancode::Return) {
            host.set_fullscreen(!host.fullscreen);
            return;
        }
        let modifiers = KeyModifiers {
            shift: keymod.shift(),
            ctrl: keymod.ctrl(),
        };
        let host_key = scancode.and_then(host_key_from_scancode);
        let native_override = scancode.and_then(|scancode| self.key_overrides.get(scancode));
        self.keyboard_forwarding_state.handle_key_down(
            scancode,
            keymod.rctrl(),
            host_key,
            modifiers,
            native_override,
            repeat,
        );
        self.keyboard_forwarding_state
            .apply_pending_actions(self.machine.as_mut());

        if let Some(key) = JoystickKey::from_scancode(scancode) {
            key.apply(&mut self.keyboard_joystick, true);
            self.update_joystick(host);
        }

        if !keymod.rctrl() {
            return;
        }
        if repeat {
            if scancode == Some(Hotkey::FastForward.scancode()) {
                self.set_fast_forward(true, host);
            }
            return;
        }
        if let Some(hotkey) = scancode.and_then(Hotkey::from_scancode) {
            self.run_hotkey(hotkey, host);
        }
    }

    /// Runs `hotkey` when it works on the machine. While an overlay is open,
    /// only the hotkeys that work over an overlay run. A media hotkey always
    /// reaches the media dialog, which reports a missing drive itself.
    fn run_hotkey(&mut self, hotkey: Hotkey, host: &mut Host) {
        if self.overlay.is_some() && !hotkey.works_over_overlay() {
            return;
        }
        // Media/mount hotkeys are legacy only (window operations
        // need no Ctrl and are not taught in help), but they still
        // work when pressed.
        let media = matches!(hotkey, Hotkey::Media(_) | Hotkey::MountWindow);
        if !media && !hotkey.available(&self.hotkey_features(host)) {
            info!("The hotkey {hotkey:?} does nothing on this machine");
            return;
        }
        match hotkey {
            Hotkey::Help => self.help_hotkey(host),
            Hotkey::Exit => self.request_exit(SessionExit::UserExit),
            Hotkey::Fullscreen => host.set_fullscreen(!host.fullscreen),
            Hotkey::MouseCapture => self.toggle_mouse_capture(host),
            Hotkey::HardReset => self.hard_reset(host),
            Hotkey::FastForward => self.set_fast_forward(true, host),
            Hotkey::Crt => self.toggle_crt(),
            Hotkey::Scaling => self.toggle_scaling(host),
            Hotkey::CompositePhase => self.cycle_composite_phase(),
            Hotkey::LineDoubling => self.cycle_line_doubling(),
            Hotkey::Media(drive) => self.media_hotkey(drive, host),
            Hotkey::QuickSave => self.quick_save(),
            Hotkey::QuickLoad => self.quick_load(host),
            Hotkey::MountWindow => self.toggle_mount_bezel(host),
        }
    }

    /// The features of the machine and the backend that decide which
    /// hotkeys work.
    pub(super) fn hotkey_features(&self, host: &Host) -> HotkeyFeatures {
        HotkeyFeatures {
            drives: self.media_drives(),
            mouse: self.machine.startup_capabilities().mouse,
            crt_effect: host.backend == Backend::Modern,
            composite_video: self.config.target.has_composite_video(),
            line_doubling: reads_line_doubling(&self.config),
        }
    }

    /// Handles a key release: stops fast forward and releases the key on the
    /// machine keyboard and the keyboard joystick.
    fn handle_key_up(&mut self, scancode: Option<Scancode>, repeat: bool, host: &mut Host) {
        // The release of a Ctrl+Tab shell press belongs to the shell,
        // not the guest: closing the shell with Ctrl+Tab must not send
        // a stray Tab release into the game.
        if scancode == Some(Scancode::Tab) && self.shell_tab_held {
            self.shell_tab_held = false;
            return;
        }
        let fast_forward_released = scancode == Some(Hotkey::FastForward.scancode())
            || scancode == Some(Scancode::RCtrl)
            || (self.tab_fast_forward && scancode == Some(Scancode::Tab));
        if self.fast_forward && fast_forward_released {
            self.set_fast_forward(false, host);
        }
        if self.overlay.is_some() {
            return;
        }
        self.keyboard_forwarding_state
            .handle_key_up(scancode, repeat);
        self.keyboard_forwarding_state
            .apply_pending_actions(self.machine.as_mut());
        if let Some(key) = JoystickKey::from_scancode(scancode) {
            key.apply(&mut self.keyboard_joystick, false);
            self.update_joystick(host);
        }
    }

    /// Records a mouse button change of the captured mouse and passes the
    /// buttons to the machine.
    fn set_mouse_button(&mut self, button: MouseButton, pressed: bool) {
        match button {
            MouseButton::Left => self.mouse_left = pressed,
            MouseButton::Right => self.mouse_right = pressed,
            MouseButton::Middle => self.mouse_middle = pressed,
            MouseButton::X1 | MouseButton::X2 | MouseButton::Unknown => {}
        }
        self.refresh_mouse_buttons();
    }

    /// Handles a key press while an overlay is open: the hotkeys that work
    /// over an overlay and the keys of the open overlay.
    fn handle_overlay_key(
        &mut self,
        scancode: Option<Scancode>,
        keymod: &Mod,
        repeat: bool,
        host: &mut Host,
    ) {
        let Some(scancode) = scancode else {
            return;
        };
        if !repeat && keymod.alt() && scancode == Scancode::Return {
            host.set_fullscreen(!host.fullscreen);
            return;
        }
        // Ctrl+Tab toggles the shell over any overlay (and closes
        // it). Repeats are swallowed so holding the keys down does
        // not flicker the shell open and closed. F11 is left to the
        // guest (XF1) even while an overlay is open.
        let shell_key =
            scancode == Scancode::Tab && keymod.ctrl() && !keymod.shift() && !keymod.alt();
        if shell_key {
            if !repeat {
                if scancode == Scancode::Tab {
                    self.shell_tab_held = true;
                }
                self.shell_hotkey(host);
            }
            return;
        }
        if keymod.rctrl() {
            if !repeat && let Some(hotkey) = Hotkey::from_scancode(scancode) {
                self.run_hotkey(hotkey, host);
            }
            return;
        }
        if let Some(gui_event) = host
            .gui
            .as_ref()
            .and_then(|gui| gui.key_event(scancode, keymod, repeat))
        {
            self.handle_gui_event(gui_event, host);
        }
    }

    /// Records a gamepad button change and updates the joystick port. While
    /// an overlay is open, the button goes to the overlay.
    fn handle_gamepad_button(
        &mut self,
        which: u32,
        button: GamepadButton,
        pressed: bool,
        host: &mut Host,
    ) {
        if pressed {
            self.note_user_input_during_warp(host);
        }
        let Some(slot) = host.gamepad_slot(which) else {
            return;
        };
        if self.overlay.is_some() {
            // Only player 1 drives the overlay; 2P input is dropped there.
            if slot != 0 {
                return;
            }
            let gui_event = host
                .gui
                .as_mut()
                .and_then(|gui| gui.gamepad.button(button, pressed, Instant::now()));
            if let Some(gui_event) = gui_event {
                self.handle_gui_event(gui_event, host);
            }
            return;
        }
        // Mouse games (After Burner II): A fires like the left mouse
        // button, B like the right one; RB mirrors B for the index
        // finger. RT is handled with the trigger axes below.
        if slot == 0 && self.wants_mouse_capture() {
            match button {
                GamepadButton::South => {
                    self.pad_mouse_left = pressed;
                    self.refresh_mouse_buttons();
                }
                GamepadButton::East | GamepadButton::RightShoulder => {
                    self.pad_mouse_right = pressed;
                    self.refresh_mouse_buttons();
                }
                _ => {}
            }
        }
        match button {
            GamepadButton::DpadUp => self.gamepad_buttons[slot].up = pressed,
            GamepadButton::DpadDown => self.gamepad_buttons[slot].down = pressed,
            GamepadButton::DpadLeft => self.gamepad_buttons[slot].left = pressed,
            GamepadButton::DpadRight => self.gamepad_buttons[slot].right = pressed,
            // Face and shoulder buttons cover the 6-button pad (A/B/C/X/Y/Z);
            // machines with only two triggers use just A and B.
            GamepadButton::South => self.gamepad_buttons[slot].trigger1 = pressed,
            GamepadButton::East => self.gamepad_buttons[slot].trigger2 = pressed,
            GamepadButton::West => self.gamepad_buttons[slot].button_c = pressed,
            GamepadButton::North => self.gamepad_buttons[slot].button_x = pressed,
            GamepadButton::LeftShoulder => self.gamepad_buttons[slot].button_y = pressed,
            GamepadButton::RightShoulder => self.gamepad_buttons[slot].button_z = pressed,
            GamepadButton::Start => self.gamepad_buttons[slot].run = pressed,
            GamepadButton::Back => self.gamepad_buttons[slot].select = pressed,
            _ => return,
        }
        self.update_joystick(host);
    }

    /// Records a left-stick axis change and updates the joystick port. While
    /// an overlay is open, the stick goes to the overlay.
    fn handle_gamepad_axis(&mut self, which: u32, axis: GamepadAxis, value: i16, host: &mut Host) {
        let Some(slot) = host.gamepad_slot(which) else {
            return;
        };
        if self.overlay.is_some() {
            if slot != 0 {
                return;
            }
            let gui_event = host
                .gui
                .as_mut()
                .and_then(|gui| gui.gamepad.axis(axis, value, Instant::now()));
            if let Some(gui_event) = gui_event {
                self.handle_gui_event(gui_event, host);
            }
            return;
        }
        match axis {
            GamepadAxis::LeftX => self.gamepad_axis_x[slot] = value,
            GamepadAxis::LeftY => self.gamepad_axis_y[slot] = value,
            // Capcom 6 layout: RT = heavy kick (MD C), LT = medium punch
            // duplicate (MD Y). Threshold with hysteresis via raw value.
            GamepadAxis::RightTrigger => {
                self.gamepad_buttons[slot].button_c = value > 12000;
                // Mouse games: RT is the vulcan trigger (left mouse).
                if slot == 0 && self.wants_mouse_capture() {
                    self.pad_mouse_left = value > 12000;
                    self.refresh_mouse_buttons();
                }
            }
            GamepadAxis::LeftTrigger => {
                self.gamepad_buttons[slot].button_y = value > 12000;
                // Mouse games: LT mirrors the right mouse button.
                if slot == 0 && self.wants_mouse_capture() {
                    self.pad_mouse_right = value > 12000;
                    self.refresh_mouse_buttons();
                }
            }
            _ => return,
        }
        self.update_joystick(host);
    }

    /// Records a flight stick axis. Only the opened raw joystick
    /// counts; axis 0/1 are stick X/Y on Thrustmaster sticks and
    /// feed the analog mouse of mouse games. Twist and throttle
    /// axes are left for a later throttle mapping.
    fn handle_joystick_axis(&mut self, which: u32, axis: u8, value: i16, host: &Host) {
        if !host.is_flight_stick(which) || self.overlay.is_some() {
            return;
        }
        match axis {
            0 => self.flight_axis_x = value,
            1 => self.flight_axis_y = value,
            _ => {}
        }
    }

    /// Records a flight stick button: the trigger (button 0) is the
    /// left mouse button, the first grip button (button 1) the right
    /// one, in mouse games.
    fn handle_joystick_button(&mut self, which: u32, button: u8, pressed: bool, host: &Host) {
        if !host.is_flight_stick(which) || self.overlay.is_some() {
            return;
        }
        if !self.wants_mouse_capture() {
            return;
        }
        match button {
            0 => self.pad_mouse_left = pressed,
            1 => self.pad_mouse_right = pressed,
            _ => return,
        }
        self.refresh_mouse_buttons();
    }
}
