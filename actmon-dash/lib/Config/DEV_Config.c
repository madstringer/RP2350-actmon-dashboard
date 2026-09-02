/*****************************************************************************
* | File      	:   DEV_Config.c
* | Author      :   Waveshare Team
* | Function    :   Hardware underlying interface
* | Info        :
*----------------
* |	This version:   V1.0
* | Date        :   2025-03-20
* | Info        :   
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documnetation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of theex Software, and to permit persons to  whom the Software is
# furished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS OR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.
******************************************************************************/
#include "DEV_Config.h"
#include "qspi_pio.h"

uint slice_num;
uint dma_tx;
dma_channel_config c;

/**
 * GPIO read and write
**/
void DEV_Digital_Write(UWORD Pin, UBYTE Value)
{
    gpio_put(Pin, Value);
}

UBYTE DEV_Digital_Read(UWORD Pin)
{
    return gpio_get(Pin);
}

/**
 * SPI
**/
void DEV_SPI_WriteByte(uint8_t Value)
{
    spi_write_blocking(SPI_PORT, &Value, 1);
}

void DEV_SPI_Write_nByte(uint8_t pData[], uint32_t Len)
{
    spi_write_blocking(SPI_PORT, pData, Len);
}

/**
 * I2C
**/

// Every call below uses the *_timeout_us variants rather than the
// unbounded i2c_*_blocking ones this file originally shipped with.
//
// This bus is shared by the touch controller, RTC, IMU and -- critically
// -- the AXP2101 PMIC, which is what powers the RP2350 itself. Writing
// the PMIC's restart register cuts the MCU's own supply, possibly part
// way through that very I2C transaction, and the PMIC keeps running on
// VBUS afterwards. A slave interrupted mid-transfer can sit holding SDA
// low, and an unbounded i2c_write_blocking() against a held-low bus
// never returns: the firmware hangs before the display or touch are ever
// brought up. That is exactly the "frozen, unresponsive" board seen
// after an automatic PMIC restart.
//
// A timeout cannot repair the bus (see DEV_I2C_Bus_Recover() for that),
// but it does guarantee no single I2C device can wedge the whole
// firmware -- the worst case becomes one failed read, not a dead board.
#define DEV_I2C_TIMEOUT_US 10000 // ~30x the time a 2-byte transfer needs at 400kHz

void DEV_I2C_Write_Byte(uint8_t addr, uint8_t reg, uint8_t Value)
{
    uint8_t data[2] = {reg, Value};
    i2c_write_timeout_us(I2C_PORT, addr, data, 2, false, DEV_I2C_TIMEOUT_US);
}

void DEV_I2C_Write_nByte(uint8_t addr, uint8_t *pData, uint32_t Len)
{
    i2c_write_timeout_us(I2C_PORT, addr, pData, Len, false, DEV_I2C_TIMEOUT_US);
}

uint8_t DEV_I2C_Read_Byte(uint8_t addr, uint8_t reg)
{
    uint8_t buf = 0; // stays 0 if either half times out, rather than returning a stale/uninitialised byte
    if (i2c_write_timeout_us(I2C_PORT, addr, &reg, 1, true, DEV_I2C_TIMEOUT_US) < 0) {
        return 0;
    }
    i2c_read_timeout_us(I2C_PORT, addr, &buf, 1, false, DEV_I2C_TIMEOUT_US);
    return buf;
}

void DEV_I2C_Read_nByte(uint8_t addr,uint8_t reg, uint8_t *pData, uint32_t Len)
{
    if (i2c_write_timeout_us(I2C_PORT, addr, &reg, 1, true, DEV_I2C_TIMEOUT_US) < 0) {
        return;
    }
    i2c_read_timeout_us(I2C_PORT, addr, pData, Len, false, DEV_I2C_TIMEOUT_US);
}

// Clears a slave that is stuck holding SDA low from a transfer that was
// interrupted mid-byte -- which on this board happens when the PMIC cuts
// the MCU's power (see the comment above) while an I2C transfer is in
// flight. The slave is still waiting to finish clocking out its byte, so
// the bus looks permanently busy to the freshly-booted MCU.
//
// The standard remedy, applied here before i2c_init() takes the pins:
// drive SCL manually for up to 9 cycles (one full byte plus ACK) until
// the slave releases SDA, then form a STOP condition (SDA low->high
// while SCL is high) so it returns to idle.
void DEV_I2C_Bus_Recover(void)
{
    gpio_init(DEV_SCL_PIN);
    gpio_init(DEV_SDA_PIN);
    gpio_set_dir(DEV_SCL_PIN, GPIO_OUT);
    gpio_set_dir(DEV_SDA_PIN, GPIO_IN); // released; the pull-up decides the level
    gpio_pull_up(DEV_SDA_PIN);
    gpio_put(DEV_SCL_PIN, 1);
    sleep_us(10);

    for (int i = 0; i < 9 && !gpio_get(DEV_SDA_PIN); i++) {
        gpio_put(DEV_SCL_PIN, 0);
        sleep_us(5);
        gpio_put(DEV_SCL_PIN, 1);
        sleep_us(5);
    }

    // STOP: with SCL high, take SDA low then release it high.
    gpio_set_dir(DEV_SDA_PIN, GPIO_OUT);
    gpio_put(DEV_SDA_PIN, 0);
    sleep_us(5);
    gpio_put(DEV_SCL_PIN, 1);
    sleep_us(5);
    gpio_set_dir(DEV_SDA_PIN, GPIO_IN);
    sleep_us(10);
}

/**
 * GPIO Mode
**/
void DEV_GPIO_Mode(UWORD Pin, UWORD Mode)
{
    gpio_init(Pin);
    if(Mode == 0 || Mode == GPIO_IN) {
        gpio_set_dir(Pin, GPIO_IN);
    } else {
        gpio_set_dir(Pin, GPIO_OUT);
    }
}

/**
 * KEY Config
**/
void DEV_KEY_Config(UWORD Pin)
{
    gpio_init(Pin);
	gpio_pull_up(Pin);
    gpio_set_dir(Pin, GPIO_IN);
}

/**
 * delay x ms
**/
void DEV_Delay_ms(UDOUBLE xms)
{
    sleep_ms(xms);
}

void DEV_Delay_us(UDOUBLE xus)
{
    sleep_us(xus);
}

void DEV_GPIO_Init(void)
{
    gpio_init(TOUCH_RST_PIN);
    gpio_set_dir(TOUCH_RST_PIN, GPIO_OUT);
}

/**
 * IRQ
 **/
void DEV_IRQ_SET(uint gpio, uint32_t events, gpio_irq_callback_t callback)
{
    gpio_set_irq_enabled_with_callback(gpio,events,true,callback);
}

/******************************************************************************
function:	Module Initialize, the library and initialize the pins, SPI protocol
parameter:
Info:
******************************************************************************/
UBYTE DEV_Module_Init(void)
{
    stdio_init_all();   
    sleep_ms(100);

    set_sys_clock_khz(PLL_SYS_KHZ, true);
    clock_configure(
        clk_peri,
        0,                                                
        CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, 
        PLL_SYS_KHZ * 1000,                               
        PLL_SYS_KHZ * 1000                              
    );

    //GPIO
    DEV_GPIO_Init();

    //DMA
    dma_tx = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config(dma_tx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8); 
    channel_config_set_read_increment(&c, true); 
    channel_config_set_write_increment(&c, false); 
    channel_config_set_dreq(&c, pio_get_dreq(qspi.pio, qspi.sm, false));
    irq_set_enabled(DMA_IRQ_0, false);

    // I2C Config
    DEV_I2C_Bus_Recover();
    i2c_init(I2C_PORT, 400 * 1000);
    gpio_set_function(DEV_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(DEV_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(DEV_SDA_PIN);
    gpio_pull_up(DEV_SCL_PIN);
    
    printf("DEV_Module_Init OK \r\n");
    return 0;
}

void DEV_SET_PWM(uint8_t Value){
    if(Value<0 || Value >100){
        printf("DEV_SET_PWM Error \r\n");
    }else {
        pwm_set_chan_level(slice_num, PWM_CHAN_B, Value);
    }
}

/******************************************************************************
function:	Module exits, closes SPI and BCM2835 library
parameter:
Info:
******************************************************************************/
void DEV_Module_Exit(void)
{
    dma_channel_abort(dma_tx);
    i2c_deinit(I2C_PORT);
}
