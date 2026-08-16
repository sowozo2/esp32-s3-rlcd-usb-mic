#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "usb_device_uac.h"
#include "es7210.h"
#include "tusb.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "soc/rtc_cntl_reg.h"
#include "driver/gpio.h"
#include "st7305.h"
#include "ui.h"
#include <stdlib.h>

/* =========================================================================
 *  Waveshare ESP32-S3-RLCD-4.2  ->  USB microphone for the Mac
 *
 *  Audio path:  ES7210 (dual-mic ADC, I2S MASTER)
 *                 -> ESP32 I2S (SLAVE, RX)
 *                 -> ring buffer
 *                 -> USB UAC (TinyUSB)  -> Mac sees a standard mic
 *
 *  A USB CDC (virtual serial) interface is exposed ALONGSIDE the UAC so the
 *  firmware can be logged and controlled remotely (no physical button needed
 *  for reboot / re-enum / diagnostics).
 * ========================================================================= */

/* ---- tunables ---- */
#define SAMPLE_RATE    48000
#define BITS           16
#define CHANNELS       2
#define MIC_GAIN_DB    37.5f

/* ---- pins ---- */
#define I2S_BCLK_GPIO  GPIO_NUM_9
#define I2S_WS_GPIO    GPIO_NUM_45
#define I2S_DIN_GPIO   GPIO_NUM_10
#define I2S_MCLK_GPIO  GPIO_NUM_16

#define I2C_SDA_GPIO   GPIO_NUM_13
#define I2C_SCL_GPIO   GPIO_NUM_14

static const char *TAG = "uac_mic";

static i2s_chan_handle_t  rx_chan = NULL;
static RingbufHandle_t    audio_rb = NULL;
static uint8_t           *last_frame = NULL;
static size_t             last_frame_len = 0;

/* ---- diagnostics (exposed over CDC) ---- */
static volatile uint64_t g_i2s_bytes_total = 0;
static volatile int32_t  g_peak = 0;
static volatile bool     g_tone = false;
static i2c_master_dev_handle_t g_es7210_dev = NULL;

/* UAC component diagnostics (defined in usb_device_uac.c) */
extern volatile uint32_t g_uac_setitf_count;
extern volatile uint8_t  g_uac_last_itf;
extern volatile uint8_t  g_uac_last_alt;
extern volatile uint32_t g_uac_mictask_loops;
/* input_cb path counters (defined here) */
static volatile uint32_t g_inputcb_calls = 0;
static volatile uint32_t g_inputcb_ring_bytes = 0;
static volatile uint32_t g_inputcb_ring_null = 0;

/* mic on/off (physical KEY button). OFF => USB sends silence + UI shows OFF. */
static volatile bool     g_mic_on = true;
#define BUTTON_GPIO        GPIO_NUM_18

/* last raw I2S block (for the `dump` command, read without touching the DMA) */
static uint8_t  g_last_i2s[256];
static size_t   g_last_i2s_len = 0;

/* ---- OTA over CDC (no physical button needed to reflash) ---- */
static bool           g_ota_active = false;
static esp_ota_handle_t g_ota_handle = 0;
static size_t         g_ota_remaining = 0;
static uint8_t        g_ota_tmp[512];

/* -------------------------------------------------------------------------
 * ES7210 over I2C
 * ------------------------------------------------------------------------- */
static esp_err_t init_es7210(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "i2c bus");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ES7210_I2C_ADDR,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t dev;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_cfg, &dev), TAG, "i2c dev");
    g_es7210_dev = dev;   /* keep handle for diagnostics */

    return es7210_init(dev, SAMPLE_RATE, BITS, MIC_GAIN_DB);
}

static esp_err_t es7210_read_reg(uint8_t reg, uint8_t *v)
{
    if (!g_es7210_dev) return ESP_FAIL;
    return i2c_master_transmit_receive(g_es7210_dev, &reg, 1, v, 1, 100);
}

/* -------------------------------------------------------------------------
 * I2S master receiver (ESP32 generates BCLK/WS/MCLK; ES7210 is the slave ADC)
 * ------------------------------------------------------------------------- */
static esp_err_t init_i2s(void)
{
    /* ESP32 must be the I2S MASTER here: ES7210's default (and the config our
     * init writes, matching ESPHome) leaves the codec in SLAVE mode. With both
     * sides as slave nobody generates BCLK/WS -> i2s_channel_read returns 0
     * bytes forever (the "i2s_rate=0" deadlock we observed on real hardware). */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, NULL, &rx_chan), TAG, "i2s new channel");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK_GPIO,
            .bclk = I2S_BCLK_GPIO,
            .ws   = I2S_WS_GPIO,
            .dout = I2S_GPIO_UNUSED,
            .din  = I2S_DIN_GPIO,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    return i2s_channel_init_std_mode(rx_chan, &std_cfg);
}

/* -------------------------------------------------------------------------
 * Capture task: I2S DMA -> ring buffer
 * ------------------------------------------------------------------------- */
static void i2s_capture_task(void *arg)
{
    (void)arg;
    uint8_t *buf = malloc(1024);
    if (!buf) { ESP_LOGE(TAG, "capture malloc failed"); vTaskDelete(NULL); }
    while (1) {
        size_t rd = 0;
        esp_err_t r = i2s_channel_read(rx_chan, buf, 1024, &rd, pdMS_TO_TICKS(200));
        if (r == ESP_OK && rd > 0) {
            int32_t lpk = 0, rpk = 0;
            /* stereo interleaved 16-bit: L,R,L,R,... */
            for (size_t i = 0; i + 3 < rd; i += 4) {
                int16_t L = (int16_t)((buf[i])   | (buf[i+1] << 8));
                int16_t R = (int16_t)((buf[i+2]) | (buf[i+3] << 8));
                int32_t al = L < 0 ? -L : L;
                int32_t ar = R < 0 ? -R : R;
                if (al > g_peak) g_peak = al;     /* overall peak for `stat` */
                if (al > lpk) lpk = al;
                if (ar > rpk) rpk = ar;
            }
            ui_push_lr((int)lpk, (int)rpk);      /* feed volume + direction grid */
            g_i2s_bytes_total += rd;
            size_t cp = rd < sizeof(g_last_i2s) ? rd : sizeof(g_last_i2s);
            memcpy((void *)g_last_i2s, buf, cp);
            g_last_i2s_len = cp;
            /* ring-full policy: DROP instead of blocking forever. Blocking here
             * deadlocked capture (i2s_bytes frozen at ring_size+1 block) whenever
             * the Mac wasn't draining, which also killed the on-screen waveform. */
            xRingbufferSend(audio_rb, buf, rd, 0);
        }
    }
}

/* -------------------------------------------------------------------------
 * UAC microphone input callback
 * ------------------------------------------------------------------------- */
static esp_err_t uac_input_cb(uint8_t *buf, size_t len, size_t *bytes_read, void *cb_ctx)
{
    (void)cb_ctx;

    /* mic switched OFF via the KEY button: send pure silence to the Mac */
    if (!g_mic_on) {
        memset(buf, 0, len);
        *bytes_read = len;
        return ESP_OK;
    }

    /* test-tone mode: prove the USB path end-to-end without ES7210 */
    if (g_tone) {
        static float phase = 0.0f;
        int16_t *s = (int16_t *)buf;
        int n = (int)(len / 2);
        for (int i = 0; i < n; i++) {
            s[i] = (int16_t)(sinf(phase) * 9000.0f);
            phase += 2.0f * 3.14159265f * 1000.0f / (float)SAMPLE_RATE;
            if (phase > 2.0f * 3.14159265f) phase -= 2.0f * 3.14159265f;
        }
        *bytes_read = len;
        return ESP_OK;
    }

    /* signature: xRingbufferReceiveUpTo(rb, &size, ticks_to_wait, max_size).
     * BUGFIX: args were swapped (len passed as timeout, 0 as max_size) so the
     * call ALWAYS returned NULL -> ring never drained -> Mac heard pure silence
     * (counter evidence: ringNull == inputcb_calls, ringB == 0). */
    size_t got = 0;
    uint8_t *data = xRingbufferReceiveUpTo(audio_rb, &got, 0, len);
    g_inputcb_calls++;
    if (data != NULL) {
        g_inputcb_ring_bytes += got;
        memcpy(buf, data, got);
        vRingbufferReturnItem(audio_rb, data);
        if (got > 0) { memcpy(last_frame, buf, got); last_frame_len = got; }
        *bytes_read = got;
    } else {
        g_inputcb_ring_null++;
        *bytes_read = 0;
    }

    /* pad with last frame (or silence) to always return full `len` */
    if (*bytes_read < len) {
        size_t fill = *bytes_read;
        if (last_frame_len > 0) {
            while (fill + last_frame_len <= len) {
                memcpy(buf + fill, last_frame, last_frame_len);
                fill += last_frame_len;
            }
            if (fill < len) { memcpy(buf + fill, last_frame, len - fill); fill = len; }
        } else {
            memset(buf + fill, 0, len - fill);
            fill = len;
        }
        *bytes_read = len;
    }
    return ESP_OK;
}

/* -------------------------------------------------------------------------
 * CDC (virtual serial) command channel
 * ------------------------------------------------------------------------- */
static void cdc_send(const char *s)
{
    if (tud_cdc_n_connected(0)) {
        tud_cdc_n_write(0, s, (uint32_t)strlen(s));
        tud_cdc_n_write_flush(0);
    }
}

static void ota_begin(uint32_t size)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) { cdc_send("OTA_ERR: no update partition\r\n"); return; }
    esp_err_t r = esp_ota_begin(part, size, &g_ota_handle);
    if (r != ESP_OK) {
        char m[48];
        snprintf(m, sizeof(m), "OTA_ERR begin %d\r\n", r);
        cdc_send(m);
        return;
    }
    g_ota_remaining = size;
    g_ota_active = true;
    cdc_send("OTA_READY\r\n");
}

static void ota_feed(const uint8_t *data, size_t len)
{
    size_t to_write = (len > g_ota_remaining) ? g_ota_remaining : len;
    if (to_write > 0) {
        esp_err_t r = esp_ota_write(g_ota_handle, data, to_write);
        if (r != ESP_OK) { cdc_send("OTA_ERR write\r\n"); g_ota_active = false; return; }
        g_ota_remaining -= to_write;
    }
    if (g_ota_remaining == 0) {
        esp_err_t r = esp_ota_end(g_ota_handle);
        if (r != ESP_OK) { cdc_send("OTA_ERR end\r\n"); g_ota_active = false; return; }
        const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
        esp_ota_set_boot_partition(part);
        cdc_send("OTA_DONE rebooting\r\n");
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    }
}

static void handle_cmd(const char *cmd)
{
    if (strncmp(cmd, "ota ", 4) == 0) {
        uint32_t sz = (uint32_t)atoi(cmd + 4);
        char m[32];
        snprintf(m, sizeof(m), "CDC: ota size=%lu\r\n", (unsigned long)sz);
        cdc_send(m);
        ota_begin(sz);
        return;
    }
    if (strcmp(cmd, "reboot") == 0) {
        cdc_send("CDC: disconnecting USB for clean re-enum (no button)\r\n");
        tud_disconnect();
        vTaskDelay(pdMS_TO_TICKS(600));
        tud_connect();
        cdc_send("CDC: reconnected\r\n");
    } else if (strcmp(cmd, "tone") == 0) {
        g_tone = !g_tone;
        char msg[48];
        snprintf(msg, sizeof(msg), "CDC: test-tone %s\r\n", g_tone ? "ON" : "OFF");
        cdc_send(msg);
    } else if (strcmp(cmd, "ver") == 0) {
        char m[64];
        snprintf(m, sizeof(m), "CDC: ver built %s %s\r\n", __DATE__, __TIME__);
        cdc_send(m);
    } else if (strcmp(cmd, "stat") == 0) {
        char msg[224];
        snprintf(msg, sizeof(msg),
                 "CDC: i2s_bytes=%llu peak=%ld tone=%d mic_on=%d | setitf=%lu last=%d/%d mictask=%lu | cb=%lu ringB=%lu ringNull=%lu\r\n",
                 (unsigned long long)g_i2s_bytes_total, (long)g_peak, g_tone, g_mic_on,
                 (unsigned long)g_uac_setitf_count, (int)g_uac_last_itf, (int)g_uac_last_alt,
                 (unsigned long)g_uac_mictask_loops,
                 (unsigned long)g_inputcb_calls, (unsigned long)g_inputcb_ring_bytes,
                 (unsigned long)g_inputcb_ring_null);
        cdc_send(msg);
    } else if (strcmp(cmd, "esr") == 0) {
        uint8_t regs[] = {0x00,0x01,0x02,0x11,0x41,0x4B,0x4C};
        char msg[160];
        int off = 0;
        off += snprintf(msg+off, sizeof(msg)-off, "CDC: ES7210 regs: ");
        for (size_t i = 0; i < sizeof(regs); i++) {
            uint8_t v = 0;
            if (es7210_read_reg(regs[i], &v) == ESP_OK)
                off += snprintf(msg+off, sizeof(msg)-off, "0x%02x=%02x ", regs[i], v);
            else
                off += snprintf(msg+off, sizeof(msg)-off, "0x%02x=ERR ", regs[i]);
        }
        off += snprintf(msg+off, sizeof(msg)-off, "\r\n");
        cdc_send(msg);
    } else if (strcmp(cmd, "dump") == 0) {
        char msg[320];
        int off = 0;
        off += snprintf(msg+off, sizeof(msg)-off, "CDC: raw I2S %u bytes: ", (unsigned)g_last_i2s_len);
        for (size_t i = 0; i + 1 < g_last_i2s_len && i < 64; i += 2) {
            int16_t s = (int16_t)(g_last_i2s[i] | (g_last_i2s[i+1] << 8));
            off += snprintf(msg+off, sizeof(msg)-off, "%d ", s);
        }
        off += snprintf(msg+off, sizeof(msg)-off, "\r\n");
        cdc_send(msg);
    } else if (strcmp(cmd, "download") == 0) {
        cdc_send("CDC: forcing ROM download mode (no button needed)\r\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        REG_SET_BIT(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
        esp_restart();
    } else if (strncmp(cmd, "gain ", 5) == 0) {
        int g = atoi(cmd + 5);
        if (g < 0) g = 0;
        if (g > 14) g = 14;
        if (g_es7210_dev) es7210_set_gain(g_es7210_dev, (uint8_t)g);
        char msg[48];
        snprintf(msg, sizeof(msg), "CDC: gain=%d (%.1fdB)\r\n", g, g * 3.0f > 33.0f ? 33.0f + (g - 11) * 1.5f : g * 3.0f);
        cdc_send(msg);
    } else if (strcmp(cmd, "mic") == 0) {
        g_mic_on = !g_mic_on;
        ui_set_mic_on(g_mic_on);
        cdc_send(g_mic_on ? "CDC: mic ON\r\n" : "CDC: mic OFF\r\n");
    } else {
        cdc_send("CDC: cmds: reboot | ver | tone | stat | esr | dump | download | mic | gain <0-14> | ota <size>\r\n");
    }
}

void tud_cdc_rx_cb(uint8_t itf)
{
    (void)itf;
    if (g_ota_active) {
        while (tud_cdc_n_available(0) > 0) {
            uint32_t n = tud_cdc_n_read(0, g_ota_tmp, sizeof(g_ota_tmp));
            if (n == 0) break;
            ota_feed(g_ota_tmp, n);
            if (!g_ota_active) break;   /* OTA finished/errored */
        }
        return;
    }
    static char line[128];
    static int len = 0;
    while (tud_cdc_n_available(0) > 0) {
        char c = (char)tud_cdc_n_read_char(0);
        if (c == '\n' || c == '\r') {
            if (len > 0) { line[len] = '\0'; handle_cmd(line); len = 0; }
        } else if (len < (int)sizeof(line) - 1) {
            line[len++] = c;
        }
    }
}

/* -------------------------------------------------------------------------
 * Diagnostics task (logs over CDC periodically)
 * ------------------------------------------------------------------------- */
static void diag_task(void *arg)
{
    (void)arg;
    uint64_t prev = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(3000));
        uint64_t cur = g_i2s_bytes_total;
        uint64_t rate = (cur - prev) / 3;   /* bytes/sec */
        int32_t pk = g_peak;
        g_peak = 0;
        prev = cur;
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "[diag] i2s_rate=%llu B/s peak=%ld tone=%d\r\n",
                 (unsigned long long)rate, (long)pk, g_tone);
        cdc_send(msg);
    }
}

/* One-shot boot self-test: capture ~1s of I2S and report peak over CDC.
 * Lets us confirm the mic produces real audio without sending any command. */
static void audio_selftest(void)
{
    ESP_LOGI(TAG, "SELFTEST: capturing 1s of I2S...");
    uint8_t *buf = malloc(1024);
    if (!buf) { cdc_send("SELFTEST: no mem\r\n"); return; }
    int32_t pk = 0;
    uint64_t total = 0;
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < 1000000) {
        size_t rd = 0;
        if (i2s_channel_read(rx_chan, buf, 1024, &rd, pdMS_TO_TICKS(100)) == ESP_OK && rd > 0) {
            for (size_t i = 0; i + 1 < rd; i += 2) {
                int16_t s = (int16_t)(buf[i] | (buf[i+1] << 8));
                int32_t a = s < 0 ? -s : s;
                if (a > pk) pk = a;
            }
            total += rd;
            size_t cp = rd < sizeof(g_last_i2s) ? rd : sizeof(g_last_i2s);
            memcpy((void *)g_last_i2s, buf, cp);
            g_last_i2s_len = cp;
        }
    }
    free(buf);
    char m[128];
    snprintf(m, sizeof(m), "SELFTEST peak=%ld bytes=%llu %s\r\n",
             (long)pk, (unsigned long long)total, pk > 0 ? "MIC_OK" : "MIC_SILENT");
    ESP_LOGI(TAG, "%s", m);
    cdc_send(m);
}

/* -------------------------------------------------------------------------
 * Display task: ST7305 UI + KEY button (mic on/off).
 * Runs independently of the audio path; if the panel fails to init, the UI
 * is simply disabled and audio keeps working.
 * ------------------------------------------------------------------------- */
static void display_task(void *arg)
{
    (void)arg;
    if (st7305_init() != ESP_OK) {
        ESP_LOGE(TAG, "ST7305 init failed; screen UI disabled (audio unaffected)");
        vTaskDelete(NULL);
        return;
    }
    ui_init();
    ui_set_mic_on(g_mic_on);

    /* KEY button (GPIO18), active low, with pull-up */
    gpio_config_t bg = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = (1ULL << BUTTON_GPIO),
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    gpio_config(&bg);

    bool prev_released = true;
    int  low_count = 0;
    for (;;) {
        /* poll button + debounce (press = toggle mic) */
        if (gpio_get_level(BUTTON_GPIO) == 0) {
            if (++low_count >= 2 && prev_released) {
                g_mic_on = !g_mic_on;
                ui_set_mic_on(g_mic_on);
                prev_released = false;
            }
        } else {
            low_count = 0;
            prev_released = true;
        }

        if (ui_render_frame()) {
            st7305_flush();
        }
        vTaskDelay(pdMS_TO_TICKS(120));   /* ~8 fps while active, near-idle when off */
    }
}

void app_main(void)
{
    /* hygiene: if a previous `download` command set the force-download RTC bit
     * but we still booted into the app (observed on real hardware), clear it
     * so later soft resets don't behave unpredictably. */
    REG_CLR_BIT(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);

    ESP_LOGI(TAG, "ESP32-S3 RLCD4.2 USB microphone + CDC starting");

    last_frame = malloc(2048);
    audio_rb = xRingbufferCreate(16384, RINGBUF_TYPE_BYTEBUF);
    if (!audio_rb) { ESP_LOGE(TAG, "ring buffer create failed"); return; }

    /* Order matters: start I2S (which outputs MCLK to ES7210) BEFORE
     * configuring ES7210, so the codec has its master clock present. */
    ESP_ERROR_CHECK(init_i2s());
    ESP_ERROR_CHECK(i2s_channel_enable(rx_chan));
    vTaskDelay(pdMS_TO_TICKS(50));   /* let MCLK / ES7210 PLL settle */
    ESP_ERROR_CHECK(init_es7210());

    audio_selftest();

    xTaskCreate(i2s_capture_task, "i2s_cap", 4096, NULL, 8, NULL);
    xTaskCreate(diag_task, "diag", 3072, NULL, 5, NULL);
    xTaskCreate(display_task, "disp", 8192, NULL, 3, NULL);   /* low prio: audio preempts */

    uac_device_config_t uac_cfg = {
        .skip_tinyusb_init = false,
        .output_cb    = NULL,
        .input_cb     = uac_input_cb,
        .set_mute_cb  = NULL,
        .set_volume_cb = NULL,
        .cb_ctx       = NULL,
    };
    esp_err_t r = uac_device_init(&uac_cfg);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "uac_device_init failed (0x%x)", r);
        return;
    }
    ESP_LOGI(TAG, "UAC ready. macOS should list this as a USB microphone.");
    cdc_send("CDC: ready. send 'reboot'/'tone'/'stat'/'esr'\r\n");
}
