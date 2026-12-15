//! Analog stick to mouse velocity for mouse games (After Burner II).
//!
//! The original game moves the plane with the Sharp mouse (or the
//! Cyber Stick analog controller); a digital pad and the keyboard
//! cannot move it at all. A modern analog stick therefore has to
//! synthesize mouse movement: the deflection is a velocity, not a
//! position, because the guest only ever receives relative mouse
//! deltas (SCC packets, each axis clamped to -128..=127 per poll).
//! Holding the stick right keeps sending rightward deltas, exactly
//! like dragging the mouse right without lifting it; releasing the
//! stick stops the plane where it is. The same mapping serves the
//! Xbox left stick and a flight stick's X/Y axes.

/// Radial dead zone: deflections below this magnitude are center
/// noise (a resting flight stick never reads exactly zero).
const DEADZONE: f32 = 6000.0;

/// Mouse counts per second at full deflection. The guest screen is
/// 384 dots wide, so full deflection crosses it in about half a
/// second; per 60 Hz poll that is 14 counts, far below the packet
/// clamp. Fine corrections near the center stay slow through the
/// expo curve below.
const MAX_COUNTS_PER_SECOND: f32 = 840.0;

/// Expo exponent: softens the center for lock-on precision while
/// keeping full travel fast, like the Cyber Stick's long throw.
const EXPO: f32 = 1.6;

/// Converts a stick deflection (`x`, `y` in -32768..=32767, Y down
/// positive as SDL reports it) into mouse counts for `dt_seconds`.
/// Pulling a flight stick back (Y negative) sends the mouse up,
/// which climbs in After Burner II, matching the arcade stick.
pub(super) fn stick_mouse_delta(x: i16, y: i16, dt_seconds: f32) -> (f32, f32) {
    let (x, y) = (f32::from(x), f32::from(y));
    let magnitude = x.hypot(y);
    if magnitude <= DEADZONE || dt_seconds <= 0.0 {
        return (0.0, 0.0);
    }
    let travel = ((magnitude - DEADZONE) / (32767.0 - DEADZONE)).min(1.0);
    let speed = travel.powf(EXPO) * MAX_COUNTS_PER_SECOND;
    let scale = speed * dt_seconds / magnitude;
    (x * scale, y * scale)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn center_noise_is_dead() {
        assert_eq!(stick_mouse_delta(0, 0, 1.0 / 60.0), (0.0, 0.0));
        assert_eq!(stick_mouse_delta(4000, -4000, 1.0 / 60.0), (0.0, 0.0));
    }

    #[test]
    fn full_deflection_crosses_the_screen_in_about_half_a_second() {
        let (dx, dy) = stick_mouse_delta(32767, 0, 0.5);
        assert!((dx - 420.0).abs() < 1.0, "dx={dx}");
        assert_eq!(dy, 0.0);
        // One 60 Hz poll stays far below the 127-count packet clamp.
        let (dx, _) = stick_mouse_delta(32767, 0, 1.0 / 60.0);
        assert!(dx > 10.0 && dx < 20.0, "dx={dx}");
    }

    #[test]
    fn pulling_back_climbs_and_the_center_is_soft() {
        let (_, dy) = stick_mouse_delta(0, -32768, 1.0 / 60.0);
        assert!(dy < -10.0, "dy={dy}");
        // Half deflection is much less than half speed (expo).
        let (half, _) = stick_mouse_delta(16384, 0, 1.0);
        let (full, _) = stick_mouse_delta(32767, 0, 1.0);
        assert!(half < full * 0.35, "half={half} full={full}");
        assert!(half > 0.0);
    }

    #[test]
    fn diagonal_keeps_direction_and_speed() {
        let (dx, dy) = stick_mouse_delta(23170, 23170, 1.0);
        assert!((dx - dy).abs() < 0.01);
        assert!((dx.hypot(dy) - MAX_COUNTS_PER_SECOND).abs() < 5.0);
    }
}
