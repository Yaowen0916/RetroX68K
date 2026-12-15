//! Raw joystick access for devices SDL has no gamepad mapping for,
//! such as flight sticks (Thrustmaster T.16000M and similar). The
//! gamepad subsystem initialization also initializes joysticks
//! (`SDL_INIT_GAMEPAD` implies `SDL_INIT_JOYSTICK`), so no separate
//! subsystem object is needed here.

use std::ffi::CStr;

use sdl3_sys::{gamepad as gamepad_ffi, joystick as ffi};

use crate::Error;

/// Whether the joystick `instance_id` has an SDL gamepad mapping.
/// Devices without one (flight sticks, throttles, pedals) never raise
/// gamepad events and must be opened as raw joysticks instead.
pub fn is_gamepad(instance_id: u32) -> bool {
    // Safety: SDL accepts any instance ID and answers false for
    // unknown or unmapped devices.
    unsafe { gamepad_ffi::SDL_IsGamepad(ffi::SDL_JoystickID(instance_id)) }
}

/// An opened raw joystick. Calls `SDL_CloseJoystick` on drop.
pub struct Joystick {
    handle: *mut ffi::SDL_Joystick,
    instance_id: u32,
    name: String,
}

impl Joystick {
    /// Opens the raw joystick `instance_id`.
    pub fn open(instance_id: u32) -> Result<Self, Error> {
        // Safety: A valid instance ID is passed; SDL returns NULL on failure.
        let handle = unsafe { ffi::SDL_OpenJoystick(ffi::SDL_JoystickID(instance_id)) };
        if handle.is_null() {
            return Err(crate::get_error());
        }
        // Safety: The handle is open; SDL owns the name string.
        let name_ptr = unsafe { ffi::SDL_GetJoystickName(handle) };
        let name = if name_ptr.is_null() {
            String::new()
        } else {
            // Safety: SDL returns a NUL-terminated UTF-8 string.
            unsafe { CStr::from_ptr(name_ptr) }
                .to_string_lossy()
                .into_owned()
        };
        Ok(Self {
            handle,
            instance_id,
            name,
        })
    }

    /// Returns the joystick instance ID this joystick was opened with.
    pub fn instance_id(&self) -> u32 {
        self.instance_id
    }

    /// Returns the device name reported by SDL, e.g. a flight stick model.
    pub fn name(&self) -> &str {
        &self.name
    }
}

impl Drop for Joystick {
    fn drop(&mut self) {
        // Safety: The handle came from SDL_OpenJoystick and is closed once.
        unsafe { ffi::SDL_CloseJoystick(self.handle) }
    }
}
