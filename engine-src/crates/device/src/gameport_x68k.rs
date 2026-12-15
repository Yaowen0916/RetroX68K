//! X68000 joystick pad types (PPI ports A/B).
//!
//! The pad protocol itself lives in `machine_x68k` (PPI glue); this type
//! is shared so configuration can name it without the X68K feature.

/// Pad type plugged into the X68000 PPI joystick ports.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum X68kPadType {
    /// Normal X68000 two-button pad (default).
    #[default]
    TwoButton,
    /// Mega Drive 6-button pad via the Chernobyl adapter wiring:
    /// PPI port C bit 4/5 drives SELECT and pages the extra buttons.
    MegaDrive6,
    /// Capcom 6-button layout (CPSF-MD): same MD6 PPI paging protocol,
    /// host layout punches X/Y/RB, kicks A/B/RT.
    Capcom6,
}

impl std::str::FromStr for X68kPadType {
    type Err = String;

    fn from_str(text: &str) -> Result<Self, Self::Err> {
        match text.to_ascii_lowercase().as_str() {
            "2button" | "2" | "two" => Ok(Self::TwoButton),
            "md6" | "6" | "6button" => Ok(Self::MegaDrive6),
            "capcom6" | "cpsf-md" | "cpsf" => Ok(Self::Capcom6),
            _ => Err(format!(
                "unknown X68000 pad type '{text}', expected 2button, md6 or capcom6"
            )),
        }
    }
}

impl std::fmt::Display for X68kPadType {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(match self {
            Self::TwoButton => "2button",
            Self::MegaDrive6 => "md6",
            Self::Capcom6 => "capcom6",
        })
    }
}
