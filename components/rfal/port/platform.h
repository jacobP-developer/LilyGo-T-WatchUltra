/*
 * ESP-IDF platform glue for ST's RFAL (ST25R3916).
 *
 * Modelled on ST's reference platform.h (linux_demo), simplified for this
 * board:
 *  - SPI: the ST25R3916 is added to the shared SPI3 bus as a device with
 *    hardware CS, so platformSpiSelect/Deselect are no-ops. All register /
 *    FIFO frames are exchanged as a single SPI transaction (ST25R_COM_
 *    SINGLETXRX), which is exactly what the hardware CS can guarantee.
 *  - IRQ: NFC_IRQ (GPIO 5) is active high. st25r3916Isr() performs SPI
 *    reads, so it cannot run in a real ESP32 ISR; a small task polls the
 *    pin and calls st25r3916Isr() from task context instead.
 */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_timer.h"

/* Xtensa's specreg.h (pulled in by the IDF headers above) #defines BR, SAR,
 * LCOUNT, ... as special-register numbers; RFAL uses BR as a struct member
 * name in rfal_nfcDep.h. Drop the colliding macro names. */
#undef BR
#undef SAR
#undef LBEG
#undef LEND
#undef LCOUNT
#undef ACCLO
#undef ACCHI
#undef SCOMPARE1

/* This component cannot depend on main (IDF build system), so the board's
 * NFC pins are fixed here and cross-checked in main/nfc_ctl.c. */
#ifndef NFC_CS_GPIO
#define NFC_CS_GPIO  4
#endif
#ifndef NFC_IRQ_GPIO
#define NFC_IRQ_GPIO 5
#endif

/* Single-frame SPI exchange: hardware CS stays low for the whole frame. */
#define ST25R_COM_SINGLETXRX

/* IRQ pin (active high). Port parameter is unused on this platform. */
#define ST25R_INT_PORT                 0
#define ST25R_INT_PIN                  NFC_IRQ_GPIO

/* CS is driven by the SPI peripheral; kept for completeness. */
#define ST25R_SS_PORT                  0
#define ST25R_SS_PIN                   NFC_CS_GPIO

/* ---------------------------------------------------------------------
 * Functions implemented in platform.c
 * ------------------------------------------------------------------- */
void     pltf_protect_com(void);
void     pltf_unprotect_com(void);
void     pltf_protect_worker(void);
void     pltf_unprotect_worker(void);
void     pltf_protect_interrupt_status(void);
void     pltf_unprotect_interrupt_status(void);

bool     pltf_gpio_is_high(int port, int pin);

uint32_t pltf_timer_create(uint16_t tmo_ms);
bool     pltf_timer_is_expired(uint32_t timer);
void     pltf_timer_destroy(uint32_t timer);
uint32_t pltf_get_systick(void);   /* 1 tick = 1 ms */

/* tx/rx: either may be NULL (tx-only / rx-only). Returns 0 = ERR_NONE. */
int      pltf_spi_txrx(const uint8_t *tx, uint8_t *rx, uint16_t len);

/* Inject the SPI device (created in main via board_spi_add_device). */
void     pltf_spi_set_device(void *dev);

/* IRQ service task (polls the IRQ pin, drives st25r3916Isr). */
void     pltf_irq_start(void);

/* ---------------------------------------------------------------------
 * Platform macros used by the RFAL sources
 * ------------------------------------------------------------------- */
#define platformProtectST25RComm()        pltf_protect_com()
#define platformUnprotectST25RComm()      pltf_unprotect_com()
#define platformProtectWorker()           pltf_protect_worker()
#define platformUnprotectWorker()         pltf_unprotect_worker()
#define platformProtectST25RIrqStatus()   pltf_protect_interrupt_status()
#define platformUnprotectST25RIrqStatus() pltf_unprotect_interrupt_status()

#define platformGpioSet(port, pin)        ((void)(port), gpio_set_level((gpio_num_t)(pin), 1))
#define platformGpioClear(port, pin)      ((void)(port), gpio_set_level((gpio_num_t)(pin), 0))
#define platformGpioToggle(port, pin)     ((void)(port), gpio_set_level((gpio_num_t)(pin), gpio_get_level((gpio_num_t)(pin)) ? 0 : 1))
#define platformGpioIsHigh(port, pin)     pltf_gpio_is_high((port), (pin))
#define platformGpioIsLow(port, pin)      (!platformGpioIsHigh((port), (pin)))

/* No LEDs on this board. */
#define platformLedsInitialize()          do {} while (0)
#define platformLedOff(port, pin)         do {} while (0)
#define platformLedOn(port, pin)          do {} while (0)

/* IRQ pin init / callback are handled by pltf_irq_start(). */
#define platformIrqST25RPinInitialize()   do {} while (0)
#define platformIrqST25RSetCallback(cb)   do { (void)(cb); } while (0)
#define platformIrqST25R3916SetCallback(cb) do { (void)(cb); } while (0)
#define platformIsr()                     do {} while (0)

/* CS handled by the SPI peripheral (single-frame transactions only). */
#define platformSpiSelect()               do {} while (0)
#define platformSpiDeselect()             do {} while (0)
#define platformSpiTxRx(txBuf, rxBuf, len) pltf_spi_txrx((txBuf), (rxBuf), (len))

/* ---------------------------------------------------------------------
 * RFAL feature configuration (ST reference: linux_demo platform.h).
 * Only what this board needs: NFC-A/T2T polling. Others stay on (library
 * default) where leaving them off would require code changes upstream.
 * ------------------------------------------------------------------- */
#define RFAL_FEATURE_LISTEN_MODE               false
#define RFAL_FEATURE_WAKEUP_MODE               false
#define RFAL_FEATURE_LOWPOWER_MODE             false
#define RFAL_FEATURE_NFCA                      true
#define RFAL_FEATURE_NFCB                      false
#define RFAL_FEATURE_NFCF                      false
#define RFAL_FEATURE_NFCV                      false
#define RFAL_FEATURE_T1T                       false
#define RFAL_FEATURE_T2T                       true
#define RFAL_FEATURE_T4T                       false
#define RFAL_FEATURE_ST25TB                    false
#define RFAL_FEATURE_ST25xV                    false
#define RFAL_FEATURE_DYNAMIC_ANALOG_CONFIG     false
#define RFAL_FEATURE_DPO                       false
#define RFAL_FEATURE_ISO_DEP                   false
#define RFAL_FEATURE_ISO_DEP_POLL              false
#define RFAL_FEATURE_ISO_DEP_LISTEN            false
#define RFAL_FEATURE_NFC_DEP                   false
#define RFAL_FEATURE_ISO_DEP_IBLOCK_MAX_LEN    256U
#define RFAL_FEATURE_NFC_DEP_BLOCK_MAX_LEN     64U
#define RFAL_FEATURE_NFC_RF_BUF_LEN            256U
#define RFAL_FEATURE_ISO_DEP_APDU_MAX_LEN      512U
#define RFAL_FEATURE_NFC_DEP_PDU_MAX_LEN       512U

/* I2C interface not used (RFAL_USE_I2C undefined); no-op stubs. */
#define platformI2CStart()                do {} while (0)
#define platformI2CStop()                 do {} while (0)
#define platformI2CRepeatStart()          do {} while (0)
#define platformI2CSlaveAddrWR(sA)        do { (void)(sA); } while (0)
#define platformI2CSlaveAddrRD(sA)        do { (void)(sA); } while (0)
#define platformI2CTx(txBuf, len, last, txOnly) do { (void)(txBuf); (void)(len); (void)(last); (void)(txOnly); } while (0)
#define platformI2CRx(rxBuf, len)         do { (void)(rxBuf); (void)(len); } while (0)

#define platformTimerCreate(t)            pltf_timer_create((t))
#define platformTimerIsExpired(t)         pltf_timer_is_expired((t))
#define platformTimerDestroy(t)           pltf_timer_destroy((t))
#define platformDelay(t)                  vTaskDelay(pdMS_TO_TICKS((uint32_t)(t)))
#define platformGetSysTick()              pltf_get_systick()

#define platformAssert(exp)               do { (void)(exp); } while (0)
#define platformErrorHandle()             do {} while (0)
#define platformLog(...)                  do {} while (0)

#endif /* PLATFORM_H */
