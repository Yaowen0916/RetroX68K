//! The window, the engines and the input devices of the shell that outlive a
//! session.

use std::path::PathBuf;

use audio_engine::AudioEngine;
use common::{info, warn};
use gui::ui::ThemeKind;
use sdl3::{
    gamepad::{Gamepad, GamepadSubsystem},
    joystick::{self, Joystick},
    video::Window,
};
use sdl3_backend::{DisplayAspectMode, GraphicsEngine, Scaling};

use crate::{
    config::{AspectMode, Backend, EmulatorConfig, GraphicboardType, GuiLanguage, ScalingMode},
    gui_host::GuiHost,
    language::catalog_of,
};

/// The width of a new window in screen coordinates.
const INITIAL_WINDOW_WIDTH: u32 = 1280;
/// The height of a new window with the 4:3 aspect mode.
const INITIAL_WINDOW_HEIGHT_ASPECT_4_BY_3: u32 = 960;
/// The height of a new window with the 1:1 aspect mode.
const INITIAL_WINDOW_HEIGHT_ASPECT_1_BY_1: u32 = 800;

/// The smallest size of the window of the game manager in logical units of
/// the user interface.
pub(crate) const MINIMUM_WINDOW_SIZE: (u32, u32) = (1024, 640);

/// Whether the window grabs the keyboard while Right Ctrl is held. Windows
/// reserves Ctrl+Esc for the Start menu and delivers it only to a window with
/// a grabbed keyboard.
const GRAB_KEYBOARD_WITH_RIGHT_CONTROL: bool = cfg!(target_os = "windows");

/// The smallest size of the window of a game session in screen coordinates.
/// RetroX68K rule (Chang, 2026-12-15): the game window is 4:3 by default,
/// so the minimum is 4:3 too. The former 960x600 (16:10) minimum fought
/// the 4:3 aspect lock and, through the per-axis clamp in
/// `fit_window_size`, produced non-4:3 windows on smaller displays
/// (1280x720 usable gave 960x612, 1366x768 gave 960x655), leaving bars
/// inside the window and a smaller picture.
pub(crate) const SESSION_MINIMUM_WINDOW_SIZE: (u32, u32) = (800, 600);

/// The size of the window of the game manager in logical units of the user
/// interface.
pub(crate) const MANAGER_WINDOW_SIZE: (u32, u32) = (1280, 800);

/// The part of the usable display area that a new window fills at most.
const DISPLAY_FILL: f32 = 0.9;

/// Height reserved for the window decorations (title bar and borders)
/// when fitting a window into the usable display area. The fitted size
/// is the client area; without this reserve the decorated window is
/// taller than the fit allowed, and the window system pushes it up so
/// the top edge of the picture is deleted in windowed mode (Chang,
/// 2026-12-15: 1UP / HIGH SCORE cut off at the top). Reserving the
/// decoration height keeps the whole decorated window inside the
/// usable area, so neither the top nor the bottom edge is sacrificed.
const WINDOW_DECORATION_HEIGHT: u32 = 64;

/// The window, the engines, the gamepad and the GUI host. They stay across
/// sessions.
///
/// The field order is the drop order: the engines go before the window.
pub(crate) struct Host {
    /// The graphics engine.
    pub(crate) graphics_engine: Box<dyn GraphicsEngine>,
    /// The audio engine. Its consumption rate paces the emulation.
    pub(crate) audio_engine: AudioEngine,
    /// The host of the graphical user interface. `None` when the font did
    /// not load, which disables the in-game overlays and the game manager.
    pub(crate) gui: Option<GuiHost>,
    /// The reason the font did not load.
    pub(crate) gui_error: Option<String>,
    /// The opened gamepads: slot 0 is player 1, slot 1 is player 2.
    /// A pad keeps its slot until it disconnects, so the second pad to
    /// connect drives joystick port B (2P) and never hijacks 1P.
    pub(crate) gamepads: [Option<Gamepad>; 2],
    /// The opened raw joystick without a gamepad mapping (a flight
    /// stick such as a Thrustmaster), if one is connected. It drives
    /// the analog mouse of mouse games (After Burner II).
    pub(crate) flight_stick: Option<Joystick>,
    /// The SDL3 gamepad subsystem, if it initialized.
    gamepad_subsystem: Option<GamepadSubsystem>,
    /// The window.
    pub(crate) window: Window,
    /// The active graphics backend.
    pub(crate) backend: Backend,
    /// Whether the window is in fullscreen mode.
    pub(crate) fullscreen: bool,
    /// The aspect ratio the window is locked to in windowed mode (the
    /// session's 4:3), remembered across fullscreen so leaving fullscreen
    /// restores the lock. `None` for the manager, which is free-form.
    /// The lock itself is cleared in fullscreen: the fullscreen window
    /// is the whole display and the present layer pillarboxes the 4:3
    /// picture in the center with solid side bars.
    window_aspect: Option<f32>,
    /// The display scale factor of the window.
    pub(crate) scale_factor: f32,
    /// Whether the right Ctrl key is held.
    right_control_held: bool,
    /// Whether a Shift key is held after the key events so far.
    pub(crate) shift_held: bool,
    /// Whether a media hotkey already logged that the GUI is disabled.
    pub(crate) gui_disabled_reported: bool,
}

/// The size of a new window and its unit.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum WindowSize {
    /// A size in screen coordinates.
    Screen((u32, u32)),
    /// A size in logical units of the user interface, which converts into
    /// screen coordinates with the scale of the window.
    Logical((u32, u32)),
}

/// Returns the screen coordinates of one logical unit of the user interface
/// on a window with the display scale `display_scale` and the pixel density
/// `pixel_density`. The user interface draws `display_scale` physical pixels
/// for each logical unit, and the window has `pixel_density` physical pixels
/// for each screen coordinate. A value that is not positive counts as 1.
pub(crate) fn screen_units_per_logical_unit(display_scale: f32, pixel_density: f32) -> f32 {
    let positive = |value: f32| {
        if value.is_finite() && value > 0.0 {
            value
        } else {
            1.0
        }
    };
    positive(display_scale) / positive(pixel_density)
}

/// Returns `size` in logical units in screen coordinates with `factor`
/// screen coordinates for each logical unit, rounded up to whole
/// coordinates.
pub(crate) fn logical_to_screen(size: (u32, u32), factor: f32) -> (u32, u32) {
    let convert = |value: u32| (value as f32 * factor).ceil() as u32;
    (convert(size.0), convert(size.1))
}

/// Returns the minimum size of the manager window in screen coordinates
/// with `factor` screen coordinates for each logical unit. The size keeps
/// inside the usable display area `usable`.
pub(crate) fn manager_minimum_size(factor: f32, usable: Option<(u32, u32)>) -> (u32, u32) {
    let (width, height) = logical_to_screen(MINIMUM_WINDOW_SIZE, factor);
    match usable {
        Some((usable_width, usable_height)) => (width.min(usable_width), height.min(usable_height)),
        None => (width, height),
    }
}

/// The size and the fullscreen state of the window.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) struct WindowState {
    /// The size of the window in screen coordinates.
    pub(crate) size: (u32, u32),
    /// Whether the window is in fullscreen mode.
    pub(crate) fullscreen: bool,
}

/// The parts of a new [`Host`].
pub(crate) struct HostParts {
    /// The window.
    pub(crate) window: Window,
    /// The graphics engine.
    pub(crate) graphics_engine: Box<dyn GraphicsEngine>,
    /// The active graphics backend.
    pub(crate) backend: Backend,
    /// The audio engine.
    pub(crate) audio_engine: AudioEngine,
    /// The SDL3 gamepad subsystem, if it initialized.
    pub(crate) gamepad_subsystem: Option<GamepadSubsystem>,
    /// Whether the window starts in fullscreen mode.
    pub(crate) fullscreen: bool,
    /// The paths searched for the font file of the user interface in search order.
    pub(crate) gui_font_paths: Vec<PathBuf>,
    /// The theme of the user interface.
    pub(crate) gui_theme: ThemeKind,
    /// The language of the user interface.
    pub(crate) gui_language: GuiLanguage,
    /// The folders searched for the language files in search order.
    pub(crate) language_folders: Vec<PathBuf>,
}

impl Host {
    /// Creates the host from its parts and loads the GUI font and the
    /// catalog of the language.
    pub(crate) fn new(parts: HostParts) -> Self {
        let HostParts {
            window,
            graphics_engine,
            backend,
            audio_engine,
            gamepad_subsystem,
            fullscreen,
            gui_font_paths,
            gui_theme,
            gui_language,
            language_folders,
        } = parts;
        let scale_factor = window.display_scale();
        info!("Window created with scale factor: {scale_factor}");
        let catalog = catalog_of(&gui_language, &language_folders);
        let (gui, gui_error) = match GuiHost::load(&gui_font_paths, gui_theme, catalog) {
            Ok(gui) => (Some(gui), None),
            Err(message) => (None, Some(message)),
        };
        Self {
            graphics_engine,
            audio_engine,
            gui,
            gui_error,
            gamepads: [None, None],
            flight_stick: None,
            gamepad_subsystem,
            window,
            backend,
            fullscreen,
            window_aspect: None,
            scale_factor,
            right_control_held: false,
            shift_held: false,
            gui_disabled_reported: false,
        }
    }

    /// Opens the gamepad `which` in the first free player slot.
    pub(crate) fn open_gamepad(&mut self, which: u32) {
        if self.gamepad_slot(which).is_some() {
            return;
        }
        let Some(slot) = self.gamepads.iter().position(Option::is_none) else {
            info!("Gamepad connected (instance {which}) ignored: both player slots in use");
            return;
        };
        let Some(subsystem) = self.gamepad_subsystem.as_ref() else {
            return;
        };
        match subsystem.open(which) {
            Ok(pad) => {
                info!(
                    "Gamepad connected (instance {which}) as player {}",
                    slot + 1
                );
                self.gamepads[slot] = Some(pad);
            }
            Err(error) => warn!("Failed to open gamepad {which}: {error}"),
        }
    }

    /// Closes the gamepad `which`. Returns its player slot when it was open.
    pub(crate) fn close_gamepad(&mut self, which: u32) -> Option<usize> {
        let slot = self.gamepad_slot(which)?;
        self.gamepads[slot] = None;
        if slot == 0
            && let Some(gui) = self.gui.as_mut()
        {
            gui.gamepad.clear();
        }
        Some(slot)
    }

    /// Player slot (0 = 1P, 1 = 2P) of the opened gamepad `which`.
    pub(crate) fn gamepad_slot(&self, which: u32) -> Option<usize> {
        self.gamepads
            .iter()
            .position(|pad| pad.as_ref().is_some_and(|pad| pad.instance_id() == which))
    }

    /// Opens the raw joystick `which` as the flight stick when SDL has
    /// no gamepad mapping for it. Mapped devices (Xbox pads) arrive as
    /// gamepads instead and are ignored here, so one device never
    /// drives the game twice.
    pub(crate) fn open_joystick(&mut self, which: u32) {
        if joystick::is_gamepad(which) || self.flight_stick.is_some() {
            return;
        }
        match Joystick::open(which) {
            Ok(stick) => {
                info!(
                    "Flight stick connected (instance {which}): {}",
                    stick.name()
                );
                self.flight_stick = Some(stick);
            }
            Err(error) => warn!("Failed to open joystick {which}: {error}"),
        }
    }

    /// Closes the flight stick `which`. Returns whether it was open.
    pub(crate) fn close_joystick(&mut self, which: u32) -> bool {
        if self.is_flight_stick(which) {
            self.flight_stick = None;
            true
        } else {
            false
        }
    }

    /// Whether `which` is the opened flight stick.
    pub(crate) fn is_flight_stick(&self, which: u32) -> bool {
        self.flight_stick
            .as_ref()
            .is_some_and(|stick| stick.instance_id() == which)
    }

    /// Whether a gamepad is connected in player `slot`.
    pub(crate) fn gamepad_connected(&self, slot: usize) -> bool {
        self.gamepads.get(slot).is_some_and(Option::is_some)
    }

    /// The screen coordinates of one logical unit of the user interface on
    /// the window.
    pub(crate) fn screen_units_per_logical_unit(&self) -> f32 {
        screen_units_per_logical_unit(self.window.display_scale(), self.window.pixel_density())
    }

    /// Sets the minimum size of the manager window for the scale of its
    /// display, inside the usable area of the display.
    pub(crate) fn apply_manager_minimum_size(&self) {
        let minimum = manager_minimum_size(
            self.screen_units_per_logical_unit(),
            self.window.display_usable_size(),
        );
        self.set_minimum_size(minimum);
    }

    /// Sets the minimum size of the window of a game session.
    pub(crate) fn apply_session_minimum_size(&self) {
        self.set_minimum_size(SESSION_MINIMUM_WINDOW_SIZE);
    }

    /// Sets the minimum size of the window to `size` in screen coordinates.
    fn set_minimum_size(&self, (width, height): (u32, u32)) {
        if let Err(error) = self.window.set_minimum_size(width, height) {
            warn!("Failed to set the minimum window size {width} x {height}: {error}");
        }
    }

    /// Takes the size and the scale of the window into the user interface.
    pub(crate) fn update_gui_window(&mut self) {
        if let Some(gui) = self.gui.as_mut() {
            gui.update_window(&self.window);
        }
    }

    /// Whether the right Ctrl key is held.
    pub(crate) fn right_control_held(&self) -> bool {
        self.right_control_held
    }

    /// Records whether the right Ctrl key is held. On Windows the window
    /// grabs the keyboard while the key is held.
    pub(crate) fn set_right_control_held(&mut self, held: bool) {
        if held == self.right_control_held {
            return;
        }
        self.right_control_held = held;
        if !GRAB_KEYBOARD_WITH_RIGHT_CONTROL {
            return;
        }
        if let Err(error) = self.window.set_keyboard_grab(held) {
            warn!("Failed to set the keyboard grab to {held}: {error}");
        }
    }

    /// Locks the window to `aspect` in windowed mode, or frees it with
    /// `None` (the manager). The ratio is remembered while fullscreen,
    /// where the lock is cleared so the window can be the whole display;
    /// `set_fullscreen(false)` re-applies it. A session that starts in
    /// fullscreen therefore still gets its 4:3 lock when the user drops
    /// back to a window (before this, such a session never locked and
    /// the window could be dragged to any shape).
    pub(crate) fn set_window_aspect(&mut self, aspect: Option<f32>) {
        self.window_aspect = aspect;
        self.apply_window_aspect();
    }

    /// Applies or clears the SDL aspect-ratio lock for the current
    /// fullscreen state and remembered ratio.
    fn apply_window_aspect(&self) {
        let result = match (self.window_aspect, self.fullscreen) {
            (Some(ratio), false) => self.window.set_aspect_ratio(ratio),
            _ => self.window.clear_aspect_ratio(),
        };
        if let Err(error) = result {
            warn!("Failed to set the window aspect ratio lock: {error}");
        }
    }

    /// Switches the window into or out of fullscreen mode. Entering
    /// fullscreen clears the aspect lock (the window becomes the whole
    /// display; the 4:3 picture is pillarboxed by the present layer),
    /// leaving it restores the lock.
    pub(crate) fn set_fullscreen(&mut self, fullscreen: bool) {
        if let Err(error) = self.window.set_fullscreen(fullscreen) {
            warn!("Failed to toggle fullscreen: {error}");
        } else {
            self.fullscreen = fullscreen;
            self.apply_window_aspect();
        }
    }

    /// The size and the fullscreen state of the window.
    pub(crate) fn window_state(&self) -> WindowState {
        WindowState {
            size: self.window.size(),
            fullscreen: self.fullscreen,
        }
    }

    /// Restores the fullscreen state of `state` and, in windowed mode, its
    /// size.
    pub(crate) fn restore_window_state(&mut self, state: WindowState) {
        if state.fullscreen != self.fullscreen {
            self.set_fullscreen(state.fullscreen);
        }
        if state.fullscreen || self.window.size() == state.size {
            return;
        }
        let (width, height) = state.size;
        if let Err(error) = self.window.set_size(width, height) {
            warn!("Failed to restore the window size {width} x {height}: {error}");
        }
    }

    /// Whether the GUI is available. Logs once when it is not.
    pub(crate) fn gui_available(&mut self) -> bool {
        if self.gui.is_some() {
            return true;
        }
        if !self.gui_disabled_reported {
            warn!("The in-game overlays are unavailable because the GUI font did not load");
            self.gui_disabled_reported = true;
        }
        false
    }
}

/// The size of a new window for `aspect_mode`.
pub(crate) fn initial_window_size(aspect_mode: AspectMode) -> (u32, u32) {
    let initial_height = match aspect_mode {
        AspectMode::Aspect4By3 => INITIAL_WINDOW_HEIGHT_ASPECT_4_BY_3,
        AspectMode::Aspect1By1 => INITIAL_WINDOW_HEIGHT_ASPECT_1_BY_1,
    };
    (INITIAL_WINDOW_WIDTH, initial_height)
}

/// The size of a window of `requested` size on a display with the usable
/// area `usable`. A window that does not fit shrinks with its aspect ratio
/// to the fill part of the display, and never below `minimum`. Every size is
/// in screen coordinates.
pub(crate) fn fit_window_size(
    requested: (u32, u32),
    usable: Option<(u32, u32)>,
    minimum: (u32, u32),
) -> (u32, u32) {
    let Some((usable_width, usable_height)) = usable else {
        return requested;
    };
    let (width, height) = requested;
    let room_width = usable_width as f32 * DISPLAY_FILL;
    // The client height plus the decorations must fit the usable
    // height; the decoration reserve replaces the fill margin on this
    // axis so the picture stays as large as possible while the whole
    // decorated window (title bar included) fits, top and bottom.
    let room_height = usable_height.saturating_sub(WINDOW_DECORATION_HEIGHT) as f32;
    let factor = (room_width / width as f32).min(room_height / height as f32);
    if factor >= 1.0 {
        return requested;
    }
    // Shrink uniformly, then grow uniformly back up to the minimum if
    // needed. Clamping each axis to the minimum separately broke the
    // aspect ratio whenever only one axis hit its minimum (a 4:3
    // request on a 1280x720 display became 960x612), so the window was
    // not 4:3 and the picture letterboxed inside it.
    let scaled_width = width as f32 * factor;
    let scaled_height = height as f32 * factor;
    let grow = (minimum.0 as f32 / scaled_width)
        .max(minimum.1 as f32 / scaled_height)
        .max(1.0);
    (
        (scaled_width * grow).round() as u32,
        (scaled_height * grow).round() as u32,
    )
}

/// Whether the frames of the machine of `config` need the large native target.
pub(crate) fn wants_large_native_target(config: &EmulatorConfig) -> bool {
    config.graphicboard != GraphicboardType::None || config.target.wants_large_native_surface()
}

/// The window aspect ratio of `aspect_mode`.
pub(crate) fn aspect_ratio_for_mode(aspect_mode: AspectMode) -> f32 {
    match aspect_mode {
        AspectMode::Aspect4By3 => 4.0 / 3.0,
        AspectMode::Aspect1By1 => 16.0 / 10.0,
    }
}

/// The display aspect mode of the graphics engine for `aspect_mode`.
pub(crate) fn graphics_display_aspect_mode(aspect_mode: AspectMode) -> DisplayAspectMode {
    match aspect_mode {
        AspectMode::Aspect4By3 => DisplayAspectMode::Aspect4By3,
        AspectMode::Aspect1By1 => DisplayAspectMode::Aspect1By1,
    }
}

/// The scaling of the graphics engine for `mode`.
pub(crate) fn graphics_scaling(mode: ScalingMode) -> Scaling {
    match mode {
        ScalingMode::Nearest => Scaling::Nearest,
        ScalingMode::Bilinear => Scaling::Bilinear,
        ScalingMode::Pixelart => Scaling::Pixelart,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::test_support::first_model_config;

    /// Verifies that a window shrinks with its aspect ratio to the display and keeps the minimum size.
    #[test]
    fn a_window_shrinks_with_its_aspect_ratio_to_fit_the_display() {
        let minimum = MINIMUM_WINDOW_SIZE;
        assert_eq!(fit_window_size((1280, 800), None, minimum), (1280, 800));
        assert_eq!(
            fit_window_size((1280, 800), Some((2560, 1400)), minimum),
            (1280, 800)
        );
        assert_eq!(
            fit_window_size((1280, 960), Some((1920, 1000)), minimum),
            (1248, 936)
        );
        assert_eq!(
            fit_window_size((1280, 800), Some((800, 500)), minimum),
            minimum
        );
        assert_eq!(
            fit_window_size(
                (1920, 1200),
                Some((1920, 1050)),
                logical_to_screen(MINIMUM_WINDOW_SIZE, 1.5)
            ),
            (1578, 986)
        );
    }

    /// Verifies the conversion from logical units into screen coordinates on X11, Wayland and macOS style scales.
    #[test]
    fn logical_units_convert_into_screen_coordinates() {
        let x11 = screen_units_per_logical_unit(1.5, 1.0);
        assert_eq!(x11, 1.5);
        assert_eq!(logical_to_screen(MINIMUM_WINDOW_SIZE, x11), (1536, 960));
        assert_eq!(logical_to_screen(MANAGER_WINDOW_SIZE, x11), (1920, 1200));
        let wayland = screen_units_per_logical_unit(1.5, 1.5);
        assert_eq!(
            logical_to_screen(MINIMUM_WINDOW_SIZE, wayland),
            MINIMUM_WINDOW_SIZE
        );
        let retina = screen_units_per_logical_unit(2.0, 2.0);
        assert_eq!(logical_to_screen(MANAGER_WINDOW_SIZE, retina), (1280, 800));
        let odd = screen_units_per_logical_unit(1.25, 1.0);
        assert_eq!(logical_to_screen((961, 601), odd), (1202, 752));
        assert_eq!(screen_units_per_logical_unit(0.0, f32::NAN), 1.0);
        let (width, height) = logical_to_screen(MINIMUM_WINDOW_SIZE, x11);
        let (minimum_width, minimum_height) = MINIMUM_WINDOW_SIZE;
        assert!(width as f32 / x11 >= minimum_width as f32);
        assert!(height as f32 / x11 >= minimum_height as f32);
    }

    /// Verifies that the minimum size of the manager keeps inside a small display at the display scale 1.5.
    #[test]
    fn the_manager_minimum_keeps_inside_the_display() {
        let scaled = logical_to_screen(MINIMUM_WINDOW_SIZE, 1.5);
        assert_eq!(manager_minimum_size(1.5, None), scaled);
        assert_eq!(manager_minimum_size(1.5, Some((2560, 1400))), scaled);
        assert_eq!(manager_minimum_size(1.5, Some((1366, 768))), (1366, 768));
        assert_eq!(
            manager_minimum_size(1.0, Some((1366, 768))),
            MINIMUM_WINDOW_SIZE
        );
    }

    /// Verifies that a game session keeps its 4:3 window of 1280 x 960 at the display scale 1.5, where the manager minimum is wider.
    #[test]
    fn a_session_keeps_its_window_at_the_display_scale_one_and_a_half() {
        let requested = initial_window_size(AspectMode::Aspect4By3);
        assert_eq!(requested, (1280, 960));
        let usable = Some((2560, 1400));
        assert_eq!(
            fit_window_size(requested, usable, SESSION_MINIMUM_WINDOW_SIZE),
            (1280, 960)
        );
        let manager_minimum = manager_minimum_size(1.5, usable);
        assert!(manager_minimum.0 > requested.0);
        assert!(SESSION_MINIMUM_WINDOW_SIZE.0 <= requested.0);
        assert!(SESSION_MINIMUM_WINDOW_SIZE.1 <= requested.1);
    }

    /// Verifies that a graphics board selects the large native target.
    #[test]
    fn a_graphic_board_needs_the_large_native_target() {
        let config = first_model_config();
        let large = config.target.wants_large_native_surface();
        assert_eq!(wants_large_native_target(&config), large);
        let with_board = EmulatorConfig {
            graphicboard: GraphicboardType::Ga1280a,
            ..config
        };
        assert!(wants_large_native_target(&with_board));
    }

    /// Verifies the RetroX68K 4:3 window rule on common displays: the
    /// fitted session window is 4:3 (within one pixel of rounding) and
    /// never below the 4:3 minimum, including the 1280x720 and
    /// 1366x768 displays where the old per-axis clamp broke the ratio.
    #[test]
    fn a_session_window_fits_displays_at_4_by_3() {
        let requested = initial_window_size(AspectMode::Aspect4By3);
        for usable in [
            (1920, 1040), // 1920x1080 minus task bar
            (1920, 1080),
            (1600, 860),
            (1366, 728), // 1366x768 minus task bar
            (1280, 680), // 1280x720 minus task bar
            (1024, 560),
            (800, 480),
        ] {
            let (width, height) =
                fit_window_size(requested, Some(usable), SESSION_MINIMUM_WINDOW_SIZE);
            assert!(
                (width as f32 / height as f32 - 4.0 / 3.0).abs() < 0.01,
                "usable {usable:?} gave {width}x{height}, not 4:3"
            );
            assert!(width >= SESSION_MINIMUM_WINDOW_SIZE.0);
            assert!(height >= SESSION_MINIMUM_WINDOW_SIZE.1);
        }
        // Exact sizes: on a 1080p-class display the full 1280x960
        // client fits once the decoration height is reserved
        // (960 + 64 <= 1040 usable), so neither the top nor the bottom
        // edge is pushed off; a 720p display keeps a full 4:3 window
        // whose client plus decorations fits the usable height.
        assert_eq!(
            fit_window_size(requested, Some((1920, 1040)), SESSION_MINIMUM_WINDOW_SIZE),
            (1280, 960)
        );
        assert_eq!(
            fit_window_size(requested, Some((1280, 680)), SESSION_MINIMUM_WINDOW_SIZE),
            (821, 616)
        );
        for usable in [(1920, 1040), (1366, 728), (1280, 680)] {
            let (_, height) = fit_window_size(requested, Some(usable), SESSION_MINIMUM_WINDOW_SIZE);
            assert!(
                height + WINDOW_DECORATION_HEIGHT <= usable.1,
                "usable {usable:?} client height {height} plus decorations overflows"
            );
        }
        assert_eq!(
            fit_window_size(requested, Some((800, 480)), SESSION_MINIMUM_WINDOW_SIZE),
            SESSION_MINIMUM_WINDOW_SIZE
        );
        assert_eq!(SESSION_MINIMUM_WINDOW_SIZE, (800, 600));
    }

    #[test]
    fn a_new_window_has_the_locked_aspect_ratio() {
        for mode in [AspectMode::Aspect4By3, AspectMode::Aspect1By1] {
            let (width, height) = initial_window_size(mode);
            assert_eq!(width as f32 / height as f32, aspect_ratio_for_mode(mode));
        }
    }
}
