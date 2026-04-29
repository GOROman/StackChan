/*
 * SPDX-FileCopyrightText: 2026 GOROman / null-bot
 *
 * SPDX-License-Identifier: MIT
 */

#include "wake_manager.h"

#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "driver/rtc_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "WakeManager";

// Cache the wake reason determined at boot so it survives the AW9523
// register read clearing the latch.
static wake_reason_t s_cached_wake_reason = WAKE_REASON_UNKNOWN;
static bool s_cached_valid                = false;

extern "C" wake_reason_t wake_manager_check_boot_reason(void)
{
    if (s_cached_valid) {
        return s_cached_wake_reason;
    }

    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    ESP_LOGI(TAG, "ESP wake cause = %d", (int)cause);

    switch (cause) {
        case ESP_SLEEP_WAKEUP_EXT0:
            // Source comes from AW9523 INTN, but multiple lines share that
            // INTN net (P1_2 = Si12T head touch, plus FT6336U etc.). We can't
            // tell which one fired without reading AW9523 P1, and I2C may not
            // yet be initialised at this point. Default to OTHER_EXT0 and let
            // the board init call wake_manager_resolve_ext0_source() once the
            // AW9523 driver is up.
            s_cached_wake_reason = WAKE_REASON_OTHER_EXT0;
            break;
        case ESP_SLEEP_WAKEUP_UNDEFINED:
        case ESP_SLEEP_WAKEUP_ALL:
            s_cached_wake_reason = WAKE_REASON_POWER_ON;
            break;
        default:
            s_cached_wake_reason = WAKE_REASON_OTHER_EXT0;
            break;
    }

    s_cached_valid = true;
    return s_cached_wake_reason;
}

extern "C" wake_reason_t wake_manager_resolve_ext0_source(uint8_t aw9523_input_port1)
{
    // Only refine an EXT0 result; ignore other wake causes.
    if (s_cached_wake_reason != WAKE_REASON_OTHER_EXT0 &&
        s_cached_wake_reason != WAKE_REASON_HEAD_TOUCH_SI12T &&
        s_cached_wake_reason != WAKE_REASON_FT6336_OR_OTHER) {
        return s_cached_wake_reason;
    }

    // AW9523 P1_2 is held low (active-low INT) by Si12T while a touch is held.
    // If P1_2 reads 0, we attribute the wake to Si12T; otherwise it was some
    // other line on P1 (e.g. FT6336U) and we keep OTHER_EXT0.
    bool p1_2_asserted = ((aw9523_input_port1 & (1u << 2)) == 0);
    if (p1_2_asserted) {
        s_cached_wake_reason = WAKE_REASON_HEAD_TOUCH_SI12T;
    } else {
        s_cached_wake_reason = WAKE_REASON_OTHER_EXT0;
    }
    ESP_LOGI(TAG, "Resolved EXT0 source: P1=0x%02x -> reason=%d",
             (unsigned)aw9523_input_port1, (int)s_cached_wake_reason);
    return s_cached_wake_reason;
}

extern "C" void wake_manager_enter_deep_sleep(void)
{
    ESP_LOGW(TAG, "Entering deep sleep, wake on GPIO%d (low)",
             (int)WAKE_MANAGER_AW9523_INT_GPIO);

    // ext0 wake on GPIO21 going LOW. AW9523 INTN is active-low.
    // GPIO21 is an RTC IO on ESP32-S3, so ext0 is supported.
    esp_err_t err = esp_sleep_enable_ext0_wakeup(WAKE_MANAGER_AW9523_INT_GPIO, 0);
    if (err != ESP_OK) {
        // Entering deep sleep without a wake source would brick the device
        // until a hard reset. Fall back to esp_restart() so the user gets a
        // recoverable reboot instead of a silent dead-end.
        ESP_LOGE(TAG, "esp_sleep_enable_ext0_wakeup failed: 0x%x; restarting instead of deep-sleeping",
                 err);
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
        // unreachable
        for (;;) {}
    }

    // Hold the GPIO so its pull config is preserved across deep sleep.
    rtc_gpio_pullup_en(WAKE_MANAGER_AW9523_INT_GPIO);
    rtc_gpio_pulldown_dis(WAKE_MANAGER_AW9523_INT_GPIO);

    esp_deep_sleep_start();
    // unreachable
    for (;;) {}
}
