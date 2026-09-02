#ifndef _PMIC_H_
#define _PMIC_H_

#include <stdbool.h>

// Minimal AXP2101 PMIC access -- only what's needed to hardware-restart
// this board. The sibling scrolling_message project vendors the full
// ~550-line driver (battery gauge, charger config, ADC, IRQ setup); none
// of that is needed here, so this implements just the two operations
// this project actually uses rather than carrying all of it along.

// Reads the chip ID and returns whether an AXP2101 actually answered.
// Every function below no-ops unless this has returned true, so a board
// that doesn't have this PMIC (or has it wired differently) degrades to
// doing nothing rather than writing registers blindly.
bool pmic_init(void);

// True if pmic_init() found the chip.
bool pmic_present(void);

// Hardware power-cycles the board: the AXP2101 drops and restores its
// own regulated outputs -- including DCDC1/VCC3V3, which per this
// board's schematic supplies the RP2350's IOVDD/DVDD pins -- so the MCU
// genuinely loses power and cold-boots, equivalent to physically
// replugging the USB cable. Does not return when it works.
//
// This is deliberately NOT the same as the RP2350 resetting itself
// (watchdog_reboot()): that leaves the USB peripheral's state intact and
// was observed to hang this board outright. Going through the PMIC
// removes power from the MCU entirely, which is the only thing observed
// to reliably clear a wedged USB link on this hardware.
void pmic_hard_restart(void);

#endif // !_PMIC_H_
