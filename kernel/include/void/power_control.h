/* VoidOS ACPI power-control entry points. */
#ifndef VOID_POWER_H
#define VOID_POWER_H 1

#include <void/types.h>

/* Power operations do not return when invoked successfully. */
void acpi_poweroff(void) __attribute__((noreturn));
void x86_reboot(void) __attribute__((noreturn));

#endif
