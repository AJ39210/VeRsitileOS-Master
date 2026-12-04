# System installer

The `install` command performs a destructive, whole-disk installation. It is included in the live system under `/bin/install`. Run it only when the intended target is a disposable disk or a disk whose contents are backed up.

## Interactive workflow

The command lists detected writable disks, selects the first listed disk by default, and asks which disk to use. It then offers legacy BIOS/MBR or UEFI/GPT installation, defaulting to BIOS if the selection is left blank. Before writing, the user must type the exact string `WIPE <device-name>` (for example, `WIPE vd0`) at the final confirmation prompt. Any other response cancels the installation.

UEFI installation requires x86-64 UEFI firmware and the Limine `BOOTX64.EFI` source file at `/system/install/BOOTX64.EFI`. BIOS installation uses the bundled Limine BIOS stages.

The kernel installer independently checks the device, request values, and confirmation before changing the disk. This prompt is a safeguard for the normal command, not a security boundary: the OS currently has no user privilege model, so another userspace program can call the install syscall directly.

After confirmation, the installer formats the selected disk and extracts `/system/install/rootfs.tar` into its ext2 system-root partition. Both boot modes place the kernel and `limine.conf` on a FAT32 partition and pass `root=VeRsitileOS`, so the kernel selects the ext2 system root. The archive is generated from `system2/` by `make -C Kernel rootfs`; application sources and headers are excluded, and the live `install` command is not copied into the installed system.

In graphical mode, installation runs as a synchronous kernel operation, so desktop input and window updates pause until it returns. The kernel draws a live progress panel over the current display during the operation, including the percentage, estimated remaining time, and current status, then restores the covered desktop area when installation completes or fails. The terminal also receives the progress output for its scrollback.

## Live update and boot repair

The ISO-only `update-disk` and `repair-bootloader` commands are available from the live system; they are not built into the installed `system2/` image. Both commands list mounted VeRsitileOS roots under `/mnt`, require the exact root path to be selected, and require typing `UPDATE <root-path>` or `REPAIR <root-path>` before writing.

`update-disk` overlays the OS files from `/system/install/rootfs.tar` onto the selected ext2 installation and refreshes its kernel and Limine boot files. It does not repartition or format the disk and leaves files outside the update archive alone. Files supplied by the archive, including OS configuration files, are replaced; an interrupted update can leave some OS files partially updated.

`repair-bootloader` detects the installed BIOS/MBR or UEFI/GPT layout. It refreshes the kernel and Limine files on the existing FAT32 boot partition; for BIOS installs it also reinstalls Limine's reserved boot stages and MBR boot code while preserving the partition table. It does not format filesystems.

## Legacy BIOS layout

The installer installs Limine's BIOS stages in the disk boot area and reserved sectors before the partitions. The MBR contains an active FAT32-LBA boot partition and a Linux (`0x83`) ext2 root partition:

| Partition | Starting LBA | Size / contents |
|---|---:|---|
| Reserved BIOS stage area (not a partition) | 2,048 | 32,768 sectors (16 MiB); Limine BIOS stages |
| BIOS boot | 34,816 | 262,144 sectors (128 MiB); FAT32, Limine files and kernel |
| System root | 296,960 | Remaining MBR-addressable sectors; ext2 labeled `VeRsitileOS` |

Limine reads its BIOS stage-3 file and configuration from the FAT32 boot partition; its config loads `/boot/kernel.elf` and passes `root=VeRsitileOS`. On boot, the kernel uses that option and the ext2 label to select the installed system root.

The disk must have at least 428,032 sectors (about 209 MiB) for the reserved BIOS area, FAT32 boot partition, and minimum ext2 root partition. MBR's 32-bit LBA fields limit the addressable installation size; the ext2 filesystem's supported size limit also applies.

## UEFI layout

The installer creates a GPT with a 128 MiB EFI System Partition (ESP) and a Linux filesystem root partition. The ESP begins at LBA 2,048 and is formatted FAT32; Limine's fallback loader is installed at `/EFI/BOOT/BOOTX64.EFI`. The ESP also contains `/boot/kernel.elf` and `/boot/limine/limine.conf`, which the Limine configuration uses to load the kernel and select the ext2 root labeled `VeRsitileOS` at LBA 264,192. GPT metadata reserves the final 33 sectors of the disk.

The disk must have at least 395,297 sectors (about 193 MiB) for the ESP and minimum ext2 root partition. The ext2 filesystem's supported size limit also applies.

## First-time setup

After installation, boot the installed system and run `setup` from the terminal. Setup asks for a computer name, username, and local domain (it appends `.dom` when omitted). It detects the first ELF executable under `/etc/xsession`; when none is present, it records `Unknown / terminal`.

Once confirmed, setup writes the hostname to `/etc/system/host`, the domain to `/etc/system/domain`, and the desktop identity (`Name`, `WM`, and detected `Environment`) to `/etc/system/desktop`. It creates `/etc/system/users/<username>` and `/home/<username>`. The final prompt can remove `/bin/setup` from the installed ext2 filesystem.

## Host-side validation

The installer workflow test checks confirmation rejection, both partition layouts, boot-file placement, rootfs archive extraction, and BIOS-stage placement:

```sh
make -C Kernel test-installer
```

The filesystem and partition tests can be run together with:

```sh
make -C Kernel test-block test-ext2 test-fat32 test-installer
```

These tests do not replace boot testing. Test both live and installed BIOS/UEFI systems under a VM with a disposable disk image; do not validate installation against a real disk.
