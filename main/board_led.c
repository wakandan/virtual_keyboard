// The RGB LED (WS2812) keeps whatever color it was last sent until power is
// removed; a chip reset doesn't clear it, and factory demos often leave it lit.
// Send it "off" at boot on the pins dev boards use for it.

#include "board_led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "led_strip.h"

static const char *TAG = "led";

static void clear_on(int gpio)
{
    led_strip_config_t cfg = {
        .strip_gpio_num = gpio,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    led_strip_rmt_config_t rmt = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
    };
    led_strip_handle_t strip;
    if (led_strip_new_rmt_device(&cfg, &rmt, &strip) != ESP_OK) {
        return;
    }
    led_strip_clear(strip);
    led_strip_del(strip);
    // Hold the data line low so stray noise can't latch a new color.
    gpio_reset_pin(gpio);
    gpio_set_direction(gpio, GPIO_MODE_OUTPUT);
    gpio_set_level(gpio, 0);
}

void board_led_off(void)
{
    clear_on(48);  // ESP32-S3-DevKitC-1 v1.0 and most clones
    clear_on(38);  // DevKitC-1 v1.1
    ESP_LOGI(TAG, "RGB LED off");
}
