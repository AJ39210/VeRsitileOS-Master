# Block devices

Source: [`Kernel/Block/`](../../../Kernel/Block/) and the shared registry in [`Kernel/Kernel/block.c`](../../../Kernel/Kernel/block.c).

## Files and responsibilities

- [`ata_pio.c`](../../../Kernel/Block/ata_pio.c) probes legacy ATA channels and PCI IDE native-mode channels using port I/O, supports LBA28/LBA48 transfers, and registers supported disks with the block layer.
- [`ahci.c`](../../../Kernel/Block/ahci.c) probes PCI AHCI controllers, initializes SATA ATA disks, and registers them with the same block layer. It uses DMA-safe buffers and supports LBA28/LBA48 transfers with 512-byte logical sectors.
- [`ATAPI/atapi.c`](../../../Kernel/Block/ATAPI/atapi.c) implements packet-device setup and sector reads for ATAPI devices such as an optical drive. The VFS retains it as a fallback for reading an ISO root.
- [`Kernel/Kernel/block.c`](../../../Kernel/Kernel/block.c) keeps a bounded registry of block devices and validates reads/writes before calling a driver's callbacks.

## Data flow

Drivers publish a device description (name, sector count/size, writable state, context, and read/write callbacks). Filesystem and partition code use a device index plus LBA/count; drivers own the hardware-specific operations. The generic layer requires the current fixed sector size and rejects out-of-range requests.

[`fs/mbr.c`](../../../Kernel/fs/mbr.c) scans registered disks for partition tables. [`fs/fat32/fat32.c`](../../../Kernel/fs/fat32/fat32.c) mounts supported FAT32 partitions. The preferred root is a read-only USTAR initramfs loaded by Limine; the VFS falls back to ISO9660 over ATAPI if that module is unavailable.

## Notes

- The registry has a fixed capacity; registration fails when it is full or when required callbacks/geometry are invalid.
- Write support is conditional: a device must declare itself writable and provide a write callback.
- SATA controllers exposed in PCI IDE mode use the ATA PIO driver; native-mode channels are configured from their PCI BARs, while compatibility-mode channels use the legacy IDE ports. AHCI controllers use the AHCI driver.
- AHCI startup logs the storage-controller PCI ID and reports inactive links or unsupported signatures to help distinguish firmware-mode issues from disk detection failures.
- A device being detected does not mean every filesystem on it is supported.
- Public data structures and callback signatures are declared in [`Include/block.h`](../../../Kernel/Include/block.h), [`Include/ata_pio.h`](../../../Kernel/Include/ata_pio.h), [`Include/ahci.h`](../../../Kernel/Include/ahci.h), and [`Include/atapi.h`](../../../Kernel/Include/atapi.h).
