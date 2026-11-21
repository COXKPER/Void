/* VoidOS privileged power-control syscall numbers. */
#ifndef VOID_POWER_H
#define VOID_POWER_H 1

#include <void/types.h>

#define SYS_reboot 517
#define SYS_poweroff 518
#define SYS_shutdown 519
/* Power operations do not return when invoked successfully. */
void acpi_poweroff(void) __attribute__((noreturn));
void x86_reboot(void) __attribute__((noreturn));

#endif
