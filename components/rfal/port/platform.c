/*
 * ESP-IDF implementation of the RFAL platform layer (see platform.h).
 */
#include "platform.h"
#include "st_errno.h"
#include "st25r3916_irq.h"

#include "driver/spi_master.h"
#include "esp_log.h"

#include <string.h>

/* ------------------------------------------------------------
 * Shared-state mutexes (task context everywhere: the IRQ service
 * runs as a task, never as a real ESP32 ISR).
 * ------------------------------------------------------------ */
static SemaphoreHandle_t s_com_mutex;
static SemaphoreHandle_t s_worker_mutex;
static SemaphoreHandle_t s_irq_mutex;

static void mutex_init(void)
{
    if (s_com_mutex == NULL) {
        s_com_mutex    = xSemaphoreCreateMutex();
        s_worker_mutex = xSemaphoreCreateMutex();
        s_irq_mutex    = xSemaphoreCreateMutex();
    }
}

void pltf_protect_com(void)
{
    mutex_init();
    xSemaphoreTake(s_com_mutex, portMAX_DELAY);
}

void pltf_unprotect_com(void)
{
    xSemaphoreGive(s_com_mutex);
}

void pltf_protect_worker(void)
{
    mutex_init();
    xSemaphoreTake(s_worker_mutex, portMAX_DELAY);
}

void pltf_unprotect_worker(void)
{
    xSemaphoreGive(s_worker_mutex);
}

void pltf_protect_interrupt_status(void)
{
    mutex_init();
    xSemaphoreTake(s_irq_mutex, portMAX_DELAY);
}

void pltf_unprotect_interrupt_status(void)
{
    xSemaphoreGive(s_irq_mutex);
}

/* ------------------------------------------------------------
 * GPIO
 * ------------------------------------------------------------ */
bool pltf_gpio_is_high(int port, int pin)
{
    (void)port;
    return gpio_get_level((gpio_num_t)pin) != 0;
}

/* ------------------------------------------------------------
 * Timers (1 ms resolution, matching ST's platform contract)
 * ------------------------------------------------------------ */
uint32_t pltf_get_systick(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

uint32_t pltf_timer_create(uint16_t tmo_ms)
{
    return pltf_get_systick() + (uint32_t)tmo_ms;
}

bool pltf_timer_is_expired(uint32_t timer)
{
    uint32_t uDiff = timer - pltf_get_systick();
    return (int32_t)uDiff < 0;
}

void pltf_timer_destroy(uint32_t timer)
{
    (void)timer;
}

/* ------------------------------------------------------------
 * SPI (shared SPI3 bus, ST25R3916 device with hardware CS)
 * ------------------------------------------------------------ */
#define PLTF_SPI_BUF_LEN   1024          /* >= ST25R3916 CMD+FIFO (517) */

static spi_device_handle_t s_spi;
/* Bounce buffers: guarantees 4-byte-aligned DMA-capable memory regardless
 * of the alignment of the caller's buffers. */
static uint8_t s_dma_tx[PLTF_SPI_BUF_LEN] __attribute__((aligned(4)));
static uint8_t s_dma_rx[PLTF_SPI_BUF_LEN] __attribute__((aligned(4)));

void pltf_spi_set_device(void *dev)
{
    s_spi = (spi_device_handle_t)dev;
}

int pltf_spi_txrx(const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    if (len == 0) {
        return ERR_NONE;
    }
    if (len > PLTF_SPI_BUF_LEN || s_spi == NULL) {
        return ERR_IO;
    }

    if (tx != NULL) {
        memcpy(s_dma_tx, tx, len);
    } else {
        memset(s_dma_tx, 0, len);
    }

    spi_transaction_t t = { 0 };
    t.length    = (size_t)len * 8;
    t.rxlength  = (size_t)len * 8;      /* always full duplex */
    t.tx_buffer = s_dma_tx;
    t.rx_buffer = s_dma_rx;
    esp_err_t err = spi_device_polling_transmit(s_spi, &t);
    if (err != ESP_OK) {
        return ERR_IO;
    }

    if (rx != NULL && rx != tx) {
        memcpy(rx, s_dma_rx, len);
    } else if (rx != NULL) {
        memcpy(rx, s_dma_rx, len);      /* in == out: ST com layer expects
                                           the reply in the same buffer */
    }
    return ERR_NONE;
}

/* ------------------------------------------------------------
 * IRQ service task
 *
 * st25r3916Isr() reads the IRQ registers over SPI, so it must run in
 * task context. This task polls the active-high IRQ line and calls it;
 * ~1 ms latency is far below the response timeouts used at 106 kbps.
 * ------------------------------------------------------------ */
static TaskHandle_t s_irq_task;

static void irq_task(void *arg)
{
    (void)arg;
    mutex_init();
    for (;;) {
        if (gpio_get_level((gpio_num_t)NFC_IRQ_GPIO) != 0) {
            st25r3916Isr();
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void pltf_irq_start(void)
{
    if (s_irq_task != NULL) {
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << NFC_IRQ_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);

    if (xTaskCreate(irq_task, "nfc_irq", 3072, NULL, 6, &s_irq_task) != pdPASS) {
        s_irq_task = NULL;
    }
}
