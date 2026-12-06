// reboot-bootloader: static aarch64 program, no libc.
// reboot(LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, "bootloader")
// Same syscall Android uses for `adb reboot bootloader`; on the B6 LK then enters fastboot.
// Used as a sign of life that needs neither USB gadget nor display.
// Build: aarch64-linux-gnu-as -o r.o reboot-bootloader.S && aarch64-linux-gnu-ld -static -o reboot-bootloader r.o

        .text
        .global _start
_start:
        mov     x8, #81                 // sync()
        svc     #0

        movz    x0, #0xdead             // LINUX_REBOOT_MAGIC1 = 0xfee1dead
        movk    x0, #0xfee1, lsl #16
        movz    x1, #0x1969             // LINUX_REBOOT_MAGIC2 = 0x28121969
        movk    x1, #0x2812, lsl #16
        movz    x2, #0xc3d4             // LINUX_REBOOT_CMD_RESTART2 = 0xa1b2c3d4
        movk    x2, #0xa1b2, lsl #16
        adr     x3, arg
        mov     x8, #142                // reboot
        svc     #0

        mov     x0, #1                  // only reached if reboot failed
        mov     x8, #93                 // exit
        svc     #0

arg:    .asciz  "bootloader"
