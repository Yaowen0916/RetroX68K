//! The `neetan` binary entry point.

#![cfg_attr(windows, windows_subsystem = "windows")]
#![deny(unsafe_code)]

use common::{
    error, info,
    log::{Level, initialize_logger},
};
use user_interface::{CARGO_PKG_VERSION, GAME_NAME};

#[cfg(debug_assertions)]
const DEFAULT_LOG_LEVEL: Level = Level::Debug;

#[cfg(not(debug_assertions))]
const DEFAULT_LOG_LEVEL: Level = Level::Info;

#[cfg(windows)]
#[allow(unsafe_code)]
mod windows_console {
    const ATTACH_PARENT_PROCESS: u32 = u32::MAX;

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn AttachConsole(process_id: u32) -> i32;
    }

    /// Attaches the process to the console of its parent process, if the parent has one.
    ///
    /// The binary uses the Windows GUI subsystem and starts without a console. A start from a
    /// terminal keeps the log and the output of the disk image tools visible in that terminal.
    pub fn attach_parent_console() {
        // SAFETY: AttachConsole takes a plain process id and has no memory safety requirements.
        unsafe {
            AttachConsole(ATTACH_PARENT_PROCESS);
        }
    }
}

/// Shows an engine failure to the player instead of hiding it in a
/// console nobody sees (GUI subsystem). Known media errors get a
/// Chinese explanation first; the original error stays below for
/// diagnosis. SUPER/XVI rejecting a SASI HDF before IPL looked like
/// "cannot boot" precisely because this was swallowed.
#[cfg(windows)]
#[allow(unsafe_code)]
fn show_error(error: &str) {
    #[link(name = "user32")]
    unsafe extern "system" {
        fn MessageBoxW(
            hwnd: *mut std::ffi::c_void,
            text: *const u16,
            caption: *const u16,
            kind: u32,
        ) -> i32;
    }
    let lower = error.to_ascii_lowercase();
    let hint = if lower.contains("sasi") || lower.contains("10441728")
        || lower.contains("20748288") || lower.contains("41496576")
    {
        "這是 SASI 硬碟映像（原版 X68000 用），SUPER/XVI 的 SCSI 不能讀。請回啟動器 F2 改原版機型，或換 SCSI 格式映像；補零變大不是轉換。"
    } else if lower.contains("128") && lower.contains("multiple")
        || lower.contains("sector size") || lower.contains("raw")
    {
        "硬碟映像尺寸/格式不符：SUPER/XVI SCSI 映像須為 512-byte sector、128 KiB 倍數；SASI 10/20/40MB 映像不能直接用。"
    } else if lower.contains("no such file") || lower.contains("not found")
        || lower.contains("cannot open") || lower.contains("failed to open")
    {
        "找不到檔案：請確認遊戲映像、BIOS（engines\\roms\\x68k\\）與 MT-32 ROM 都放在正確位置，再按 F5 重新掃描。"
    } else if lower.contains("rom") || lower.contains("bios") {
        "BIOS/ROM 缺檔或尺寸不對：IPL+CGROM 放 engines\\roms\\x68k\\，SUPER/XVI 另需 SCSI ROM，MT-32 ROM 放 engines\\roms\\mt32\\。"
    } else {
        "引擎啟動失敗，原始錯誤如下。請把這段文字連同遊戲代號回報，不要只說開不了機。"
    };
    let text: Vec<u16> = format!("{hint}\n\n原始錯誤：\n{error}")
        .encode_utf16()
        .chain(std::iter::once(0))
        .collect();
    let caption: Vec<u16> = "RetroX68K 引擎錯誤"
        .encode_utf16()
        .chain(std::iter::once(0))
        .collect();
    // SAFETY: null hwnd and NUL-terminated UTF-16 buffers.
    unsafe {
        MessageBoxW(
            std::ptr::null_mut(),
            text.as_ptr(),
            caption.as_ptr(),
            0x0000_0030, // MB_ICONWARNING
        );
    }
}

#[cfg(not(windows))]
fn show_error(_error: &str) {}

fn main() {
    // fix3: do not attach the parent console by default. When the
    // RetroX68K launcher (or Explorer) starts the engine, attaching
    // showed a black console window in front of the game and stole
    // keyboard focus. Opt in with RETROX68K_CONSOLE=1 for debugging.
    #[cfg(windows)]
    if std::env::var_os("RETROX68K_CONSOLE").is_some_and(|v| v == "1") {
        windows_console::attach_parent_console();
    }

    initialize_logger(DEFAULT_LOG_LEVEL, vec![]);

    let action = match user_interface::config::parse_args() {
        Ok(action) => action,
        Err(error) => {
            error!("{error:#}");
            show_error(&format!("{error:#}"));
            std::process::exit(1);
        }
    };

    match action {
        user_interface::config::Action::Run(config, key_overrides, gui_resources, ipc) => {
            info!("{GAME_NAME}");
            info!("Build version: {CARGO_PKG_VERSION}");

            if let Err(error) = user_interface::run(*config, key_overrides, gui_resources, ipc) {
                error!("Error while executing the emulator: {error:#}");
                show_error(&format!("{error:#}"));
                std::process::exit(1);
            }
        }
        user_interface::config::Action::Manager(start) => {
            info!("{GAME_NAME}");
            info!("Build version: {CARGO_PKG_VERSION}");

            if let Err(error) = user_interface::run_manager(*start) {
                error!("Error while executing the game manager: {error:#}");
                std::process::exit(1);
            }
        }
        user_interface::config::Action::CreateFdd { path, fdd_type } => {
            if let Err(error) = user_interface::create::create_fdd_image(&path, fdd_type) {
                error!("{error:#}");
                std::process::exit(1);
            }
        }
        user_interface::config::Action::CreateHdd { path, hdd_type } => {
            if let Err(error) = user_interface::create::create_hdd_image(&path, hdd_type) {
                error!("{error:#}");
                std::process::exit(1);
            }
        }
        user_interface::config::Action::ConvertHdd { input, output } => {
            if let Err(error) = user_interface::convert::convert_hdd_image(&input, &output) {
                error!("{error:#}");
                std::process::exit(1);
            }
        }
        user_interface::config::Action::Copy { source, dest } => {
            if let Err(error) = user_interface::copy::copy(source, dest) {
                error!("{error:#}");
                std::process::exit(1);
            }
        }
    }
}
