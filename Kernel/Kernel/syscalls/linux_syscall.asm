BITS 64
DEFAULT REL

SECTION .text

EXTERN gdt_tss
EXTERN linux_syscall_dispatch
EXTERN task_user_address_space
GLOBAL linux_syscall_stub

linux_syscall_stub:
    mov [rel gdt_tss + 104], rsp
    cmp qword [rel gdt_tss + 4], 0
    jz .halt
    mov rsp, [rel gdt_tss + 4]

    push qword 0x1B
    push qword [rel gdt_tss + 104]
    push r11
    push qword 0x23
    push rcx
    push qword 0
    push qword 0x100

    push rax
    push rbx
    push rcx
    push rdx
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    mov rax, [rel gdt_tss + 112]
    test rax, rax
    jz .halt
    mov cr3, rax
    mov ax, 0x10
    mov ds, ax
    mov es, ax

    mov rdi, rsp
    mov r12, rsp
    and rsp, -16
    call linux_syscall_dispatch
    mov rsp, rax

    test byte [rsp + 144], 3
    jz .kernel_return
    ; User frames return through the KPTI trampoline to restore user CR3.
    mov r12, rsp
    and rsp, -16
    call task_user_address_space
    mov rsp, r12
    test rax, rax
    jz .halt
    mov rsi, rax
    mov rdi, rsp
    mov rax, 0xFFFFFF0000002000
    jmp rax

; A syscall may schedule the kernel idle frame when no user task is runnable.
.kernel_return:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16
    iretq

.halt:
    cli
    hlt
    jmp .halt

SECTION .note.GNU-stack noalloc noexec nowrite progbits
