#pragma once

// ---------------------------------------------------------------------------
// Arduino compatibility shim for the MeshCore component (ESP-IDF build).
// Implements exactly the Arduino API surface used by the vendored MCLite /
// MeshCore sources. No Arduino core is present in an ESP-IDF build, so these
// are backed by ESP-IDF primitives directly.
// ---------------------------------------------------------------------------

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>

#include "esp_timer.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"

#ifdef __cplusplus

// ---------------------------------------------------------------- timing ---

inline unsigned long millis() {
    return (unsigned long)(esp_timer_get_time() / 1000LL);
}

inline unsigned long micros() {
    return (unsigned long)(esp_timer_get_time());
}

inline void delay(uint32_t ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));
}

inline void delayMicroseconds(uint32_t us) {
    ets_delay_us(us);
}

inline void yield() {
    vTaskDelay(1);
}

// --------------------------------------------------------------- random ----

inline void randomSeed(unsigned long seed) {
    (void)seed;   // hardware RNG, no seeding needed
}

inline long random(long howbig) {
    if (howbig <= 0) return 0;
    uint32_t x = esp_random();
    return (long)(x % (uint32_t)howbig);
}

inline long random(long howsmall, long howbig) {
    if (howsmall >= howbig) return howsmall;
    long diff = howbig - howsmall;
    return random(diff) + howsmall;
}

// ----------------------------------------------------------- math helpers ---

#ifndef constrain
#define constrain(amt, low, high) \
    ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#endif

#ifndef ARDUINO_MAP
#define ARDUINO_MAP
inline long map(long x, long in_min, long in_max, long out_min, long out_max) {
    long divisor = in_max - in_min;
    if (divisor == 0) return -1;
    return (x - in_min) * (out_max - out_min) / divisor + out_min;
}
#endif

// newlib provides abs/min/max via stdlib.h; ESP-IDF has them. Nothing to do.

// --------------------------------------------------------------- itoa ------

// Used by mc/helpers/TxtDataHelpers.cpp (falls back when <api/itoa.h> absent).
inline char* itoa(int value, char* result, int base) {
    if (base < 2 || base > 36) { *result = '\0'; return result; }
    char* ptr = result;
    char* ptr1 = result;
    char tmp_char;
    int tmp_value = value;
    do {
        int digit = value % base;
        value /= base;
        *ptr++ = (digit < 10) ? (char)('0' + digit) : (char)('a' + digit - 10);
    } while (value);
    if (tmp_value < 0 && base == 10) *ptr++ = '-';
    *ptr-- = '\0';
    while (ptr1 < ptr) {
        tmp_char = *ptr;
        *ptr-- = *ptr1;
        *ptr1++ = tmp_char;
    }
    return result;
}

inline char* ltoa(long value, char* result, int base) {
    return itoa((int)value, result, base);
}

inline char* utoa(unsigned value, char* result, int base) {
    itoa((int)value, result, base);
    return result;
}

inline char* ultoa(unsigned long value, char* result, int base) {
    itoa((int)value, result, base);
    return result;
}

#include "WString.h"
#include "Stream.h"

#endif  // __cplusplus
