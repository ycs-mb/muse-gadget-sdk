/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * CGotchi (Cheeko Gotchi v1.2, ALTIO AI): ESP32-S3R8 with 8 MB octal PSRAM,
 * 2.01" 240x296 JD9853 SPI LCD shown as 296x240 landscape, CST810 touch,
 * ES8311 speaker codec (its ADC isn't wired) plus an ES7210 for the two mics,
 * Vol-, middle (power) and Vol+ buttons, 600 mAh battery behind a soft power
 * latch on GPIO2. Pins, panel init and orientation follow the MicroPixel port
 * (ALTIO-AI-PRIVATE-LIMITED/micropixel-gotchi, platform/boards/cheeko-gotchi)
 * and the vendor's hardware test (ALTIO-AI-PRIVATE-LIMITED/cheeko-gotchi,
 * SKILL.md and firmware/hardware_test), both run on this board revision.
 */
#include <stdlib.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/rtc_io.h"
#include "driver/spi_master.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "boards/cheeko_gotchi_battery.h"
#include "boards/cheeko_gotchi_motion.h"
#include "muse_audio.h"
#include "muse_board.h"
#include "muse_mem.h"

static const char *TAG = "board";

#define LCD_W 296
#define LCD_H 240
#define LCD_GAP 24                 /* 296 of the controller's 320 lines reach the glass */
#define LCD_HOST SPI2_HOST
#define LCD_SCLK GPIO_NUM_9
#define LCD_MOSI GPIO_NUM_10
#define LCD_CS GPIO_NUM_14
#define LCD_DC GPIO_NUM_8
#define LCD_BL GPIO_NUM_13         /* active high */
#define DRAW_BUF_LINES 40

#define I2C_SDA GPIO_NUM_12
#define I2C_SCL GPIO_NUM_11
#define TP_ADDR 0x15
#define TP_I2C_HZ 100000           /* the CST810 NAKs now and then at 400 kHz with a finger down */
#define ACCEL_ADDR 0x19            /* SC7A20 or LIS2DH12: same registers and scale */
#define ACCEL_I2C_HZ 100000
#define ACCEL_POLL_MS 200
#define ACCEL_TIMEOUT_MS 5         /* a reading takes about 1 ms; LVGL waits for it */
#define ACCEL_RETRY_MS 1000        /* after a failed one, so a dead sensor costs LVGL little */

#define I2S_MCLK GPIO_NUM_5
#define I2S_BCLK GPIO_NUM_15
#define I2S_WS GPIO_NUM_16
#define I2S_DOUT GPIO_NUM_6        /* to the ES8311 */
#define I2S_DIN GPIO_NUM_7         /* from the ES7210 */

#define VOL_DOWN_GPIO GPIO_NUM_39  /* Vol-, active low */

/* V2 looks the same but moves these pins and puts the screen, touch and codecs
 * behind a switched rail. Its pins are read out of the vendor's V2 firmware
 * (Cgotchi repo, tools/app_site/private/firmware/v2-micropixel.bin, 0.9.8). */
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
#define PERIPH_EN GPIO_NUM_45      /* high powers the screen, touch and codecs */
#define BT_CHIP_EN GPIO_NUM_4      /* a separate Bluetooth chip, unused; low is off */
#define LCD_RST GPIO_NUM_18        /* also the CST810's only reset line */
#define PA_EN GPIO_NUM_38          /* amplifier, active high */
#define VOL_UP_GPIO GPIO_NUM_0     /* Vol+, active low */
#define AUX_GPIO GPIO_NUM_1        /* middle key, active high */
#define BATT_ADC_UNIT ADC_UNIT_2   /* GPIO17, half the pack voltage */
#define BATT_ADC ADC_CHANNEL_6
#else
#define LCD_RST GPIO_NUM_17        /* also the CST810's only reset line */
#define PA_EN GPIO_NUM_4           /* NS4150B, active high */
#define VOL_UP_GPIO GPIO_NUM_40    /* Vol+, active low */
#define AUX_GPIO GPIO_NUM_3        /* middle key, also powers the board on; active high */
#define POWER_OFF GPIO_NUM_2       /* high cuts the power on battery */
#endif

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_tp;
static i2c_master_dev_handle_t s_accel;   /* NULL: the picture stays put */
static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static muse_gpio_button_t s_vol_up, s_vol_down, s_aux;
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;   /* NULL: no battery level */
#endif

#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
/* Drives a power switch and holds it, so light sleep doesn't drop it. */
static esp_err_t power_switch(gpio_num_t pin, int level)
{
    const gpio_config_t cfg = { .pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_hold_dis(pin), TAG, "power switch release");
    ESP_RETURN_ON_ERROR(gpio_set_level(pin, level), TAG, "power switch level");
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "power switch pin");
    return gpio_hold_en(pin);
}

static esp_err_t battery_init(void)
{
    const adc_oneshot_unit_init_cfg_t adc_cfg = { .unit_id = BATT_ADC_UNIT };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&adc_cfg, &s_adc), TAG, "adc");
    const adc_oneshot_chan_cfg_t ch_cfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, BATT_ADC, &ch_cfg), TAG, "adc channel");
    const adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = BATT_ADC_UNIT,
        .chan = BATT_ADC,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    return adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali);
}

/*
 * The level only. The charger's status line goes to GPIO37, which the octal
 * PSRAM owns, so charging can't be read. USB shows only with a computer on the
 * other end: a wall charger looks like running on battery.
 */
static esp_err_t read_power(muse_power_t *out)
{
    static int filtered_mv;
    if (!s_cali) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Wi-Fi shares ADC2 and wins, so a read can time out. If they all do, the
     * caller keeps the last level. */
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int raw;
        if (adc_oneshot_read(s_adc, BATT_ADC, &raw) == ESP_OK) {
            sum += raw;
            n++;
        }
    }
    int mv;
    if (!n || adc_cali_raw_to_voltage(s_cali, sum / n, &mv) != ESP_OK) {
        return ESP_ERR_TIMEOUT;
    }
    gotchi_battery_update(&filtered_mv, mv, out);
    out->usb = usb_serial_jtag_is_connected();
    out->charging = false;
    out->charging_unknown = true;
    return ESP_OK;
}
#endif

static esp_err_t init(void)
{
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
    ESP_RETURN_ON_ERROR(power_switch(BT_CHIP_EN, 0), TAG, "bluetooth chip off");
    ESP_RETURN_ON_ERROR(power_switch(PERIPH_EN, 1), TAG, "peripheral power");
    vTaskDelay(pdMS_TO_TICKS(150));   /* as the vendor waits, before any I2C */
#else
    /* Low before anything else, or the board can switch itself off. Held,
     * since light sleep powers down the RTC pad registers. */
    rtc_gpio_init(POWER_OFF);
    rtc_gpio_set_direction(POWER_OFF, RTC_GPIO_MODE_OUTPUT_ONLY);
    rtc_gpio_set_level(POWER_OFF, 0);
    rtc_gpio_hold_en(POWER_OFF);
#endif

    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &s_i2c), TAG, "i2c");
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_vol_up, VOL_UP_GPIO), TAG, "vol+ button");
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_vol_down, VOL_DOWN_GPIO), TAG, "vol- button");
    ESP_RETURN_ON_ERROR(muse_gpio_button_init_high(&s_aux, AUX_GPIO), TAG, "aux button");
    /* The middle key is held at boot to power on; don't count that as a press. */
    s_aux.pressed = gpio_get_level(AUX_GPIO) == 1;
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
    if (battery_init() != ESP_OK) {
        ESP_LOGW(TAG, "battery level unavailable");
    }
#endif
    return ESP_OK;
}

/*
 * JD9853 (BOE WV020JAU-N80). esp_lcd has no driver for it, so this is a small
 * one: the panel maker's init sequence, then the standard MIPI DCS commands.
 */
typedef struct {
    esp_lcd_panel_t base;      /* first: esp_lcd hands back &base */
    esp_lcd_panel_io_handle_t io;
    int x_gap, y_gap;
    uint8_t madctl;
} jd9853_t;

#define JD_MY 0x80
#define JD_MX 0x40
#define JD_MV 0x20
#define JD_BGR 0x08

static const struct {
    uint8_t cmd, len;
    uint8_t data[32];
} s_jd_init[] = {
    { 0xDF, 2, { 0x98, 0x53 } },   /* unlock */
    { 0xDE, 1, { 0x00 } },         /* page 0 */
    { 0xB2, 1, { 0x25 } },
    { 0xB7, 4, { 0x00, 0x29, 0x00, 0x51 } },
    { 0xBB, 6, { 0x4F, 0x1A, 0x55, 0x73, 0x63, 0xF0 } },
    { 0xC0, 2, { 0x44, 0xA4 } },
    { 0xC1, 1, { 0x12 } },
    { 0xC3, 8, { 0x7D, 0x07, 0x14, 0x06, 0xC8, 0x71, 0x6C, 0x77 } },
    { 0xC4, 12, { 0x00, 0x00, 0x94, 0x79, 0x25, 0x0A, 0x16, 0x79, 0x25, 0x0A, 0x16, 0x82 } },
    { 0xC8, 32, { 0x3F, 0x34, 0x2D, 0x26, 0x2B, 0x2B, 0x25, 0x24, 0x23, 0x22, 0x20, 0x17, 0x14, 0x0E, 0x06, 0x00,
                  0x3F, 0x34, 0x2D, 0x26, 0x2B, 0x2B, 0x25, 0x24, 0x23, 0x22, 0x20, 0x17, 0x14, 0x0E, 0x06, 0x00 } },
    { 0xD0, 5, { 0x04, 0x06, 0x6B, 0x0F, 0x00 } },
    { 0xD7, 2, { 0x00, 0x30 } },
    { 0xE6, 1, { 0x10 } },
    { 0xDE, 1, { 0x01 } },         /* page 1 */
    { 0xB7, 5, { 0x03, 0x13, 0xEF, 0x35, 0x35 } },
    { 0xC1, 3, { 0x14, 0x15, 0xC0 } },
    { 0xC2, 2, { 0x06, 0x3A } },
    { 0xC4, 2, { 0x72, 0x12 } },
    { 0xBE, 1, { 0x00 } },
    { 0xDE, 1, { 0x00 } },         /* back to page 0 */
    { LCD_CMD_TEON, 1, { 0x00 } },
    { LCD_CMD_COLMOD, 1, { 0x05 } },   /* RGB565 */
};

static jd9853_t *jd(esp_lcd_panel_t *p)
{
    return (jd9853_t *)p;
}

static esp_err_t jd_madctl(jd9853_t *j)
{
    return esp_lcd_panel_io_tx_param(j->io, LCD_CMD_MADCTL, &j->madctl, 1);
}

static esp_err_t jd_del(esp_lcd_panel_t *p)
{
    free(jd(p));
    return ESP_OK;
}

static esp_err_t jd_reset(esp_lcd_panel_t *p)
{
    (void)p;
    gpio_set_level(LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));   /* the panel and the CST810 on the same line */
    return ESP_OK;
}

static esp_err_t jd_init(esp_lcd_panel_t *p)
{
    jd9853_t *j = jd(p);
    for (size_t i = 0; i < sizeof(s_jd_init) / sizeof(s_jd_init[0]); i++) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(j->io, s_jd_init[i].cmd, s_jd_init[i].data, s_jd_init[i].len),
                            TAG, "jd9853 init 0x%02x", s_jd_init[i].cmd);
    }
    ESP_RETURN_ON_ERROR(jd_madctl(j), TAG, "jd9853 madctl");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(j->io, LCD_CMD_SLPOUT, NULL, 0), TAG, "jd9853 slpout");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

static esp_err_t jd_draw(esp_lcd_panel_t *p, int x0, int y0, int x1, int y1, const void *color)
{
    jd9853_t *j = jd(p);
    x0 += j->x_gap;
    x1 += j->x_gap;
    y0 += j->y_gap;
    y1 += j->y_gap;
    const uint8_t cols[] = { x0 >> 8, x0 & 0xff, (x1 - 1) >> 8, (x1 - 1) & 0xff };
    const uint8_t rows[] = { y0 >> 8, y0 & 0xff, (y1 - 1) >> 8, (y1 - 1) & 0xff };
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(j->io, LCD_CMD_CASET, cols, 4), TAG, "caset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(j->io, LCD_CMD_RASET, rows, 4), TAG, "raset");
    return esp_lcd_panel_io_tx_color(j->io, LCD_CMD_RAMWR, color, (size_t)(x1 - x0) * (y1 - y0) * 2);
}

static esp_err_t jd_invert(esp_lcd_panel_t *p, bool invert)
{
    return esp_lcd_panel_io_tx_param(jd(p)->io, invert ? LCD_CMD_INVON : LCD_CMD_INVOFF, NULL, 0);
}

static esp_err_t jd_mirror(esp_lcd_panel_t *p, bool mx, bool my)
{
    jd9853_t *j = jd(p);
    j->madctl = (j->madctl & ~(JD_MX | JD_MY)) | (mx ? JD_MX : 0) | (my ? JD_MY : 0);
    return jd_madctl(j);
}

static esp_err_t jd_swap_xy(esp_lcd_panel_t *p, bool swap)
{
    jd9853_t *j = jd(p);
    j->madctl = (j->madctl & ~JD_MV) | (swap ? JD_MV : 0);
    return jd_madctl(j);
}

static esp_err_t jd_set_gap(esp_lcd_panel_t *p, int x, int y)
{
    jd(p)->x_gap = x;
    jd(p)->y_gap = y;
    return ESP_OK;
}

static esp_err_t jd_on_off(esp_lcd_panel_t *p, bool on)
{
    return esp_lcd_panel_io_tx_param(jd(p)->io, on ? LCD_CMD_DISPON : LCD_CMD_DISPOFF, NULL, 0);
}

static esp_err_t jd_sleep(esp_lcd_panel_t *p, bool sleep)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(jd(p)->io, sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT, NULL, 0), TAG,
                        "jd9853 sleep");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

static esp_err_t jd9853_new(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t *out)
{
    const gpio_config_t rst = { .pin_bit_mask = 1ULL << LCD_RST, .mode = GPIO_MODE_OUTPUT };
    ESP_RETURN_ON_ERROR(gpio_config(&rst), TAG, "lcd reset pin");
    jd9853_t *j = calloc(1, sizeof(*j));
    ESP_RETURN_ON_FALSE(j, ESP_ERR_NO_MEM, TAG, "jd9853");
    j->io = io;
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
    j->madctl = 0;        /* RGB: with BGR, V2 showed the face's skin blue */
#else
    j->madctl = JD_BGR;   /* the factory test's colour bars are right in BGR on this panel */
#endif
    j->base.del = jd_del;
    j->base.reset = jd_reset;
    j->base.init = jd_init;
    j->base.draw_bitmap = jd_draw;
    j->base.invert_color = jd_invert;
    j->base.mirror = jd_mirror;
    j->base.swap_xy = jd_swap_xy;
    j->base.set_gap = jd_set_gap;
    j->base.disp_on_off = jd_on_off;
    j->base.disp_sleep = jd_sleep;
    *out = &j->base;
    return ESP_OK;
}

/* CST810: finger count, then 12-bit X and Y, already in the landscape frame. */
static void tp_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    static int16_t last_x, last_y;
    uint8_t reg = 0x02, d[5];
    /* It NAKs between scans or while dozing: keep the last state. */
    if (i2c_master_transmit_receive(s_tp, &reg, 1, d, sizeof(d), 20) == ESP_OK) {
        int n = d[0] & 0x0f;
        if (n == 1) {
            int x = (d[1] & 0x0f) << 8 | d[2];
            int y = (d[3] & 0x0f) << 8 | d[4];
            last_x = x < LCD_W ? x : LCD_W - 1;
            last_y = y < LCD_H ? y : LCD_H - 1;
        }
        data->state = n == 1 ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    }
    data->point.x = last_x;
    data->point.y = last_y;
}

/* The accelerometer shares the codecs' bus. Its interrupt pin isn't known, so
 * it's polled; at 10 Hz it draws microamps, so it stays on. */
static esp_err_t accel_init(void)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ACCEL_ADDR,
        .scl_speed_hz = ACCEL_I2C_HZ,
    };
    i2c_master_dev_handle_t dev;
    ESP_RETURN_ON_ERROR(i2c_master_probe(s_i2c, ACCEL_ADDR, 50), TAG, "accelerometer not found");
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c, &cfg, &dev), TAG, "accelerometer");
    static const uint8_t setup[][2] = {
        { 0x23, 0x88 },   /* CTRL4: whole samples only, +-2 g, 12 bits */
        { 0x20, 0x27 },   /* CTRL1: 10 Hz, all axes */
    };
    uint8_t reg = 0x0F, id = 0;   /* WHO_AM_I */
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, &id, 1, 50);
    if (err == ESP_OK && id != 0x11 && id != 0x33) {
        ESP_LOGW(TAG, "accelerometer: unknown chip 0x%02x", id);
        err = ESP_ERR_NOT_SUPPORTED;
    }
    for (size_t i = 0; err == ESP_OK && i < sizeof(setup) / sizeof(setup[0]); i++) {
        err = i2c_master_transmit(dev, setup[i], sizeof(setup[i]), 50);
    }
    if (err != ESP_OK) {
        i2c_master_bus_rm_device(dev);
        return err;
    }
    ESP_LOGI(TAG, "accelerometer: %s (0x%02x)", id == 0x11 ? "SC7A20" : "LIS2DH12", id);
    s_accel = dev;
    return ESP_OK;
}

/*
 * The panel is portrait, with the picture's right edge up; landscape exchanges
 * rows and columns. Reversing the rows (MY) puts the visible window 24 lines
 * into the 320-line GRAM. The panel finishes a queued draw before it takes the
 * new order. Touch reports in the keys-on-top frame, which LVGL's rotation
 * turns to match. An entry is the edge of that frame that's up, and its name
 * says where the keys are then: right edge up, they're on the left.
 * The hints follow the keys round: Vol+ and the middle one.
 * tests/test_muse_gotchi_motion.py checks the table.
 */
typedef struct {
    const char *name;
    bool swap, mx, my;
    int16_t gap_x, gap_y;
    lv_display_rotation_t rotation;
    muse_button_hint_t talk_hint, aux_hint;
} turn_t;

static const turn_t s_turns[] = {
    [GOTCHI_TOP_UP] = { "keys on top", true, false, true, LCD_GAP, 0, LV_DISPLAY_ROTATION_0,
                        { LV_ALIGN_TOP_RIGHT, -16, 4 }, { LV_ALIGN_TOP_MID, 0, 4 } },
    /* The middle key is under the face's chin: no icon there. */
    [GOTCHI_BOTTOM_UP] = { "keys at the bottom", true, true, false, 0, 0, LV_DISPLAY_ROTATION_180,
                           { LV_ALIGN_BOTTOM_LEFT, 16, -8 }, { LV_ALIGN_DEFAULT, 0, 0 } },
    [GOTCHI_RIGHT_UP] = { "keys on the left", false, false, false, 0, 0, LV_DISPLAY_ROTATION_270,
                          { LV_ALIGN_TOP_LEFT, 4, 8 }, { LV_ALIGN_LEFT_MID, 4, 0 } },
    [GOTCHI_LEFT_UP] = { "keys on the right", false, true, true, 0, LCD_GAP, LV_DISPLAY_ROTATION_90,
                         { LV_ALIGN_BOTTOM_RIGHT, -4, -32 }, { LV_ALIGN_RIGHT_MID, -4, 0 } },
};

static void panel_turn(const turn_t *t)
{
    esp_lcd_panel_swap_xy(s_panel, t->swap);
    esp_lcd_panel_mirror(s_panel, t->mx, t->my);
    esp_lcd_panel_set_gap(s_panel, t->gap_x, t->gap_y);
}

static muse_board_t s_board;

/* On LVGL's task, so nothing draws meanwhile. */
static bool auto_turn(void)
{
    static gotchi_turn_t turn;
    static int64_t next_ms;
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (!s_accel || now_ms < next_ms) {
        return false;
    }
    next_ms = now_ms + ACCEL_POLL_MS;
    uint8_t reg = 0x28 | 0x80, d[6];   /* OUT_X_L, counting up */
    if (i2c_master_transmit_receive(s_accel, &reg, 1, d, sizeof(d), ACCEL_TIMEOUT_MS) != ESP_OK) {
        next_ms = now_ms + ACCEL_RETRY_MS;
        return false;
    }
    int mg[3];
    gotchi_motion_decode(d, mg);
    gotchi_edge_t was = turn.up;
    if (gotchi_turn_update(&turn, mg, now_ms) == was) {
        return false;
    }
    const turn_t *t = &s_turns[turn.up];
    ESP_LOGI(TAG, "held with the %s: x %d y %d z %d mg", t->name, mg[0], mg[1], mg[2]);
    panel_turn(t);
    lv_display_set_rotation(s_disp, t->rotation);   /* the size and the touch points */
    s_board.width = t->swap ? LCD_W : LCD_H;
    s_board.height = t->swap ? LCD_H : LCD_W;
    s_board.talk_hint = t->talk_hint;
    s_board.aux_hint = t->aux_hint;
    return true;
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    const ledc_timer_config_t bl_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t bl_ch = {
        .gpio_num = LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    if (ledc_timer_config(&bl_timer) != ESP_OK || ledc_channel_config(&bl_ch) != ESP_OK) {
        return NULL;
    }

    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCLK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_W * DRAW_BUF_LINES * 2,
    };
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        return NULL;
    }
    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = LCD_DC,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io) != ESP_OK || jd9853_new(io, &s_panel) != ESP_OK) {
        return NULL;
    }
    if (esp_lcd_panel_reset(s_panel) != ESP_OK || esp_lcd_panel_init(s_panel) != ESP_OK) {
        return NULL;
    }
    panel_turn(&s_turns[GOTCHI_TOP_UP]);
    esp_lcd_panel_disp_on_off(s_panel, true);

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_core_id = MUSE_UI_CORE;
    adapter_cfg.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter_cfg) != ESP_OK) {
        return NULL;
    }
    const esp_lv_adapter_display_config_t disp_cfg = {
        .panel = s_panel,
        .panel_io = io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_W,
            .ver_res = LCD_H,
            .buffer_height = DRAW_BUF_LINES,
            .use_psram = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    if (!disp) {
        return NULL;
    }
    s_disp = disp;

    /* The touch controller shares the codecs' bus; reading it is one short
     * transfer, so LVGL polls it directly. */
    const i2c_device_config_t tp_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_ADDR,
        .scl_speed_hz = TP_I2C_HZ,
    };
    if (i2c_master_probe(s_i2c, TP_ADDR, 50) == ESP_OK && i2c_master_bus_add_device(s_i2c, &tp_cfg, &s_tp) == ESP_OK) {
        *touch = lv_indev_create();
        lv_indev_set_type(*touch, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(*touch, tp_read);
        lv_indev_set_display(*touch, disp);
    } else {
        ESP_LOGW(TAG, "CST810 touch not found");
    }
    if (accel_init() != ESP_OK) {
        ESP_LOGW(TAG, "no accelerometer: the picture won't turn");
    }
    if (esp_lv_adapter_start() != ESP_OK) {
        return NULL;
    }
    return disp;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

static void set_brightness(int pct)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, pct * 1023 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* SLPIN/SLPOUT only: a reset would also restart the touch controller. */
static void panel_sleep(bool sleep)
{
    esp_lcd_panel_disp_sleep(s_panel, sleep);
}

/*
 * One duplex I2S bus with the ESP32 as master: the ES8311 plays (its ADC isn't
 * wired) and the ES7210 records MIC1 and MIC2 on the left and right slots.
 * MIC3, the speaker loopback for echo cancellation, is left off.
 */
static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;   /* idle TX sends zeros, so the amp doesn't buzz */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t dac_i2c = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    audio_codec_i2c_cfg_t adc_i2c = { .port = I2C_NUM_0, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    const audio_codec_ctrl_if_t *dac_ctrl = audio_codec_new_i2c_ctrl(&dac_i2c);
    const audio_codec_ctrl_if_t *adc_ctrl = audio_codec_new_i2c_ctrl(&adc_i2c);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && dac_ctrl && adc_ctrl && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t dac_cfg = {
        .ctrl_if = dac_ctrl,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PA_EN,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *dac = es8311_codec_new(&dac_cfg);
    ESP_RETURN_ON_FALSE(dac, ESP_FAIL, TAG, "ES8311 not responding");
    es7210_codec_cfg_t adc_cfg = {
        .ctrl_if = adc_ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
    };
    const audio_codec_if_t *adc = es7210_codec_new(&adc_cfg);
    ESP_RETURN_ON_FALSE(adc, ESP_FAIL, TAG, "ES7210 not responding");

    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = dac, .data_if = data_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = adc, .data_if = data_if };
    *spk = esp_codec_dev_new(&out_cfg);
    *mic = esp_codec_dev_new(&in_cfg);
    return *spk && *mic ? ESP_OK : ESP_FAIL;
}

static void set_mic_gain(esp_codec_dev_handle_t mic, int db)
{
    /* ES7210 PGA steps are 3 dB; snap so the UI shows what's applied. */
    db = (db / 3) * 3;
    /* esp_codec_dev rounds 33 dB down to 30; the next real step up is 34.5. */
    esp_codec_dev_set_in_gain(mic, db == 33 ? 34.5f : (float)db);
}

static unsigned poll_buttons(void)
{
    /* Vol+ and Vol- set the volume; holding the screen talks (muse_ui). */
    unsigned ev = 0;
    if (muse_gpio_button_poll(&s_vol_up) & MUSE_BTN_TALK_PRESS) {
        ev |= MUSE_BTN_VOL_UP;
    }
    if (muse_gpio_button_poll(&s_vol_down) & MUSE_BTN_TALK_PRESS) {
        ev |= MUSE_BTN_VOL_DOWN;
    }
    return ev | muse_gpio_button_poll(&s_aux) << 2;
}

static void wait_buttons(int timeout_ms)
{
    muse_gpio_buttons_wait((muse_gpio_button_t *const[]){ &s_vol_up, &s_vol_down, &s_aux }, 3, timeout_ms);
}

static esp_err_t power_off(void)
{
    set_brightness(0);
    esp_lcd_panel_disp_on_off(s_panel, false);
    while (gpio_get_level(AUX_GPIO) == 1) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
    /* The vendor firmware has no power latch here, so switch the peripherals
     * off and sleep; the middle key wakes it. */
    ESP_RETURN_ON_ERROR(power_switch(PERIPH_EN, 0), TAG, "peripheral power off");
#else
    /* Releasing the latch cuts the battery once the key is up; it has to stay
     * high for about 2.8 s. On USB the rail stays up, so deep sleep follows,
     * and the middle key wakes it. */
    rtc_gpio_hold_dis(POWER_OFF);
    rtc_gpio_set_level(POWER_OFF, 1);
    vTaskDelay(pdMS_TO_TICKS(3000));
    rtc_gpio_set_level(POWER_OFF, 0);
    rtc_gpio_hold_en(POWER_OFF);
#endif
    esp_sleep_enable_ext0_wakeup(AUX_GPIO, 1);
    esp_deep_sleep_start();
    return ESP_FAIL;
}

static muse_board_t s_board = {   /* auto_turn keeps the size and hints current */
    .name = "CGotchi",
    .width = LCD_W,
    .height = LCD_H,
    .round = false,
    .touch = true,
    .diagonal_in = 2.01f,
    .talk_button = "vol+",      /* confirms pairing; talking is touch and hold */
    .aux_button = "middle",
    /* Held landscape, the three keys sit along the top edge: Vol-, middle, Vol+. */
    .talk_hint = { LV_ALIGN_TOP_RIGHT, -16, 4 },
    .aux_hint = { LV_ALIGN_TOP_MID, 0, 4 },
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock,
    .set_brightness = set_brightness,
    .panel_sleep = panel_sleep,
    .auto_turn = auto_turn,
    .audio_init = audio_init,
    .mic_slot = -1,             /* mix the two mics */
    .set_mic_gain = set_mic_gain,
    .poll_buttons = poll_buttons,
    .wait_buttons = wait_buttons,
#if CONFIG_MUSE_CHEEKO_GOTCHI_V2
    .read_power = read_power,
#else
    .read_power = NULL,         /* no fuel gauge or battery ADC known yet */
#endif
    .power_off = power_off,
};

/* Home Link's app_main starts Muse with this board (main/main.c). */
const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
