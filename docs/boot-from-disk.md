```sh
# From the repository root:
qemu-system-x86_64 -m 1G -drive file=Kernel/disk.img,format=raw,if=ide -boot order=c -audiodev pa,id=audio -device intel-hda -device hda-output,audiodev=audio

or 

qemu-system-x86_64 -m 1G -bios /usr/share/ovmf/OVMF.fd -drive file=Kernel/disk.img,format=raw,if=ide -audiodev pa,id=audio -device intel-hda -device hda-output,audiodev=audio


# Or, from the Kernel/ directory:
qemu-system-x86_64 -m 1G -drive file=disk.img,format=raw,if=ide -boot order=c -audiodev pa,id=audio -device intel-hda -device hda-output,audiodev=audio

or 

qemu-system-x86_64 -m 1G -bios /usr/share/ovmf/OVMF.fd -drive file=disk.img,format=raw,if=ide -audiodev pa,id=audio -device intel-hda -device hda-output,audiodev=audio
```

These commands route emulated Intel HD Audio to the host's PulseAudio server.
The Makefile targets also accept `QEMU_AUDIO_BACKEND=alsa` or another QEMU
audio backend when PulseAudio is unavailable.

The live and installed Limine entries pass `quiet-splash` to the kernel, which
draws a centered 160x160 logo mark from `system/usr/local/boot/bootsplash.png`
on black during startup. A rounded progress bar advances as kernel self-tests
complete and tasking starts. Remove that token from the corresponding `cmdline`
entry to disable the kernel splash.