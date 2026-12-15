//! The removable media of a session and its media dialog.

use std::convert::Infallible;

use common::{error, info};
use gui::component::{Status, run};
use stack_vec::StackVec;

use super::{Session, overlay::SessionOverlay};
use crate::{
    host::Host,
    media_dialog::{
        Drive, DriveMedia, Drives, HotkeyAction, MAXIMUM_DRIVES, MediaChoice, MediaDialog,
        available_drives, hotkey_action,
    },
};

impl Session {
    /// Writes the floppy disks back and ejects the floppy of `drive`.
    pub(super) fn eject_floppy(&mut self, drive: usize) {
        self.flush_floppies_before_swap();
        self.machine.eject_floppy(drive);
        match drive {
            0 => self.fdd1_index = None,
            1 => self.fdd2_index = None,
            _ => {}
        }
        info!("Ejected FDD{}", drive + 1);
    }

    /// Writes the floppy disks back and inserts the configured floppy image
    /// `index` into `drive`.
    pub(super) fn select_floppy(&mut self, drive: usize, index: usize) -> Result<(), String> {
        let entries = match drive {
            0 => &self.fdd1_entries,
            1 => &self.fdd2_entries,
            _ => return Err(format!("floppy drive {} is not available", drive + 1)),
        };

        if index >= entries.len() {
            return Err(format!("floppy image index {index} is not available"));
        }

        let path = entries[index].path.clone();
        self.flush_floppies_before_swap();
        match self.machine.insert_floppy_from_path(drive, &path) {
            Ok(description) => {
                info!(
                    "Selected FDD{}: {description} from {}",
                    drive + 1,
                    path.display()
                );
            }
            Err(error) => {
                error!("Failed to select FDD{}: {error}", drive + 1);
                return Err(error);
            }
        }

        match drive {
            0 => self.fdd1_index = Some(index),
            1 => self.fdd2_index = Some(index),
            _ => {}
        }
        Ok(())
    }

    /// Ejects the CD-ROM.
    pub(super) fn eject_cdrom(&mut self) {
        self.machine.eject_cdrom();
        self.cdrom_index = None;
        info!("Ejected CD-ROM");
    }

    /// Inserts the configured CD-ROM image `index`.
    pub(super) fn select_cdrom(&mut self, index: usize) -> Result<(), String> {
        if index >= self.cdrom_entries.len() {
            return Err(format!("CD-ROM image index {index} is not available"));
        }

        let path = &self.cdrom_entries[index].path;
        match self.machine.insert_cdrom(path) {
            Ok(description) => {
                info!("Selected CD-ROM: {description} from {}", path.display());
            }
            Err(error) => {
                error!("Failed to select CD-ROM: {error}");
                return Err(error);
            }
        }

        self.cdrom_index = Some(index);
        Ok(())
    }

    /// Inserts the floppy image at `path` (any host path, not only a
    /// configured swap-list entry) into `drive`. The image joins the
    /// swap list of the drive, so the media dialog and later IPC
    /// commands agree on what is loaded. A missing file changes
    /// nothing: the current disk stays in the drive.
    pub(super) fn mount_floppy_path(
        &mut self,
        drive: usize,
        path: &std::path::Path,
    ) -> Result<(), String> {
        if drive > 1 {
            return Err(format!("floppy drive {} is not available", drive + 1));
        }
        if !path.is_file() {
            return Err(format!("floppy image not found: {}", path.display()));
        }
        self.flush_floppies_before_swap();
        match self.machine.insert_floppy_from_path(drive, path) {
            Ok(description) => {
                info!(
                    "Mounted FDD{}: {description} from {}",
                    drive + 1,
                    path.display()
                );
            }
            Err(error) => {
                error!("Failed to mount FDD{}: {error}", drive + 1);
                return Err(error);
            }
        }
        let entries = match drive {
            0 => &mut self.fdd1_entries,
            _ => &mut self.fdd2_entries,
        };
        let index = match entries.iter().position(|entry| entry.path == path) {
            Some(index) => index,
            None => {
                entries.push(crate::media_dialog::ImageEntry::new(path.to_path_buf()));
                entries.len() - 1
            }
        };
        match drive {
            0 => self.fdd1_index = Some(index),
            _ => self.fdd2_index = Some(index),
        }
        Ok(())
    }

    /// Inserts the CD-ROM image at `path` (any host path). See
    /// [`Session::mount_floppy_path`] for the swap-list rule.
    pub(super) fn mount_cdrom_path(&mut self, path: &std::path::Path) -> Result<(), String> {
        if !path.is_file() {
            return Err(format!("CD-ROM image not found: {}", path.display()));
        }
        match self.machine.insert_cdrom(path) {
            Ok(description) => {
                info!("Mounted CD-ROM: {description} from {}", path.display());
            }
            Err(error) => {
                error!("Failed to mount CD-ROM: {error}");
                return Err(error);
            }
        }
        let index = match self
            .cdrom_entries
            .iter()
            .position(|entry| entry.path == path)
        {
            Some(index) => index,
            None => {
                self.cdrom_entries
                    .push(crate::media_dialog::ImageEntry::new(path.to_path_buf()));
                self.cdrom_entries.len() - 1
            }
        };
        self.cdrom_index = Some(index);
        Ok(())
    }

    /// The loaded image path of one slot for the IPC status reply, or
    /// `-` when the slot is empty.
    fn slot_path(entries: &[crate::media_dialog::ImageEntry], index: Option<usize>) -> String {
        index
            .and_then(|index| entries.get(index))
            .map(|entry| entry.path.display().to_string())
            .unwrap_or_else(|| "-".to_owned())
    }

    /// Executes one IPC command line (see `crate::ipc` for the
    /// protocol) and returns the reply line. This runs only on the
    /// session main loop; the socket threads queue, never execute.
    /// HDD slots are reported but refuse mount/eject: a write-through
    /// image must not be swapped under the running guest.
    pub(crate) fn execute_ipc(&mut self, line: &str) -> String {
        let line = line.trim();
        if line == "ping" {
            return "ok pong".to_owned();
        }
        if line == "status" {
            let hdd1 = self
                .config
                .hdd1
                .as_ref()
                .map(|path| path.display().to_string())
                .unwrap_or_else(|| "-".to_owned());
            let hdd2 = self
                .config
                .hdd2
                .as_ref()
                .map(|path| path.display().to_string())
                .unwrap_or_else(|| "-".to_owned());
            return format!(
                "ok\tboot\t{}\tfd1\t{}\tfd2\t{}\thdd1\t{}\thdd2\t{}\tcd\t{}",
                self.boot_slot,
                Self::slot_path(&self.fdd1_entries, self.fdd1_index),
                Self::slot_path(&self.fdd2_entries, self.fdd2_index),
                hdd1,
                hdd2,
                Self::slot_path(&self.cdrom_entries, self.cdrom_index),
            );
        }
        let mut parts = line.splitn(3, ' ');
        let verb = parts.next().unwrap_or_default();
        let slot = parts.next().unwrap_or_default();
        let rest = parts.next().unwrap_or_default().trim();
        match (verb, slot) {
            ("eject", "fd1") => {
                self.eject_floppy(0);
                "ok eject fd1".to_owned()
            }
            ("eject", "fd2") => {
                self.eject_floppy(1);
                "ok eject fd2".to_owned()
            }
            ("eject", "cd") => {
                self.eject_cdrom();
                "ok eject cd".to_owned()
            }
            ("mount", "fd1") | ("mount", "fd2") if !rest.is_empty() => {
                let drive = usize::from(slot == "fd2");
                match self.mount_floppy_path(drive, std::path::Path::new(rest)) {
                    Ok(()) => format!("ok mount {slot}\t{rest}"),
                    Err(error) => format!("err {error}"),
                }
            }
            ("mount", "cd") if !rest.is_empty() => {
                match self.mount_cdrom_path(std::path::Path::new(rest)) {
                    Ok(()) => format!("ok mount cd\t{rest}"),
                    Err(error) => format!("err {error}"),
                }
            }
            ("mount", "hdd1") | ("mount", "hdd2") | ("eject", "hdd1") | ("eject", "hdd2") => {
                "err hdd-not-removable: stop the game to change a hard disk image".to_owned()
            }
            ("mount", "fd1") | ("mount", "fd2") | ("mount", "cd") => {
                "err mount needs a path".to_owned()
            }
            _ => format!("err unknown-command: {line}"),
        }
    }

    /// Drains the queued IPC commands (at most a frame's worth) and
    /// executes them here, on the session main loop. Called once per
    /// frame by the shell; a no-op without an IPC server.
    pub(crate) fn poll_ipc(&mut self) {
        let Some(server) = self.ipc.as_ref() else {
            return;
        };
        // Collect first: executing needs &mut self, the receiver is
        // borrowed from self.
        let mut pending = Vec::new();
        while pending.len() < 64 {
            match server.requests.try_recv() {
                Ok(request) => pending.push(request),
                Err(_) => break,
            }
        }
        for request in pending {
            let reply = self.execute_ipc(&request.line.clone());
            request.reply(reply);
        }
    }

    /// Ejects the cassette.
    pub(super) fn eject_cassette(&mut self) {
        self.machine.eject_cassette();
        info!("Ejected cassette");
    }

    /// Inserts the configured cassette.
    pub(super) fn select_cassette(&mut self) -> Result<(), String> {
        let path = self
            .config
            .cassette
            .clone()
            .ok_or_else(|| "cassette image is not configured".to_owned())?;
        match self.machine.insert_cassette(&path) {
            Ok(description) => info!("Selected cassette: {description}"),
            Err(error) => {
                error!("Failed to select cassette: {error}");
                return Err(error);
            }
        }
        Ok(())
    }

    /// The removable media drives of the machine, in the tab order of the
    /// media dialog.
    pub(super) fn media_drives(&self) -> Drives {
        let capabilities = self.machine.startup_capabilities();
        available_drives(capabilities.floppy_drives, capabilities.cdrom)
    }

    /// The index of the loaded image of `drive`.
    fn loaded_image(&self, drive: Drive) -> Option<usize> {
        match drive {
            Drive::Floppy(0) => self.fdd1_index,
            Drive::Floppy(_) => self.fdd2_index,
            Drive::CdRom => self.cdrom_index,
        }
    }

    /// Opens the media dialog on the tab of `drive`, switches to that tab or
    /// closes the dialog when it shows that tab already. An open help overlay
    /// gives way to the media dialog.
    pub(super) fn media_hotkey(&mut self, drive: Drive, host: &mut Host) {
        if !host.gui_available() {
            return;
        }
        let drives = self.media_drives();
        let open_tab = match &self.overlay {
            Some(SessionOverlay::Media(dialog)) => Some(dialog.tab()),
            Some(SessionOverlay::Help(_)) | None => None,
        };
        match hotkey_action(&drives, open_tab, drive) {
            HotkeyAction::Open(tab) => self.open_media_dialog(drives, tab, host),
            HotkeyAction::Switch(tab) => {
                let loaded = self.loaded_image(drive);
                if let Some(SessionOverlay::Media(dialog)) = self.overlay.as_mut() {
                    dialog.switch_tab(tab, loaded);
                }
                self.media_pass(host);
            }
            HotkeyAction::Close => self.close_overlay(host),
            HotkeyAction::Unavailable => {
                info!("This machine has no {} drive", drive.log_name());
            }
        }
    }

    /// Opens the media dialog over `drives` on the tab `tab`.
    fn open_media_dialog(&mut self, drives: Drives, tab: usize, host: &mut Host) {
        let loaded = self.loaded_image(drives[tab]);
        let dialog = MediaDialog::new(drives, tab, loaded);
        self.open_overlay(SessionOverlay::Media(Box::new(dialog)), host);
    }

    /// Runs one pass of the media dialog and applies the change that it closes
    /// with.
    pub(super) fn media_pass(&mut self, host: &mut Host) {
        let (Some(gui), Some(SessionOverlay::Media(dialog))) =
            (host.gui.as_mut(), self.overlay.as_mut())
        else {
            return;
        };
        let media: StackVec<DriveMedia, MAXIMUM_DRIVES> = dialog
            .drives()
            .iter()
            .map(|drive| match drive {
                Drive::Floppy(0) => DriveMedia {
                    entries: &self.fdd1_entries,
                    loaded: self.fdd1_index,
                },
                Drive::Floppy(_) => DriveMedia {
                    entries: &self.fdd2_entries,
                    loaded: self.fdd2_index,
                },
                Drive::CdRom => DriveMedia {
                    entries: &self.cdrom_entries,
                    loaded: self.cdrom_index,
                },
            })
            .collect();
        let status = gui.pass(|context| {
            let area = context.bounds();
            run(
                dialog.as_mut(),
                context,
                area,
                &media,
                &mut |never: Infallible| match never {},
            )
        });
        drop(media);
        gui.sync_text_input(&host.window);
        if self.apply_media_status(status) {
            self.close_overlay(host);
        }
    }

    /// Applies the change that the media dialog closes with in `status` and
    /// returns whether the dialog closes.
    fn apply_media_status(&mut self, status: Status<MediaChoice>) -> bool {
        match status {
            Status::Open => false,
            Status::Closed => true,
            Status::Done(MediaChoice::Insert { drive, index }) => {
                let _ = match drive {
                    Drive::Floppy(number) => self.select_floppy(number, index),
                    Drive::CdRom => self.select_cdrom(index),
                };
                true
            }
            Status::Done(MediaChoice::Eject { drive }) => {
                match drive {
                    Drive::Floppy(number) => self.eject_floppy(number),
                    Drive::CdRom => self.eject_cdrom(),
                }
                true
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use std::path::PathBuf;

    use gui::component::Status;

    use super::super::test_support::{CallLog, fake_machine, session_with};
    use crate::media_dialog::{Drive, ImageEntry, MediaChoice};

    /// A session with two images for each floppy drive and the CD-ROM that records into `log`.
    fn session_with_media(log: &CallLog) -> super::Session {
        let mut session = session_with(fake_machine(log));
        session.fdd1_entries = vec![
            ImageEntry::new(PathBuf::from("first-a.d88")),
            ImageEntry::new(PathBuf::from("first-b.d88")),
        ];
        session.fdd2_entries = vec![
            ImageEntry::new(PathBuf::from("second-a.d88")),
            ImageEntry::new(PathBuf::from("second-b.d88")),
        ];
        session.cdrom_entries = vec![
            ImageEntry::new(PathBuf::from("disc-a.cue")),
            ImageEntry::new(PathBuf::from("disc-b.cue")),
        ];
        session
    }

    /// Verifies that an open dialog stays open and changes nothing.
    #[test]
    fn an_open_dialog_stays_open_and_changes_nothing() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        assert!(!session.apply_media_status(Status::Open));
        assert!(log.borrow().is_empty());
        assert_eq!(session.fdd1_index, None);
        assert_eq!(session.fdd2_index, None);
        assert_eq!(session.cdrom_index, None);
    }

    /// Verifies that a closed dialog closes without a change of the media.
    #[test]
    fn a_closed_dialog_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        assert!(session.apply_media_status(Status::Closed));
        assert!(log.borrow().is_empty());
    }

    /// Verifies that an insert into floppy drive 1 selects its image and closes.
    #[test]
    fn an_insert_into_floppy_drive_one_selects_its_image_and_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        let choice = MediaChoice::Insert {
            drive: Drive::Floppy(0),
            index: 1,
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert_eq!(*log.borrow(), ["floppies", "insert floppy 0"]);
        assert_eq!(session.fdd1_index, Some(1));
        assert_eq!(session.fdd2_index, None);
    }

    /// Verifies that an insert of an image that is not available changes nothing and still closes.
    #[test]
    fn a_failed_insert_still_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        let choice = MediaChoice::Insert {
            drive: Drive::Floppy(0),
            index: 5,
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert!(log.borrow().is_empty());
        assert_eq!(session.fdd1_index, None);
    }

    /// Verifies that an insert into floppy drive 2 selects its image and closes.
    #[test]
    fn an_insert_into_floppy_drive_two_selects_its_image_and_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        let choice = MediaChoice::Insert {
            drive: Drive::Floppy(1),
            index: 0,
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert_eq!(*log.borrow(), ["floppies", "insert floppy 1"]);
        assert_eq!(session.fdd1_index, None);
        assert_eq!(session.fdd2_index, Some(0));
    }

    /// Verifies that an insert into the CD-ROM drive selects its image and closes.
    #[test]
    fn an_insert_into_the_cdrom_drive_selects_its_image_and_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        let choice = MediaChoice::Insert {
            drive: Drive::CdRom,
            index: 1,
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert_eq!(*log.borrow(), ["insert cdrom"]);
        assert_eq!(session.cdrom_index, Some(1));
    }

    /// Verifies that an eject of a floppy drive ejects its disk and closes.
    #[test]
    fn an_eject_of_a_floppy_drive_ejects_and_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        session.fdd1_index = Some(0);
        session.fdd2_index = Some(1);
        let choice = MediaChoice::Eject {
            drive: Drive::Floppy(1),
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert_eq!(*log.borrow(), ["floppies", "eject floppy 1"]);
        assert_eq!(session.fdd1_index, Some(0));
        assert_eq!(session.fdd2_index, None);
    }

    /// Verifies the IPC status reply shape: boot slot plus one
    /// tab-separated path (or `-`) per slot, HDDs included.
    #[test]
    fn ipc_status_reports_every_slot() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        session.boot_slot = "fd1";
        session.fdd1_index = Some(1);
        session.config.hdd1 = Some(PathBuf::from("game.hdf"));
        assert_eq!(
            session.execute_ipc("status"),
            "ok\tboot\tfd1\tfd1\tfirst-b.d88\tfd2\t-\thdd1\tgame.hdf\thdd2\t-\tcd\t-"
        );
        assert_eq!(session.execute_ipc("ping"), "ok pong");
    }

    /// Verifies IPC mount of an arbitrary host path, eject, and that
    /// the mounted image joins the swap list.
    #[test]
    fn ipc_mount_and_eject_by_path() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        let image =
            std::env::temp_dir().join(format!("retrox68k-ipc-mount-{}.dim", std::process::id()));
        std::fs::write(&image, b"disk").expect("write image");
        let reply = session.execute_ipc(&format!("mount fd2 {}", image.display()));
        assert_eq!(reply, format!("ok mount fd2\t{}", image.display()));
        assert_eq!(session.fdd2_index, Some(2), "appended to the swap list");
        assert_eq!(session.execute_ipc("eject fd2"), "ok eject fd2");
        assert_eq!(session.fdd2_index, None);
        // Mounting the same path again reuses its swap-list entry.
        let reply = session.execute_ipc(&format!("mount fd2 {}", image.display()));
        assert!(reply.starts_with("ok mount fd2"), "{reply}");
        assert_eq!(session.fdd2_index, Some(2));
        let _ = std::fs::remove_file(&image);
    }

    /// Verifies that IPC refuses HDD mount/eject and a missing image,
    /// and that a failed mount keeps the loaded disk.
    #[test]
    fn ipc_refuses_hdd_and_missing_images() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        session.fdd1_index = Some(0);
        assert!(
            session
                .execute_ipc("eject hdd1")
                .starts_with("err hdd-not-removable")
        );
        assert!(
            session
                .execute_ipc("mount hdd2 other.hdf")
                .starts_with("err hdd-not-removable")
        );
        let reply = session.execute_ipc("mount fd1 /no/such/disk.dim");
        assert!(reply.starts_with("err floppy image not found"), "{reply}");
        assert_eq!(session.fdd1_index, Some(0), "current disk stays");
        assert!(
            session
                .execute_ipc("mount fd1")
                .starts_with("err mount needs a path")
        );
        assert!(
            session
                .execute_ipc("frobnicate")
                .starts_with("err unknown-command")
        );
        assert!(log.borrow().is_empty(), "nothing reached the machine");
    }

    /// Verifies that an eject of the CD-ROM drive ejects its disc and closes.
    #[test]
    fn an_eject_of_the_cdrom_drive_ejects_and_closes() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        session.cdrom_index = Some(0);
        let choice = MediaChoice::Eject {
            drive: Drive::CdRom,
        };
        assert!(session.apply_media_status(Status::Done(choice)));
        assert_eq!(*log.borrow(), ["eject cdrom"]);
        assert_eq!(session.cdrom_index, None);
    }
}
