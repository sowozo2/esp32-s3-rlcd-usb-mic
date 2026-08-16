#include "st7305.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"

#define PIN_MOSI  GPIO_NUM_12
#define PIN_SCK   GPIO_NUM_11
#define PIN_DC    GPIO_NUM_5
#define PIN_CS    GPIO_NUM_40
#define PIN_RST   GPIO_NUM_41

static const char *TAG = "st7305";

static esp_lcd_panel_io_handle_t s_io = NULL;
static uint8_t s_fb[ST7305_FB_SIZE];   /* internal SRAM, 15000 bytes */

static void rst_level(int level)
{
    gpio_set_level(PIN_RST, level ? 1 : 0);
}

static esp_err_t send_cmd(uint8_t reg)
{
    return esp_lcd_panel_io_tx_param(s_io, reg, NULL, 0);
}

static esp_err_t send_data(uint8_t data)
{
    return esp_lcd_panel_io_tx_param(s_io, -1, &data, 1);
}

/* Convenience: send a command with N data bytes. Logs but never aborts. */
static void cmd1(uint8_t reg) { if (send_cmd(reg) != ESP_OK) ESP_LOGW(TAG, "cmd 0x%02x failed", reg); }
static void dat1(uint8_t d)   { if (send_data(d)  != ESP_OK) ESP_LOGW(TAG, "dat 0x%02x failed", d); }

static void panel_reset(void)
{
    rst_level(1); vTaskDelay(pdMS_TO_TICKS(50));
    rst_level(0); vTaskDelay(pdMS_TO_TICKS(20));
    rst_level(1); vTaskDelay(pdMS_TO_TICKS(50));
}

esp_err_t st7305_init(void)
{
    /* SPI bus */
    spi_bus_config_t buscfg = {
        .miso_io_num = -1,
        .mosi_io_num = PIN_MOSI,
        .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ST7305_WIDTH * ST7305_HEIGHT,
    };
    esp_err_t ret = spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret)); return ret; }

    /* Panel IO over SPI */
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_DC,
        .cs_gpio_num = PIN_CS,
        .pclk_hz = 10 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &io_config, &s_io);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "new_panel_io_spi failed: %s", esp_err_to_name(ret)); return ret; }

    /* RST pin */
    gpio_config_t g = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << PIN_RST),
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&g);
    rst_level(1);

    /* ---- ST7305 init sequence (verbatim from Waveshare RLCD_Init) ---- */
    panel_reset();

    cmd1(0xD6); dat1(0x17); dat1(0x02);            // NVM Load Control
    cmd1(0xD1); dat1(0x01);                        // Booster Enable
    cmd1(0xC0); dat1(0x11); dat1(0x04);            // Gate Voltage Control
    cmd1(0xC1); dat1(0x69); dat1(0x69); dat1(0x69); dat1(0x69);   // VSHP
    cmd1(0xC2); dat1(0x19); dat1(0x19); dat1(0x19); dat1(0x19);
    cmd1(0xC4); dat1(0x4B); dat1(0x4B); dat1(0x4B); dat1(0x4B);
    cmd1(0xC5); dat1(0x19); dat1(0x19); dat1(0x19); dat1(0x19);
    cmd1(0xD8); dat1(0x80); dat1(0xE9);
    cmd1(0xB2); dat1(0x02);
    cmd1(0xB3); dat1(0xE5); dat1(0xF6); dat1(0x05); dat1(0x46);
    dat1(0x77); dat1(0x77); dat1(0x77); dat1(0x77); dat1(0x76); dat1(0x45);
    cmd1(0xB4); dat1(0x05); dat1(0x46); dat1(0x77); dat1(0x77);
    dat1(0x77); dat1(0x77); dat1(0x76); dat1(0x45);
    cmd1(0x62); dat1(0x32); dat1(0x03); dat1(0x1F);
    cmd1(0xB7); dat1(0x13);
    cmd1(0xB0); dat1(0x64);
    cmd1(0x11);                                     // Sleep out
    vTaskDelay(pdMS_TO_TICKS(200));
    cmd1(0xC9); dat1(0x00);
    cmd1(0x36); dat1(0x48);                         // MADCTL
    cmd1(0x3A); dat1(0x11);
    cmd1(0xB9); dat1(0x20);
    cmd1(0xB8); dat1(0x29);
    cmd1(0x21);                                     // Display inversion on
    cmd1(0x2A); dat1(0x12); dat1(0x2A);             // Column addr
    cmd1(0x2B); dat1(0x00); dat1(0xC7);             // Page addr
    cmd1(0x35); dat1(0x00);
    cmd1(0xD0); dat1(0xFF);
    cmd1(0x38);                                     // Idle mode off
    cmd1(0x29);                                     // Display on

    st7305_clear(1);                                // white
    ESP_LOGI(TAG, "ST7305 init done (400x300, SPI3)");
    return ESP_OK;
}

void st7305_clear(uint8_t color)
{
    memset(s_fb, color ? 0xFF : 0x00, ST7305_FB_SIZE);
}

void st7305_set_pixel(int x, int y, uint8_t color)
{
    if (x < 0 || x >= ST7305_WIDTH || y < 0 || y >= ST7305_HEIGHT) return;
    int inv_y   = (ST7305_HEIGHT - 1) - y;
    int byte_x  = x >> 1;
    int block_y = inv_y >> 2;
    int index   = byte_x * (ST7305_HEIGHT / 4) + block_y;
    int local_x = x & 1;
    int local_y = inv_y & 3;
    int bit     = 7 - (local_y * 2 + local_x);
    if (color) s_fb[index] |=  (uint8_t)(1 << bit);
    else       s_fb[index] &= (uint8_t)~(1 << bit);
}

uint8_t *st7305_fb(void)
{
    return s_fb;
}

esp_err_t st7305_flush(void)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    cmd1(0x2A); dat1(0x12); dat1(0x2A);             // Column address set
    cmd1(0x2B); dat1(0x00); dat1(0xC7);             // Page address set
    if (send_cmd(0x2C) != ESP_OK) return ESP_FAIL;  // Memory write
    return esp_lcd_panel_io_tx_color(s_io, -1, s_fb, ST7305_FB_SIZE);
}
