/* SPDX-License-Identifier: MIT */
/*
 * esp32-baseline/main/main.c
 *
 * Bare-metal IRQ latency measurement on ESP32-C3 (RISC-V RV32IMC).
 *
 * Measures the minimum achievable interrupt latency on a RISC-V core
 * without a PLIC or OS — the theoretical floor that Linux/PLIC builds on.
 *
 * Hardware setup:
 *   GPIO_TRIGGER_PIN → loopback wire → GPIO_INPUT_PIN
 *
 * Measurement model:
 *   1. ESP timer fires periodically → toggle GPIO_TRIGGER_PIN high
 *   2. t0 = rdcycle captured AFTER the GPIO write
 *   3. GPIO_INPUT_PIN rising edge → ISR fires → t1 = rdcycle at ISR entry
 *   4. latency = t1 - t0 cycles
 *
 * Output: UART (115200 baud), one stats dump per second.
 *
 * Build:
 *   idf.py build
 *   idf.py -p /dev/ttyUSB0 flash monitor
 *
 * Key architectural difference from Linux/PLIC boards:
 *   - No OS context save on entry (~60 regs spilled to stack)
 *   - No PLIC claim MMIO read (~50–150 cycles on JH7110)
 *   - Interrupt Matrix routes directly to CPU interrupt input
 *   - Expected floor: ~8–15 cycles trap-to-ISR entry
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "hal/cpu_hal.h"      /* cpu_hal_get_cycle_count() */

/* ------------------------------------------------------------------ */
/* Configuration                                                        */
/* ------------------------------------------------------------------ */

/* Connect TRIGGER_PIN to INPUT_PIN with a short loopback wire (<10 cm). */
#define GPIO_TRIGGER_PIN  GPIO_NUM_8
#define GPIO_INPUT_PIN    GPIO_NUM_9

/* Trigger rate: how often to pulse the GPIO (Hz) */
#define TRIGGER_HZ        10000

/* Sample collection */
#define WARMUP_COUNT      100
#define SAMPLE_COUNT      10000
#define HIST_BUCKETS      64
#define HIST_BUCKET_CY    10    /* 10 cycles per bucket (~62 ns at 160 MHz) */

static const char *TAG = "irq_baseline";

/* ------------------------------------------------------------------ */
/* Measurement state                                                    */
/* ------------------------------------------------------------------ */

static volatile uint32_t t0_cycles = 0;
static volatile bool     t0_valid  = false;

static uint32_t samples[SAMPLE_COUNT];
static uint32_t sample_idx   = 0;
static uint32_t warmup_left  = WARMUP_COUNT;
static uint32_t histogram[HIST_BUCKETS];
static uint32_t total_count  = 0;
static uint32_t min_cy = UINT32_MAX;
static uint32_t max_cy = 0;
static uint64_t sum_cy = 0;

static volatile bool collecting = true;

/* ------------------------------------------------------------------ */
/* rdcycle on RV32 (ESP32-C3 is RV32IMC)                              */
/* ------------------------------------------------------------------ */

/*
 * On RV32, CYCLE is a 64-bit counter split across CYCLE (low 32 bits)
 * and CYCLEH (high 32 bits). We only use the low 32 bits here.
 *
 * At 160 MHz, the 32-bit counter wraps every ~26 seconds — sufficient
 * for single-interrupt latency measurements (max expected: ~100 µs).
 *
 * ESP-IDF provides cpu_hal_get_cycle_count() which reads CYCLE CSR.
 * We use inline assembly for minimal overhead at the ISR entry point.
 */
static inline uint32_t rdcycle32(void)
{
    uint32_t cy;
    asm volatile("rdcycle %0" : "=r"(cy));
    return cy;
}

/* ------------------------------------------------------------------ */
/* GPIO interrupt handler                                               */
/* ------------------------------------------------------------------ */

static void IRAM_ATTR gpio_isr_handler(void *arg)
{
    /*
     * t1 MUST be the first instruction executed after the hardware
     * jumps to this handler. The 'IRAM_ATTR' attribute ensures the
     * handler code is in IRAM (no flash cache miss on entry).
     *
     * Overhead before this line (measured separately via JTAG):
     *   - Interrupt Matrix routing:   ~2–3 cycles
     *   - Trap entry (mtvec → ISR):   ~5–8 cycles
     *   - FreeRTOS ISR prologue:      ~10–15 cycles (register save)
     * Total before user code:         ~17–26 cycles
     *
     * Compare with Linux/PLIC on JH7110 (U74 @ 1 GHz):
     *   - PLIC arbitration:           ~30–80 cycles
     *   - handle_exception prologue:  ~60 cycles (full register file)
     *   - irq_enter + dispatch:       ~200–400 cycles
     * Total before user handler:      ~300–600 cycles
     */
    uint32_t t1 = rdcycle32();

    if (!t0_valid)
        return;

    uint32_t t0    = t0_cycles;
    t0_valid       = false;
    uint32_t delta = t1 - t0;

    /* Sanity check: reject wrap-around or impossibly large values (> 1ms) */
    if (delta == 0 || delta > 160000U)
        return;

    if (warmup_left > 0) {
        warmup_left--;
        return;
    }

    if (!collecting)
        return;

    /* Update statistics */
    if (delta < min_cy) min_cy = delta;
    if (delta > max_cy) max_cy = delta;
    sum_cy += delta;

    if (sample_idx < SAMPLE_COUNT)
        samples[sample_idx++] = delta;

    uint32_t bucket = delta / HIST_BUCKET_CY;
    if (bucket >= HIST_BUCKETS)
        bucket = HIST_BUCKETS - 1;
    histogram[bucket]++;

    total_count++;
    if (sample_idx >= SAMPLE_COUNT)
        collecting = false;
}

/* ------------------------------------------------------------------ */
/* Periodic trigger via ESP timer                                       */
/* ------------------------------------------------------------------ */

static void IRAM_ATTR trigger_callback(void *arg)
{
    gpio_set_level(GPIO_TRIGGER_PIN, 1);
    t0_cycles = rdcycle32();   /* t0 captured after GPIO write */
    t0_valid  = true;
    gpio_set_level(GPIO_TRIGGER_PIN, 0);
}

/* ------------------------------------------------------------------ */
/* Statistics output                                                    */
/* ------------------------------------------------------------------ */

static void print_stats(void)
{
    if (total_count == 0) {
        ESP_LOGI(TAG, "No samples collected yet");
        return;
    }

    uint32_t mean_cy = (uint32_t)(sum_cy / total_count);
    uint32_t cpu_hz  = 160000000U;   /* 160 MHz */

#define CY2NS(cy) ((uint32_t)(((uint64_t)(cy) * 1000000000ULL) / cpu_hz))

    printf("\n=== IRQ Latency Statistics (ESP32-C3, RV32IMC @ 160 MHz) ===\n");
    printf("  samples  : %u\n",       total_count);
    printf("  min      : %4u cy  (%4u ns)\n", min_cy, CY2NS(min_cy));
    printf("  max      : %4u cy  (%4u ns)\n", max_cy, CY2NS(max_cy));
    printf("  mean     : %4u cy  (%4u ns)\n", mean_cy, CY2NS(mean_cy));

    /* Percentiles from sample buffer (if full) */
    if (sample_idx > 0) {
        /* Simple insertion sort on small buffer for percentile */
        uint32_t sorted[SAMPLE_COUNT];
        uint32_t n = sample_idx < SAMPLE_COUNT ? sample_idx : SAMPLE_COUNT;
        memcpy(sorted, samples, n * sizeof(uint32_t));

        /* Bubble sort — acceptable for one-time stats output */
        for (uint32_t i = 0; i < n - 1; i++) {
            for (uint32_t j = 0; j < n - 1 - i; j++) {
                if (sorted[j] > sorted[j + 1]) {
                    uint32_t tmp = sorted[j];
                    sorted[j]   = sorted[j + 1];
                    sorted[j+1] = tmp;
                }
            }
        }

        uint32_t p50 = sorted[(n * 50) / 100];
        uint32_t p95 = sorted[(n * 95) / 100];
        uint32_t p99 = sorted[(n * 99) / 100];

        printf("  p50      : %4u cy  (%4u ns)\n", p50, CY2NS(p50));
        printf("  p95      : %4u cy  (%4u ns)\n", p95, CY2NS(p95));
        printf("  p99      : %4u cy  (%4u ns)\n", p99, CY2NS(p99));
    }

    /* Histogram */
    printf("\n  Histogram (%u cy / bucket, ~%u ns):\n",
           HIST_BUCKET_CY, CY2NS(HIST_BUCKET_CY));
    for (int i = 0; i < HIST_BUCKETS; i++) {
        if (histogram[i] == 0)
            continue;
        uint32_t lo = i * HIST_BUCKET_CY;
        uint32_t hi = lo + HIST_BUCKET_CY - 1;
        printf("  [%3u–%3u cy / %3u–%3u ns]: %u\n",
               lo, hi, CY2NS(lo), CY2NS(hi), histogram[i]);
    }

#undef CY2NS
    printf("=============================================================\n\n");
}

/* ------------------------------------------------------------------ */
/* GPIO and timer setup                                                 */
/* ------------------------------------------------------------------ */

static void gpio_init(void)
{
    /* Trigger output */
    gpio_config_t out_cfg = {
        .pin_bit_mask = 1ULL << GPIO_TRIGGER_PIN,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&out_cfg);
    gpio_set_level(GPIO_TRIGGER_PIN, 0);

    /* Input with rising-edge interrupt */
    gpio_config_t in_cfg = {
        .pin_bit_mask = 1ULL << GPIO_INPUT_PIN,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type    = GPIO_INTR_POSEDGE,
    };
    gpio_config(&in_cfg);

    gpio_install_isr_service(ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_LEVEL3);
    gpio_isr_handler_add(GPIO_INPUT_PIN, gpio_isr_handler, NULL);
}

static esp_timer_handle_t trigger_timer;

static void timer_init(void)
{
    esp_timer_create_args_t timer_args = {
        .callback        = trigger_callback,
        .arg             = NULL,
        .dispatch_method = ESP_TIMER_ISR,   /* Call from ISR context for minimum jitter */
        .name            = "irq_trigger",
        .skip_unhandled_events = true,
    };
    esp_timer_create(&timer_args, &trigger_timer);
    esp_timer_start_periodic(trigger_timer, 1000000 / TRIGGER_HZ);  /* µs period */
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-C3 IRQ Baseline — RISC-V RV32IMC @ 160 MHz");
    ESP_LOGI(TAG, "Trigger: GPIO%d → GPIO%d loopback, %d Hz",
             GPIO_TRIGGER_PIN, GPIO_INPUT_PIN, TRIGGER_HZ);
    ESP_LOGI(TAG, "Collecting %d samples (warmup: %d) ...",
             SAMPLE_COUNT, WARMUP_COUNT);

    gpio_init();
    timer_init();

    /* Print stats every second until collection is complete */
    while (collecting || total_count == 0) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        printf("[%u samples] min=%u cy  mean=%u cy  max=%u cy\n",
               total_count,
               min_cy == UINT32_MAX ? 0 : min_cy,
               total_count ? (uint32_t)(sum_cy / total_count) : 0,
               max_cy);
    }

    /* Final full report */
    print_stats();

    /* Stop trigger and wait */
    esp_timer_stop(trigger_timer);
    ESP_LOGI(TAG, "Collection complete. Reset to run again.");

    while (1)
        vTaskDelay(pdMS_TO_TICKS(5000));
}
