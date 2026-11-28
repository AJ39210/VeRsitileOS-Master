```sh
# From the repository root:
qemu-system-x86_64 -m 1G -drive file=Kernel/disk.img,format=raw,if=ide -boot order=c

or 

qemu-system-x86_64 -m 1G -bios /usr/share/ovmf/OVMF.fd -drive file=Kernel/disk.img,format=raw,if=ide


# Or, from the Kernel/ directory:
qemu-system-x86_64 -m 1G -drive file=disk.img,format=raw,if=ide -boot order=c

or 

qemu-system-x86_64 -m 1G -bios /usr/share/ovmf/OVMF.fd -drive file=disk.img,format=raw,if=ide
```