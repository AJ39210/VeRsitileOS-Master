# Mouse input

[`mouse.c`](../../../../Kernel/Drivers/Mouse/mouse.c) owns mouse initialization status and input event handling. It accepts USB report deltas/buttons, and exposes event reads for consumers. `kmain()` attempts PS/2 mouse initialization during boot; USB reports arrive through the HID path.

PS/2 packet sign bits are checked before deltas are published, overflow packets preserve button state but contribute no movement, and malformed packets are discarded rather than sliding the packet window through movement bytes. After a framing error, two consecutive valid packets are required before events resume, preventing misaligned motion data from being mistaken for button presses. The shared event ring protects updates from concurrent interrupt/polling producers.

This source is the shared input-side handler, not a USB host controller driver. The controller and report parsing layers are documented in [USB xHCI](../Usb/main.md) and [HID](../HID/main.md).

API: [`Include/mouse.h`](../../../../Kernel/Include/mouse.h).
