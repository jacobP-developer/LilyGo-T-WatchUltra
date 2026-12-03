#pragma once

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_types.h"

// ------------------------------------------------------------
// System I2C (AXP2101 PMU, XL9555 IO expander, CST9217 Touch)
// ------------------------------------------------------------
#define BOARD_I2C_SDA       GPIO_NUM_3
#define BOARD_I2C_SCL       GPIO_NUM_2

#define AXP2101_ADDR        0x34
#define XL9555_ADDR         0x20

// XL9555 registers
#define XL9555_OUTPUT_PORT0 0x02
#define XL9555_OUTPUT_PORT1 0x03
#define XL9555_CONFIG_PORT0 0x06
#define XL9555_CONFIG_PORT1 0x07

// AXP2101 registers
#define AXP2101_STATUS1         0x00 // bit3: battery present, bit5: VBUS good
#define AXP2101_STATUS2         0x01 // bits[2:0]: charge phase (see board_battery_get)
#define AXP2101_COMMON_CONFIG   0x10 // bit0: PWR_OFF (shutdown; VRTC domain stays up),
                                     // bit1: reset, bit2: PWRON-shutdown-PMIC enable
#define AXP2101_BATFET_CTRL     0x12 // bit3: BATFET enable (clear = disconnect battery)
#define AXP2101_BAT_PERCENT_DATA 0xA4 // E-gauge battery percentage (8-bit, %)
// AXP2101 rails (LilyGo T-Watch-Ultra power table). LDO_ONOFF_CTRL0 bit n:
// 0=ALDO1, 1=ALDO2, 2=ALDO3, 3=ALDO4, 4=BLDO1, 5=BLDO2, 6=DLDO1, 7=DLDO2.
#define AXP2101_LDO_ONOFF_CTRL0 0x90
#define AXP2101_ALDO1_VOLTAGE   0x92 // SD card rail, 3.3 V
#define AXP2101_ALDO2_VOLTAGE   0x93
#define AXP2101_ALDO3_VOLTAGE   0x94 // SX1262 radio rail (LilyGo power table)
#define AXP2101_ALDO4_VOLTAGE   0x95 // BHI260AP smart-sensor rail, 1.8 V (LilyGo power table)
#define AXP2101_BLDO1_VOLTAGE   0x96 // GNSS (u-blox MIA-M10Q) rail, 3.3 V
#define AXP2101_DLDO1_VOLTAGE   0x98 // NFC (ST25R3916) rail, 3.3 V
#define AXP2101_LDO4_BIT        3    // ALDO4 enable bit in LDO_ONOFF_CTRL0
#define AXP2101_BLDO1_BIT       4    // BLDO1 enable bit
#define AXP2101_DLDO1_BIT       6    // DLDO1 enable bit

// AXP2101 PWR button ("power key"): short/long press IRQs. Bit n latches in
// INTSTS reg (0x48 + n/8), bit n%8; enable in INTEN reg 0x40 + n/8.
#define AXP2101_INTEN2          0x41
#define AXP2101_INTSTS2         0x49
#define AXP2101_IRQ_PEK_LONG    (1u << 2)  // bit 10 -> INTSTS2 bit2
#define AXP2101_IRQ_PEK_SHORT   (1u << 3)  // bit 11 -> INTSTS2 bit3

// Bosch BHI260AP smart sensor (accelerometer hub, real step counting)
#define BHI260AP_ADDR           0x28

// PCF85063A real-time clock (0x51 on this board)
#define PCF85063A_ADDR          0x51
#define PCF85063A_REG_CTRL1     0x00
#define PCF85063A_REG_SECONDS   0x04 // BCD; bit7 = oscillator-stop flag
#define PCF85063A_REG_MINUTES   0x05
#define PCF85063A_REG_HOURS     0x06
#define PCF85063A_REG_DAYS      0x07
#define PCF85063A_REG_WEEKDAYS  0x08
#define PCF85063A_REG_MONTHS    0x09
#define PCF85063A_REG_YEARS     0x0A

// BOOT button (also the PMU-free wake source for light sleep)
#define BOOT_BTN_GPIO           GPIO_NUM_0

// ------------------------------------------------------------
// Shared SPI bus (SD card, SX1262 LoRa, ST25R3916 NFC)
// (LilyGO T-Watch-Ultra pin mapping, wiki.lilygo.cc)
// ------------------------------------------------------------
#define BOARD_SPI_HOST          SPI3_HOST
#define BOARD_SPI_MOSI          GPIO_NUM_34
#define BOARD_SPI_MISO          GPIO_NUM_33
#define BOARD_SPI_SCK           GPIO_NUM_35

// ------------------------------------------------------------
// SX1262 LoRa radio (868 MHz variant)
// ------------------------------------------------------------
#define LORA_NSS_GPIO           GPIO_NUM_36
#define LORA_RST_GPIO           GPIO_NUM_47
#define LORA_BUSY_GPIO          GPIO_NUM_48
#define LORA_DIO1_GPIO          GPIO_NUM_14
#define LORA_FREQ_HZ_DEFAULT    868100000ULL

// ------------------------------------------------------------
// ST25R3916 NFC reader (13.56 MHz, ISO14443A/B, 15693, FeliCa)
// ------------------------------------------------------------
#define NFC_CS_GPIO             GPIO_NUM_4
#define NFC_IRQ_GPIO            GPIO_NUM_5

// ------------------------------------------------------------
// GNSS (u-blox MIA-M10Q) - wired to the UART0 pins. The console runs
// over USB-Serial/JTAG, so UART0 is free for NMEA. Powered from the
// AXP2101 BLDO1 rail (off at boot - must be enabled before use).
// ------------------------------------------------------------
#define GPS_UART_PORT           UART_NUM_0
#define GPS_UART_TX_PIN         GPIO_NUM_43 // ESP TX -> GNSS RX
#define GPS_UART_RX_PIN         GPIO_NUM_44 // GNSS TX -> ESP RX

// ------------------------------------------------------------
// SD card (microSD socket): SPI3 shared bus, detect via XL9555 P12
// (active low when a card is inserted), power from AXP2101 ALDO1.
// ------------------------------------------------------------
#define SD_CS_GPIO              GPIO_NUM_21
#define SD_DET_XL9555_BIT       4    // P12 = Port 1 bit 4
#define SD_SPI_CLOCK_HZ         20000000

// ------------------------------------------------------------
// Display (CO5300 AMOLED, 410x502 QSPI)
// ------------------------------------------------------------
#define LCD_H_RES           410
#define LCD_V_RES           502

// The CO5300 die is wider than the visible 410-px window. The visible
// area starts at column 22, row 0 (see LilyGo LilyGoDispQSPI::setRotation,
// and the panel's own 0x2A/0x2B window: 0x0016..0x01AF / 0x0000..0x01F5).
// Every draw must be offset by this gap or the image is shifted/sheared.
#define LCD_X_GAP           22
#define LCD_Y_GAP           0

#define LCD_QSPI_CS         GPIO_NUM_41
#define LCD_QSPI_PCLK       GPIO_NUM_40
#define LCD_QSPI_D0         GPIO_NUM_38
#define LCD_QSPI_D1         GPIO_NUM_39
#define LCD_QSPI_D2         GPIO_NUM_42
#define LCD_QSPI_D3         GPIO_NUM_45
#define LCD_RST             GPIO_NUM_37

#define LCD_HOST            SPI2_HOST

// ------------------------------------------------------------
// Touch (CST9217, I2C)
// ------------------------------------------------------------
#define TOUCH_I2C_ADDR      0x1A
#define TOUCH_INT_GPIO      GPIO_NUM_12
// Touch RST is controlled via XL9555 P08 (EXPANDS_TOUCH_RST)
// P08 is bit 0 of Port 1, NOT bit 8 of Port 0 - use the Port 1 registers above.
#define TOUCH_RST_VIA_XL9555 1
#define TOUCH_RST_XL9555_BIT 0 // P08 = Port1 bit0
// ------------------------------------------------------------
// Audio (verified against LilyGoLib docs + reference port)
// Not yet driven by this firmware; pins reserved.
// ------------------------------------------------------------
// PDM microphone: TDK T3902 (LilyGoLib docs/hardware/lilygo-t-watch-ultra.md,
// variants/lilygo_twatch_ultra/pins_arduino.h -> USING_PDM_MICROPHONE).
// Captured on the I2S0 peripheral in PDM RX mode.
#define MIC_SCK_PIN         GPIO_NUM_17  // PDM clock
#define MIC_DAT_PIN         GPIO_NUM_18  // PDM data

// Speaker: I2S DAC/amp output (BCLK/WS/DOUT), power-enabled by the
// AXP2101's BLDO2 rail (LilyGoLib hardware doc, PMU table).
#define SPK_BCLK_PIN        GPIO_NUM_9
#define SPK_WCLK_PIN        GPIO_NUM_10
#define SPK_DOUT_PIN        GPIO_NUM_11
