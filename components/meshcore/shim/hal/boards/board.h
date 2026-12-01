#pragma once

// ---------------------------------------------------------------------------
// Shim for MCLite's hal/boards/board.h — pin macros referenced by vendored
// sources. Radio pins come from the firmware's board_config.h; the watch has
// no SD slot.
// ---------------------------------------------------------------------------

#include "board_config.h"

#define TWATCH_LORA_CS    LORA_NSS_GPIO
#define TWATCH_LORA_IRQ   LORA_DIO1_GPIO
#define TWATCH_LORA_RST   LORA_RST_GPIO
#define TWATCH_LORA_BUSY  LORA_BUSY_GPIO
