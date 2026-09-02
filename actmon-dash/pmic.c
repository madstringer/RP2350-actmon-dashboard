#include "pico/stdlib.h"

#include "DEV_Config.h"
#include "pmic.h"

// Register/bit definitions below are from the AXP2101 datasheet
// (X-Powers, rev 1.0, Nov 2022), section 6.13 "Register".
#define AXP2101_I2C_ADDR        0x34

#define AXP2101_REG_IC_TYPE     0x03 // reads back the chip ID
#define AXP2101_CHIP_ID         0x4A

// REG 10: PMU common configuration. Datasheet section 6.13.2.7:
//   bit 1 = "Restart the SoC System, POWOFF/POWON and reset the related
//            registers"  (0: normal, 1: reset)
//   bit 0 = "Soft PWROFF"  (0: normal, 1: PWROFF)
// Bit 1 is the one used here: it powers the rails down AND back up as a
// single sequence. Bit 0 (a plain power-off) is deliberately not used --
// per section 6.5.4.2 the only automatic power-on sources are a VBUS or
// battery low->high edge, so on a board whose VBUS never drops (e.g.
// plugged into a self-powered USB hub) a soft power-off would never wake
// back up on its own.
#define AXP2101_REG_COMMON_CFG  0x10
#define AXP2101_RESTART_BIT     (1u << 1)

static bool s_present = false;

bool pmic_init(void)
{
    s_present = (DEV_I2C_Read_Byte(AXP2101_I2C_ADDR, AXP2101_REG_IC_TYPE) == AXP2101_CHIP_ID);
    return s_present;
}

bool pmic_present(void)
{
    return s_present;
}

void pmic_hard_restart(void)
{
    if (!s_present) {
        return;
    }
    // Read-modify-write rather than a bare write: every other bit in this
    // register is live configuration (off-discharge enable, PWROK restart
    // enable, the 16s-hold shutdown), and clobbering them to 0 would
    // silently change unrelated PMU behavior.
    uint8_t cfg = DEV_I2C_Read_Byte(AXP2101_I2C_ADDR, AXP2101_REG_COMMON_CFG);
    DEV_I2C_Write_Byte(AXP2101_I2C_ADDR, AXP2101_REG_COMMON_CFG, cfg | AXP2101_RESTART_BIT);
    // Power should drop out from under this core before the sleep ends.
    sleep_ms(500);
}
