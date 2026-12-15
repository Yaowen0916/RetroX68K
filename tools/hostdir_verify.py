#!/usr/bin/env python3
"""Independent verifier for RetroX68K HostDir data-disk images.

Parses the X68K partition table (byte 2048, big-endian, entry start/size
in 1024-byte blocks), the Human68k big-endian BPB, both FAT16 copies
(big-endian entries) and the directory tree of a hostdir.hdf built by
the launcher, without sharing code with the C builder.

Usage:
  hostdir_verify.py <hostdir.hdf> [--manifest hostdir-manifest.txt]
                                  [--extract <dir>]

With --manifest, every manifest file is extracted through its FAT chain
and SHA-256 compared against the manifest (which records the host
folder state at build time). Exit code 0 means the image is consistent.
"""
import argparse
import hashlib
import os
import struct
import sys


def be16(b, o):
    return struct.unpack_from(">H", b, o)[0]


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def le16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def le32(b, o):
    return struct.unpack_from("<I", b, o)[0]


class Image:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        if len(d) % (128 * 1024):
            raise ValueError("image size is not a multiple of 128 KiB "
                             "(engine raw-flat SCSI loader requirement)")
        tbl = d[2048:2048 + 512]
        if tbl[:4] != b"X68K":
            raise ValueError("no X68K partition table at byte 2048")
        self.parttotal = be32(tbl, 4)
        self.diskblocks = be32(tbl, 8)
        self.part_name = tbl[16:24]
        self.part_start_blocks = be32(tbl, 24)
        self.part_size_blocks = be32(tbl, 28)
        self.boot_off = self.part_start_blocks * 1024
        bs = d[self.boot_off:self.boot_off + 512]
        bpb = bs[0x12:]
        self.nbyte = be16(bpb, 0)
        self.spc = bpb[2]
        self.nfat = bpb[3]
        self.reserved = be16(bpb, 4)
        self.root_entries = be16(bpb, 6)
        self.nsize = be16(bpb, 8)
        self.mdesc = bpb[10]
        self.nfsect = bpb[11]
        self.huge = be32(bpb, 12)
        if self.nbyte != 512:
            raise ValueError(f"BPB sector size {self.nbyte}, expected 512")
        self.part_sectors = self.nsize or self.huge
        self.fat_off = self.boot_off + self.reserved * 512
        self.root_off = self.fat_off + self.nfat * self.nfsect * 512
        self.data_off = self.root_off + self.root_entries * 32
        data_sectors = self.part_sectors - (
            self.reserved + self.nfat * self.nfsect +
            self.root_entries * 32 // 512)
        self.clusters = data_sectors // self.spc
        self.cluster_bytes = self.spc * 512
        fat_bytes = self.nfsect * 512
        self.fats = []
        for i in range(self.nfat):
            raw = d[self.fat_off + i * fat_bytes:
                    self.fat_off + (i + 1) * fat_bytes]
            self.fats.append([be16(raw, j * 2)
                              for j in range(len(raw) // 2)])
        self.fat = self.fats[0]
        self.entries = []  # (guest_rel, is_dir, cluster, size)
        self._walk(d[self.root_off:self.root_off + self.root_entries * 32],
                   "")

    def _display(self, ent):
        name = ent[:8].split(b" ")[0]
        ext_bytes = bytes(b for b in ent[12:22] if b not in (0, 0x20))
        name += ext_bytes
        ext = ent[8:11].split(b" ")[0]
        raw = name + (b"." + ext if ext else b"")
        return raw.decode("shift_jis", errors="replace")

    def _walk(self, dirbuf, guest_dir):
        for off in range(0, len(dirbuf) - 31, 32):
            ent = dirbuf[off:off + 32]
            if ent[0] == 0x00:
                break
            if ent[0] == 0xE5 or ent[11] & 0x08:
                continue
            display = self._display(ent)
            if display in (".", ".."):
                continue
            rel = f"{guest_dir}/{display}" if guest_dir else display
            is_dir = bool(ent[11] & 0x10)
            cluster = le16(ent, 26)
            size = 0 if is_dir else le32(ent, 28)
            self.entries.append((rel, is_dir, cluster, size))
            if is_dir and cluster >= 2:
                for chunk in self._chain(cluster):
                    self._walk(chunk, rel)

    def _chain(self, cluster):
        seen = set()
        while 2 <= cluster < self.clusters + 2 and cluster < 0xFFF8:
            if cluster in seen:
                raise ValueError("FAT chain loop")
            seen.add(cluster)
            off = self.data_off + (cluster - 2) * self.cluster_bytes
            yield self.data[off:off + self.cluster_bytes]
            cluster = self.fat[cluster]

    def extract(self, cluster, size):
        out = bytearray()
        for chunk in self._chain(cluster):
            out += chunk
            if len(out) >= size:
                break
        return bytes(out[:size])


def load_manifest(path):
    entries = {}
    header = {}
    for line in open(path, encoding="utf-8", errors="surrogateescape"):
        line = line.rstrip("\n")
        if line.startswith("entry\t"):
            f = line.split("\t")
            if len(f) == 7:
                entries[f[5]] = {  # guest_rel (Shift-JIS bytes as text)
                    "is_dir": f[1] == "dir", "size": int(f[2]),
                    "sha256": f[4], "host_rel": f[6]}
        elif "=" in line and not line.startswith("#"):
            k, v = line.split("=", 1)
            header[k] = v
    return header, entries


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--manifest")
    ap.add_argument("--extract")
    args = ap.parse_args()
    img = Image(args.image)
    print(f"image {args.image}: {len(img.data)} bytes "
          f"({len(img.data) / 1048576:.1f} MiB)")
    print(f"partition {img.part_name!r} start block "
          f"{img.part_start_blocks} size {img.part_size_blocks} blocks "
          f"(1024B units), diskblocks {img.diskblocks}")
    print(f"BPB sector {img.nbyte} spc {img.spc} "
          f"(cluster {img.cluster_bytes}) nfat {img.nfat} "
          f"reserved {img.reserved} root {img.root_entries} "
          f"nfsect {img.nfsect} total sectors {img.part_sectors} "
          f"clusters {img.clusters} media {img.mdesc:#04x}")
    if img.nfat >= 2 and img.fats[0] != img.fats[1]:
        print("WARNING: FAT copies differ (guest may have written)")
    files = [e for e in img.entries if not e[1]]
    dirs = [e for e in img.entries if e[1]]
    print(f"entries: {len(files)} files, {len(dirs)} folders, "
          f"{sum(e[3] for e in files)} bytes")
    for rel, is_dir, cluster, size in img.entries:
        print(f"  {'DIR ' if is_dir else 'FILE'} {rel} "
              f"cluster {cluster} size {size}")
    ok = True
    if args.manifest:
        header, mentries = load_manifest(args.manifest)
        print(f"manifest host_dir={header.get('host_dir')} "
              f"mode={header.get('mode')} entries={len(mentries)}")
        by_guest = {e[0]: e for e in img.entries}
        # Manifest guest names are Shift-JIS bytes stored raw; decode
        # them the same way directory names were decoded above.
        decoded = {}
        for guest, m in mentries.items():
            raw = guest.encode("utf-8", errors="surrogateescape")
            try:
                key = raw.decode("shift_jis")
            except UnicodeDecodeError:
                key = guest
            decoded[key] = m
        for guest, m in decoded.items():
            if m["is_dir"]:
                if guest not in by_guest:
                    print(f"MISSING folder {guest}")
                    ok = False
                continue
            e = by_guest.get(guest)
            if e is None:
                print(f"MISSING {guest} (host {m['host_rel']})")
                ok = False
                continue
            data = img.extract(e[2], e[3])
            sha = hashlib.sha256(data).hexdigest()
            if sha != m["sha256"] or e[3] != m["size"]:
                print(f"MISMATCH {guest}: image sha {sha} size {e[3]}, "
                      f"manifest sha {m['sha256']} size {m['size']}")
                ok = False
        print("manifest check:", "OK" if ok else "FAILED")
    if args.extract:
        for rel, is_dir, cluster, size in img.entries:
            dest = os.path.join(args.extract, rel)
            if is_dir:
                os.makedirs(dest, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                with open(dest, "wb") as f:
                    f.write(img.extract(cluster, size))
        print(f"extracted to {args.extract}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
