# ACPI

[`acpi.c`](../../../../Kernel/Kernel/acpi/acpi.c) starts ACPI discovery from the firmware-provided RSDP physical address and HHDM offset. It provides firmware-table information needed by the APIC initialization path.

`kmain()` obtains the RSDP and HHDM values from Limine and passes them into `acpi_init()`. ACPI initialization is a prerequisite for the APIC setup used by the interrupt subsystem.

The ACPI parser also reads FADT PM1 control/reset registers and extracts the S5 sleep types from the DSDT. The privileged power-control syscall uses those values for shutdown; reboot uses the firmware reset register where available, then falls back to the keyboard controller and a triple-fault reset.

API: [`Include/acpi.h`](../../../../Kernel/Include/acpi.h).
