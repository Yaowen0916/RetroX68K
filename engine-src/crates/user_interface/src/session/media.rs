//! The removable media of a session and its media dialog.

use std::convert::Infallible;

use common::{FloppyAttention, FloppyAttentionReason, error, info};
use gui::component::{Status, run};
use stack_vec::StackVec;

use super::{Session, SessionExit, overlay::SessionOverlay};
use crate::{
    host::Host,
    media_dialog::{
        Drive, DriveMedia, Drives, MAXIMUM_DRIVES, MediaChoice, MediaDialog, available_drives,
    },
};

/// Where a needed disk swap shows itself. The F11 shell DISK page
/// is the surface; the side-bar panel and the launcher window are
/// only for when the GUI cannot draw the shell at all.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum SwapSurface {
    /// The F11 shell opens on its DISK page.
    Shell,
    /// The right side-bar panel (GUI unavailable, bar wide enough).
    Panel,
    /// The launcher's small window over IPC (GUI unavailable, no bar).
    Launcher,
}

impl Session {
    /// Writes the floppy disks back and ejects the floppy of `drive`.
    pub(super) fn eject_floppy(&mut self, drive: usize) {
        self.flush_floppies_before_swap();
        self.machine.eject_floppy(drive);
        // Remember the position: the next disk continues after it.
        if drive < 2
            && let Some(index) = self.floppy_index(drive)
        {
            self.fdd_last_index[drive] = Some(index);
        }
        match drive {
            0 => self.fdd1_index = None,
            1 => self.fdd2_index = None,
            _ => {}
        }
        self.mount_bezel.dirty = true;
        info!("Ejected FDD{}", drive + 1);
    }

    /// The loaded index of floppy `drive`, if any.
    pub(super) fn floppy_index(&self, drive: usize) -> Option<usize> {
        match drive {
            0 => self.fdd1_index,
            1 => self.fdd2_index,
            _ => None,
        }
    }

    /// The swap list of floppy `drive`.
    pub(super) fn floppy_entries(&self, drive: usize) -> &[crate::media_dialog::ImageEntry] {
        match drive {
            0 => &self.fdd1_entries,
            _ => &self.fdd2_entries,
        }
    }

    /// Whether `path` is already mounted in the other floppy drive.
    /// The same disk must never sit in both drives: with one shared
    /// list that is the same index, and path comparison also covers
    /// lists that merely overlap.
    fn mounted_in_other_drive(&self, drive: usize, path: &std::path::Path) -> bool {
        let other = 1 - drive.min(1);
        self.floppy_index(other)
            .and_then(|index| self.floppy_entries(other).get(index))
            .is_some_and(|entry| entry.path == path)
    }

    /// The next disk for `drive`: the entry after the loaded (or
    /// last loaded) one, wrapping, skipping a disk the other drive
    /// holds. `None` when the list has nothing else to offer (empty,
    /// or its only disk is already in this drive).
    pub(super) fn next_floppy_index(&self, drive: usize) -> Option<usize> {
        let entries = self.floppy_entries(drive);
        if entries.is_empty() {
            return None;
        }
        let current = self.floppy_index(drive);
        let start = current.or(self.fdd_last_index[drive.min(1)]);
        for step in 1..=entries.len() {
            let candidate = match start {
                Some(index) => (index + step) % entries.len(),
                None => step - 1,
            };
            if Some(candidate) == current {
                continue;
            }
            if self.mounted_in_other_drive(drive, &entries[candidate].path) {
                continue;
            }
            return Some(candidate);
        }
        None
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
        if self.mounted_in_other_drive(drive, &entries[index].path) {
            return Err(format!(
                "floppy image {} is already mounted in the other drive",
                entries[index].name
            ));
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
        if drive < 2 {
            self.fdd_last_index[drive] = Some(index);
        }
        self.mount_bezel.dirty = true;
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
        if self.mounted_in_other_drive(drive, path) {
            return Err("floppy image is already mounted in the other drive".to_owned());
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
        // Both drives carry one shared list: the image joins both
        // lists at the same position, so indices agree everywhere
        // (status, next-disk, the other drive's list).
        let position = |entries: &[crate::media_dialog::ImageEntry]| {
            entries.iter().position(|entry| entry.path == path)
        };
        let index = match (position(&self.fdd1_entries), position(&self.fdd2_entries)) {
            (Some(a), Some(b)) if a != b => {
                // Diverged lists: the target drive's position wins
                // and the other list is re-aligned to it.
                let (index, other, from) = if drive == 0 { (a, 1, b) } else { (b, 0, a) };
                let entries = match other {
                    0 => &mut self.fdd1_entries,
                    _ => &mut self.fdd2_entries,
                };
                let entry = entries.remove(from);
                let at = index.min(entries.len());
                entries.insert(at, entry);
                let remap = |value: &mut Option<usize>| {
                    *value = value.map(|loaded| {
                        if loaded == from {
                            at
                        } else if from < loaded && loaded <= at {
                            loaded - 1
                        } else if at <= loaded && loaded < from {
                            loaded + 1
                        } else {
                            loaded
                        }
                    });
                };
                match other {
                    0 => remap(&mut self.fdd1_index),
                    _ => remap(&mut self.fdd2_index),
                }
                remap(&mut self.fdd_last_index[other]);
                index
            }
            (Some(index), Some(_)) => index,
            (Some(index), None) => {
                self.insert_entry_synced(1, index, path);
                index
            }
            (None, Some(index)) => {
                self.insert_entry_synced(0, index, path);
                index
            }
            (None, None) => {
                let index = self.fdd1_entries.len().max(self.fdd2_entries.len());
                self.insert_entry_synced(0, index, path);
                self.insert_entry_synced(1, index, path);
                index
            }
        };
        match drive {
            0 => self.fdd1_index = Some(index),
            _ => self.fdd2_index = Some(index),
        }
        self.fdd_last_index[drive] = Some(index);
        self.mount_bezel.dirty = true;
        Ok(())
    }

    /// Inserts `path` into the swap list of `drive` at `index`
    /// (clamped to the end), shifting that drive's loaded/last
    /// indices so they keep pointing at the same disk.
    fn insert_entry_synced(&mut self, drive: usize, index: usize, path: &std::path::Path) {
        let entries = match drive {
            0 => &mut self.fdd1_entries,
            _ => &mut self.fdd2_entries,
        };
        let at = index.min(entries.len());
        entries.insert(at, crate::media_dialog::ImageEntry::new(path.to_path_buf()));
        let shift = |value: &mut Option<usize>| {
            if value.is_some_and(|loaded| loaded >= at) {
                *value = value.map(|loaded| loaded + 1);
            }
        };
        match drive {
            0 => shift(&mut self.fdd1_index),
            _ => shift(&mut self.fdd2_index),
        }
        shift(&mut self.fdd_last_index[drive]);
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
    /// Only floppy next/eject/mount are window operations; CD/HDD
    /// mount/eject answer `err unsupported`.
    pub(crate) fn execute_ipc(&mut self, line: &str) -> String {
        let line = line.trim();
        if line == "stop" {
            // Mount-window stop button: the shell flushes media in
            // end_session before the process goes away. This is how
            // an HDD image gets changed: stop, swap the .hdf, restart.
            self.request_exit(SessionExit::UserExit);
            return "ok stop".to_owned();
        }
        if line == "ping" {
            return "ok pong".to_owned();
        }
        if line == "pause" {
            // Manual pause; an automatic pause is left as it is.
            self.set_manual_paused(true);
            return "ok pause".to_owned();
        }
        if line == "resume" {
            self.resume_all();
            return "ok resume".to_owned();
        }
        if line == "resume-auto" {
            // Minimizing the swap window: clear only the automatic
            // pause, never a manual one.
            self.resume_auto();
            return "ok resume-auto".to_owned();
        }
        if line == "restart" {
            // Applied by the shell after poll_ipc via hard_reset,
            // which puts FD1/FD2 back on Disk1/Disk2.
            self.resume_all();
            self.swap_drive = None;
            self.swap_reason = "none";
            self.restart_requested = true;
            return "ok restart".to_owned();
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
            let index = |value: Option<usize>| value.map_or(-1, |value| value as i64);
            return format!(
                "ok\tboot\t{}\tfd1\t{}\tfd2\t{}\thdd1\t{}\thdd2\t{}\tcd\t{}\tshow\t{}\tpaused\t{}\tfd1idx\t{}\tfd1total\t{}\tfd1next\t{}\tfd2idx\t{}\tfd2total\t{}\tfd2next\t{}\tswap\t{}\tswapdrive\t{}\tswapreason\t{}\tautopaused\t{}",
                self.boot_slot,
                Self::slot_path(&self.fdd1_entries, self.fdd1_index),
                Self::slot_path(&self.fdd2_entries, self.fdd2_index),
                hdd1,
                hdd2,
                Self::slot_path(&self.cdrom_entries, self.cdrom_index),
                self.mount_show_requests,
                u8::from(self.host_paused),
                index(self.fdd1_index),
                self.fdd1_entries.len(),
                Self::slot_path(&self.fdd1_entries, self.next_floppy_index(0)),
                index(self.fdd2_index),
                self.fdd2_entries.len(),
                Self::slot_path(&self.fdd2_entries, self.next_floppy_index(1)),
                self.swap_requests,
                index(self.swap_drive),
                self.swap_reason,
                u8::from(self.auto_paused),
            );
        }
        let mut parts = line.splitn(3, ' ');
        let verb = parts.next().unwrap_or_default();
        let slot = parts.next().unwrap_or_default();
        let rest = parts.next().unwrap_or_default().trim();
        match (verb, slot) {
            ("next", "fd1") | ("next", "fd2") => {
                let drive = usize::from(slot == "fd2");
                if self.next_removable(drive) {
                    format!("ok next {slot}")
                } else {
                    format!("err no-next-disk: {slot} has no other disk to insert")
                }
            }
            ("eject", "fd1") => {
                self.eject_floppy(0);
                "ok eject fd1".to_owned()
            }
            ("eject", "fd2") => {
                self.eject_floppy(1);
                "ok eject fd2".to_owned()
            }
            ("mount", "fd1") | ("mount", "fd2") if !rest.is_empty() => {
                let drive = usize::from(slot == "fd2");
                match self.mount_floppy_path(drive, std::path::Path::new(rest)) {
                    Ok(()) => format!("ok mount {slot}\t{rest}"),
                    Err(error) => format!("err {error}"),
                }
            }
            ("mount", "fd1") | ("mount", "fd2") => "err mount needs a path".to_owned(),
            // CD/HDD are not window operations: no SCSI/CD/local
            // directory surface over IPC. An HDD image is changed by
            // stopping the game and swapping the file.
            ("mount", "cd")
            | ("eject", "cd")
            | ("mount", "hdd1")
            | ("mount", "hdd2")
            | ("eject", "hdd1")
            | ("eject", "hdd2")
            | ("next", "cd") => {
                format!("err unsupported: {verb} {slot}")
            }
            _ => format!("err unknown-command: {line}"),
        }
    }

    /// Drains the queued IPC commands (at most a frame's worth) and
    /// executes them here, on the session main loop. Called once per
    /// frame by the shell; a no-op without an IPC server.
    pub(crate) fn poll_ipc(&mut self) {
        if self.ipc.is_none() {
            return;
        }
        let status = self.execute_ipc("status");
        if let Some(server) = self.ipc.as_ref() {
            server.set_status_snapshot(status);
        }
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

    /// Inserts the next disk of floppy `drive` (0 = FD1, 1 = FD2)
    /// from the shared list, skipping a disk the other drive holds.
    /// A successful swap clears the automatic pause: the guest was
    /// waiting for exactly this. Returns whether a disk went in.
    pub(super) fn next_removable(&mut self, drive: usize) -> bool {
        if drive > 1 {
            return false;
        }
        let Some(next) = self.next_floppy_index(drive) else {
            return false;
        };
        match self.select_floppy(drive, next) {
            Ok(()) => {
                self.mount_bezel.highlight = None;
                self.mount_bezel.dirty = true;
                self.swap_drive = None;
                self.swap_reason = "none";
                self.resume_auto();
                true
            }
            Err(error) => {
                error!("Next-disk swap failed: {error}");
                false
            }
        }
    }

    /// Legacy direct-swap hotkey path (no longer taught in help:
    /// the F11 shell DISK page swaps, and it opens by itself when
    /// the guest waits). CD has no next-disc operation any more.
    pub(super) fn media_hotkey(&mut self, drive: Drive, host: &mut Host) {
        let _ = host;
        if matches!(self.overlay, Some(SessionOverlay::Media(_))) {
            self.close_overlay(host);
        }
        match drive {
            Drive::Floppy(number) => {
                if self.next_removable(number) {
                    info!("FD{}: next disk inserted", number + 1);
                } else {
                    info!("FD{}: no other disk to insert", number + 1);
                }
            }
            Drive::CdRom => info!("CD: no swap operation"),
        }
    }

    /// Polls the machine's disk-swap detector once per frame (the
    /// shell calls this after `run_frame`, before `poll_ipc`, so the
    /// status snapshot already carries the auto-pop). When the guest
    /// is waiting for another disk, the F11 shell opens by itself
    /// on its DISK page and the game auto-pauses; no second window.
    pub(crate) fn poll_floppy_attention(&mut self, host: &mut Host) {
        // The shell DISK page is the swap surface. Only when the
        // GUI cannot draw it (font failed to load) does the old
        // surface return: the right side-bar panel when there is
        // one, else the launcher's small window over IPC.
        let surface = if host.gui_available() {
            SwapSurface::Shell
        } else if self.mount_panel_available(host) {
            SwapSurface::Panel
        } else {
            SwapSurface::Launcher
        };
        while let Some(attention) = self.machine.take_floppy_attention() {
            self.handle_floppy_attention(attention, surface);
        }
        if surface == SwapSurface::Panel && self.mount_bezel.visible {
            self.suspend_mouse_capture_for_bezel(host);
        }
        if let Some(drive) = self.pending_shell_disk.take() {
            self.open_shell_disk(drive, host);
        }
    }

    /// One detector event, shown on `surface`.
    fn handle_floppy_attention(&mut self, attention: FloppyAttention, surface: SwapSurface) {
        let drive = attention.drive;
        if drive > 1 {
            return;
        }
        if attention.reason == FloppyAttentionReason::GuestEject {
            // Sync the swap list with the guest: the slot is empty
            // now, and "next" continues after the ejected position.
            if let Some(index) = self.floppy_index(drive) {
                self.fdd_last_index[drive] = Some(index);
            }
            match drive {
                0 => self.fdd1_index = None,
                _ => self.fdd2_index = None,
            }
            self.mount_bezel.dirty = true;
        }
        if self.boot_warping {
            // Warp runs guest time fast; its retries are not a swap
            // request. The detector resets when the warp ends and a
            // still-waiting guest re-triggers at normal speed. The
            // guest-eject sync above still applies.
            return;
        }
        // Only pop up when there is an unmounted next disk to offer:
        // a candidate that is just the ejected disk again (one-disk
        // list, or every other disk is in the other drive) is not a
        // swap. A list with nothing to swap never pops up.
        let Some(next) = self.next_floppy_index(drive) else {
            return;
        };
        if self.floppy_index(drive).is_none() && Some(next) == self.fdd_last_index[drive] {
            return;
        }
        self.swap_drive = Some(drive);
        self.swap_reason = match attention.reason {
            FloppyAttentionReason::GuestEject => "eject",
            FloppyAttentionReason::NotReady => "not-ready",
            FloppyAttentionReason::MissingAddressMark => "missing",
        };
        // Auto-pause, unless the player already paused manually
        // (that pause stays manual and is never auto-resumed).
        self.set_auto_paused(true);
        match surface {
            SwapSurface::Shell => {
                // The F11 shell DISK page opens in
                // `poll_floppy_attention`, which owns the host.
                // Neither the side-bar panel nor the launcher
                // window is called, so no second window pops up:
                // the IPC swap/show counters stay put.
                self.pending_shell_disk = Some(drive);
            }
            SwapSurface::Panel => {
                self.swap_requests += 1;
                self.mount_bezel.visible = true;
                self.mount_bezel.minimized = false;
                self.mount_bezel.highlight = Some(drive);
                self.mount_bezel.stop_armed = false;
                self.mount_bezel.dirty = true;
            }
            SwapSurface::Launcher => {
                self.swap_requests += 1;
                self.mount_show_requests += 1;
            }
        }
        info!(
            "FD{} needs the next disk ({}): swap surface shown{}",
            drive + 1,
            self.swap_reason,
            if self.auto_paused {
                ", auto-paused"
            } else {
                ""
            }
        );
    }

    /// Opens the media dialog over `drives` on the tab `tab`.
    /// Legacy surface: the F11 shell DISK page swaps now, so
    /// nothing opens this in the RetroX68K flow.
    #[allow(dead_code)]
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

    use super::super::SessionExit;
    use super::super::test_support::{CallLog, fake_machine, session_with};
    use super::SwapSurface;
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
        session.fdd_last_index[0] = Some(1);
        session.config.hdd1 = Some(PathBuf::from("game.hdf"));
        assert_eq!(
            session.execute_ipc("status"),
            "ok\tboot\tfd1\tfd1\tfirst-b.d88\tfd2\t-\thdd1\tgame.hdf\thdd2\t-\tcd\t-\tshow\t0\tpaused\t0\tfd1idx\t1\tfd1total\t2\tfd1next\tfirst-a.d88\tfd2idx\t-1\tfd2total\t2\tfd2next\tsecond-a.d88\tswap\t0\tswapdrive\t-1\tswapreason\tnone\tautopaused\t0"
        );
        assert_eq!(session.execute_ipc("ping"), "ok pong");
    }

    /// Verifies that the mount-window stop button ends the session
    /// through the user-exit path (media flush happens in end_session).
    #[test]
    fn ipc_stop_requests_user_exit() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        assert_eq!(session.execute_ipc("stop"), "ok stop");
        assert_eq!(session.exit(), Some(&SessionExit::UserExit));
    }

    /// Verifies IPC mount of an arbitrary host path, eject, and that
    /// the mounted image joins both swap lists at the same position.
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
        assert_eq!(session.fdd1_entries.len(), 3, "both lists stay in sync");
        assert_eq!(session.fdd1_entries[2].path, image);
        assert_eq!(session.execute_ipc("eject fd2"), "ok eject fd2");
        assert_eq!(session.fdd2_index, None);
        assert_eq!(session.fdd_last_index[1], Some(2), "position remembered");
        // Mounting the same path again reuses its swap-list entry.
        let reply = session.execute_ipc(&format!("mount fd2 {}", image.display()));
        assert!(reply.starts_with("ok mount fd2"), "{reply}");
        assert_eq!(session.fdd2_index, Some(2));
        let _ = std::fs::remove_file(&image);
    }

    /// Verifies that IPC refuses CD/HDD operations outright and a
    /// missing image, and that a failed mount keeps the loaded disk.
    #[test]
    fn ipc_refuses_cd_hdd_and_missing_images() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        session.fdd1_index = Some(0);
        for command in [
            "eject hdd1",
            "mount hdd2 other.hdf",
            "eject cd",
            "mount cd disc.cue",
            "next cd",
        ] {
            let reply = session.execute_ipc(command);
            assert!(reply.starts_with("err unsupported"), "{command}: {reply}");
        }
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

    /// A session whose two drives share one three-disk list, FD1 on
    /// Disk1 and FD2 on Disk2, as the launcher passes it.
    fn session_with_shared_list(log: &CallLog) -> super::Session {
        let mut session = session_with(fake_machine(log));
        let entries = || {
            vec![
                ImageEntry::new(PathBuf::from("Disk1.dim")),
                ImageEntry::new(PathBuf::from("Disk2.dim")),
                ImageEntry::new(PathBuf::from("Disk3.dim")),
            ]
        };
        session.fdd1_entries = entries();
        session.fdd2_entries = entries();
        session.fdd1_index = Some(0);
        session.fdd2_index = Some(1);
        session.fdd_last_index = [Some(0), Some(1)];
        session
    }

    /// Verifies the shared-list rules: FD2 starts on Disk2, next
    /// skips the disk the other drive holds, the same disk cannot
    /// be selected into both drives, and eject remembers position.
    #[test]
    fn shared_list_next_skips_the_other_drives_disk() {
        let log = CallLog::default();
        let mut session = session_with_shared_list(&log);
        assert_eq!(
            super::super::initial_fdd2_index(&session.fdd1_entries, &session.fdd2_entries),
            Some(1),
            "FD2 starts on Disk2"
        );
        // FD1 next: Disk2 is in FD2, so Disk3 goes in.
        assert_eq!(session.execute_ipc("next fd1"), "ok next fd1");
        assert_eq!(session.fdd1_index, Some(2));
        // FD2 next: Disk3 is now in FD1, so it wraps to Disk1.
        assert_eq!(session.execute_ipc("next fd2"), "ok next fd2");
        assert_eq!(session.fdd2_index, Some(0));
        // Selecting the other drive's disk is refused.
        assert!(session.select_floppy(0, 0).is_err());
        assert_eq!(session.fdd1_index, Some(2), "unchanged after refusal");
        // Eject remembers the position; next continues after it
        // (Disk3 ejected from FD1, Disk1 is in FD2, so Disk2).
        assert_eq!(session.execute_ipc("eject fd1"), "ok eject fd1");
        assert_eq!(session.fdd_last_index[0], Some(2));
        assert_eq!(session.execute_ipc("next fd1"), "ok next fd1");
        assert_eq!(session.fdd1_index, Some(1));
    }

    /// Verifies a one-disk shared list leaves FD2 empty and next
    /// has nothing to offer while the disk is mounted.
    #[test]
    fn one_disk_shared_list_leaves_fd2_empty() {
        let log = CallLog::default();
        let mut session = session_with(fake_machine(&log));
        let entries = || vec![ImageEntry::new(PathBuf::from("Disk1.dim"))];
        session.fdd1_entries = entries();
        session.fdd2_entries = entries();
        assert_eq!(
            super::super::initial_fdd2_index(&session.fdd1_entries, &session.fdd2_entries),
            None
        );
        session.fdd1_index = Some(0);
        session.fdd_last_index[0] = Some(0);
        assert!(
            session
                .execute_ipc("next fd1")
                .starts_with("err no-next-disk"),
            "the only disk is already in"
        );
        assert!(
            session
                .execute_ipc("next fd2")
                .starts_with("err no-next-disk"),
            "the only disk is in FD1"
        );
    }

    /// Verifies pause semantics: pause is manual, resume clears
    /// both, resume-auto clears only the automatic pause, and a
    /// manual pause is never converted into an automatic one.
    #[test]
    fn ipc_pause_resume_and_resume_auto_semantics() {
        let log = CallLog::default();
        let mut session = session_with_media(&log);
        assert_eq!(session.execute_ipc("pause"), "ok pause");
        assert!(session.host_paused());
        assert!(!session.auto_paused());
        // resume-auto does not touch a manual pause.
        assert_eq!(session.execute_ipc("resume-auto"), "ok resume-auto");
        assert!(session.host_paused(), "manual pause survives resume-auto");
        assert_eq!(session.execute_ipc("resume"), "ok resume");
        assert!(!session.host_paused());
        // Automatic pause, then resume-auto clears it.
        session.set_auto_paused(true);
        assert!(session.host_paused() && session.auto_paused());
        assert_eq!(session.execute_ipc("resume-auto"), "ok resume-auto");
        assert!(!session.host_paused());
        // Restart clears both pauses and asks for the hard reset.
        session.set_auto_paused(true);
        session.set_manual_paused(true);
        assert_eq!(session.execute_ipc("restart"), "ok restart");
        assert!(!session.host_paused() && !session.auto_paused());
        assert!(session.take_restart_requested());
    }

    /// Verifies the auto-pop: guest eject syncs the index, the swap
    /// counters move, the game auto-pauses, and a successful next
    /// resumes it. Without a side bar the launcher window is
    /// called through the show counter instead.
    #[test]
    fn attention_pops_up_auto_pauses_and_next_resumes() {
        use common::{FloppyAttention, FloppyAttentionReason};
        let log = CallLog::default();
        let mut session = session_with_shared_list(&log);
        // Guest ejects Disk1 from FD1; Disk3 is the unmounted next
        // (Disk2 sits in FD2). No panel: launcher window path.
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::GuestEject,
            },
            SwapSurface::Launcher,
        );
        assert_eq!(session.fdd1_index, None, "guest eject synced");
        assert_eq!(session.fdd_last_index[0], Some(0));
        assert_eq!(session.swap_requests, 1);
        assert_eq!(session.swap_drive, Some(0));
        assert_eq!(session.swap_reason, "eject");
        assert_eq!(session.mount_show_requests, 1, "launcher window called");
        assert!(session.auto_paused() && session.host_paused());
        let status = session.execute_ipc("status");
        assert!(
            status.contains("\tswap\t1\tswapdrive\t0\tswapreason\teject\tautopaused\t1"),
            "{status}"
        );
        assert!(status.contains("\tfd1next\tDisk3.dim\t"), "{status}");
        // Next inserts Disk3 and resumes automatically.
        assert_eq!(session.execute_ipc("next fd1"), "ok next fd1");
        assert_eq!(session.fdd1_index, Some(2));
        assert!(!session.auto_paused() && !session.host_paused());
    }

    /// Verifies the panel path of an auto-pop, the manual-pause
    /// rule, boot-warp suppression, and no pop without a next disk.
    #[test]
    fn attention_panel_manual_pause_warp_and_no_next() {
        use common::{FloppyAttention, FloppyAttentionReason};
        let log = CallLog::default();

        // With a panel: visible, highlighted, no show-counter bump.
        let mut session = session_with_shared_list(&log);
        session.mount_bezel.minimized = true;
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 1,
                reason: FloppyAttentionReason::MissingAddressMark,
            },
            SwapSurface::Panel,
        );
        assert!(session.mount_bezel.visible && !session.mount_bezel.minimized);
        assert_eq!(session.mount_bezel.highlight, Some(1));
        assert_eq!(session.mount_show_requests, 0);
        assert!(session.auto_paused());

        // Manually paused: the pop still shows, but the pause stays
        // manual and resume-auto cannot resume the game.
        let mut session = session_with_shared_list(&log);
        session.set_manual_paused(true);
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::NotReady,
            },
            SwapSurface::Launcher,
        );
        assert_eq!(session.swap_requests, 1);
        assert!(!session.auto_paused(), "manual pause is not converted");
        session.resume_auto();
        assert!(session.host_paused(), "still manually paused");

        // Boot warp suppresses the pop but still syncs a guest eject.
        let mut session = session_with_shared_list(&log);
        session.boot_warping = true;
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::GuestEject,
            },
            SwapSurface::Launcher,
        );
        assert_eq!(session.fdd1_index, None, "eject synced during warp");
        assert_eq!(session.swap_requests, 0, "no pop during warp");
        assert!(!session.host_paused());

        // Nothing to swap (one disk, ejected): no pop.
        let mut session = session_with(fake_machine(&log));
        session.fdd1_entries = vec![ImageEntry::new(PathBuf::from("Disk1.dim"))];
        session.fdd2_entries = vec![ImageEntry::new(PathBuf::from("Disk1.dim"))];
        session.fdd1_index = Some(0);
        session.fdd_last_index[0] = Some(0);
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::GuestEject,
            },
            SwapSurface::Launcher,
        );
        assert_eq!(session.swap_requests, 0, "no unmounted next disk");
        assert!(!session.host_paused());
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

    /// Verifies the shell path of an auto-pop: the DISK page is
    /// asked to open for the waiting drive, the game auto-pauses,
    /// and neither IPC counter moves, so the launcher window and
    /// the side-bar panel stay down (no second window). A
    /// successful next then clears the prompt and resumes.
    #[test]
    fn attention_shell_surface_opens_disk_page_without_second_window() {
        use common::{FloppyAttention, FloppyAttentionReason};
        let log = CallLog::default();
        let mut session = session_with_shared_list(&log);
        session.handle_floppy_attention(
            FloppyAttention {
                drive: 0,
                reason: FloppyAttentionReason::GuestEject,
            },
            SwapSurface::Shell,
        );
        assert_eq!(session.pending_shell_disk, Some(0));
        assert_eq!(session.swap_requests, 0, "launcher window not called");
        assert_eq!(session.mount_show_requests, 0, "launcher window not called");
        assert!(!session.mount_bezel.visible, "side-bar panel stays down");
        assert_eq!(session.swap_drive, Some(0));
        assert!(session.auto_paused() && session.host_paused());
        // The DISK page state the shell would show: FD1 empty,
        // Disk3 next (Disk2 sits in FD2).
        let disks = session.shell_disks();
        assert_eq!(disks.drives[0].current, None);
        assert_eq!(disks.drives[0].next.as_deref(), Some("Disk3.dim"));
        assert_eq!(disks.drives[0].total, 3);
        assert_eq!(disks.drives[1].current.as_deref(), Some("Disk2.dim"));
        // Next Disk from the shell inserts it, clears the prompt
        // and resumes the game.
        assert!(session.next_removable(0));
        assert_eq!(session.fdd1_index, Some(2));
        assert_eq!(session.swap_drive, None);
        assert!(!session.auto_paused() && !session.host_paused());
    }
}
