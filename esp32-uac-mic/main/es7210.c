#include "es7210.h"
#include "esp_log.h"
#include <stdint.h>

static const char *TAG = "es7210";

/* Coefficients: only the two rates we support are kept here.
 * mclk = sample_rate * 256 (ES7210 MCLK_DIV_FRE). */
static const es7210_coeff_t COEFFS[] = {
    {  4096000, 16000, 0x01, 0x01, 0x01, 0x20, 0x01, 0x00 },
    { 12288000, 48000, 0x01, 0x01, 0x01, 0x20, 0x01, 0x00 },
};

static esp_err_t wr(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    esp_err_t r = i2c_master_transmit(dev, buf, 2, 100);
    if (r != ESP_OK)
        ESP_LOGE(TAG, "I2C WRITE FAILED reg=0x%02x val=0x%02x (%s)", reg, val, esp_err_to_name(r));
    return r;
}

static esp_err_t rd(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, 100);
}

static esp_err_t upd(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t mask, uint8_t data)
{
    uint8_t v;
    esp_err_t r = rd(dev, reg, &v);
    if (r != ESP_OK) return r;
    v = (v & (uint8_t)~mask) | (mask & data);
    return wr(dev, reg, v);
}

/* runtime gain change (gr: 0-14 -> 0..37.5dB in ~3dB steps), no re-init needed */
void es7210_set_gain(i2c_master_dev_handle_t dev, uint8_t gr)
{
    if (gr > 14) gr = 14;
    for (int i = 0; i < 4; i++) {
        upd(dev, (uint8_t)(ES7210_MIC1_GAIN_REG43 + i), 0x10, 0x10);
        upd(dev, (uint8_t)(ES7210_MIC1_GAIN_REG43 + i), 0x0f, gr);
    }
}

esp_err_t es7210_init(i2c_master_dev_handle_t dev,
                      uint32_t sample_rate,
                      uint8_t bits,
                      float mic_gain_db)
{
    ESP_LOGI(TAG, "init: sample_rate=%" PRIu32 ", bits=%u, gain=%.1f", sample_rate, bits, mic_gain_db);

    /* software reset */
    wr(dev, ES7210_RESET_REG00, 0xff);
    wr(dev, ES7210_RESET_REG00, 0x32);
    wr(dev, ES7210_CLOCK_OFF_REG01, 0x3f);

    /* power-up timing */
    wr(dev, ES7210_TIME_CONTROL0_REG09, 0x30);
    wr(dev, ES7210_TIME_CONTROL1_REG0A, 0x30);

    /* HPF for all ADC channels */
    wr(dev, ES7210_ADC12_HPF2_REG23, 0x2a);
    wr(dev, ES7210_ADC12_HPF1_REG22, 0x0a);
    wr(dev, ES7210_ADC34_HPF2_REG20, 0x0a);
    wr(dev, ES7210_ADC34_HPF1_REG21, 0x2a);

    /* secondary I2S mode (clear bit0) */
    upd(dev, ES7210_MODE_CONFIG_REG08, 0x01, 0x00);

    /* analog power + mic bias */
    wr(dev, ES7210_ANALOG_REG40, 0xC3);
    wr(dev, ES7210_MIC12_BIAS_REG41, 0x70);
    wr(dev, ES7210_MIC34_BIAS_REG42, 0x70);

    /* ---- I2S format (bit depth) ---- */
    uint8_t fmt;
    switch (bits) {
        case 16: fmt = 0x60; break;
        case 18: fmt = 0x40; break;
        case 20: fmt = 0x20; break;
        case 24: fmt = 0x00; break;
        case 32: fmt = 0x80; break;
        default:  fmt = 0x60; break;
    }
    wr(dev, ES7210_SDP_INTERFACE1_REG11, fmt);
    /* Not TDM: mics 1&2 on SDOUT1, mics 3&4 on SDOUT2 */
    wr(dev, ES7210_SDP_INTERFACE2_REG12, 0x00);

    /* ---- sample rate ---- */
    uint32_t mclk = sample_rate * 256;
    int coeff = -1;
    for (int i = 0; i < (int)(sizeof(COEFFS) / sizeof(COEFFS[0])); i++) {
        if (COEFFS[i].lrclk == sample_rate && COEFFS[i].mclk == mclk) { coeff = i; break; }
    }
    if (coeff < 0) {
        ESP_LOGE(TAG, "unsupported sample rate %" PRIu32, sample_rate);
        return ESP_FAIL;
    }
    uint8_t v;
    rd(dev, ES7210_MAINCLK_REG02, &v);
    v = (uint8_t)(COEFFS[coeff].adc_div | (COEFFS[coeff].doubler << 6) | (COEFFS[coeff].dll << 7));
    wr(dev, ES7210_MAINCLK_REG02, v);
    wr(dev, ES7210_OSR_REG07, COEFFS[coeff].osr);
    wr(dev, ES7210_LRCK_DIVH_REG04, COEFFS[coeff].lrck_h);
    wr(dev, ES7210_LRCK_DIVL_REG05, COEFFS[coeff].lrck_l);

    /* ---- microphone gain ---- */
    float g = mic_gain_db + 0.5f;
    uint8_t gr;
    if (g <= 33.0f)      gr = (uint8_t)(g / 3.0f);
    else if (g < 36.0f)  gr = 12;
    else if (g < 37.0f)  gr = 13;
    else                 gr = 14;

    for (int i = 0; i < 4; i++) upd(dev, (uint8_t)(ES7210_MIC1_GAIN_REG43 + i), 0x10, 0x00);
    wr(dev, ES7210_MIC12_POWER_REG4B, 0xff);
    wr(dev, ES7210_MIC34_POWER_REG4C, 0xff);

    /* mic1 */
    upd(dev, ES7210_CLOCK_OFF_REG01, 0x0b, 0x00);
    wr(dev, ES7210_MIC12_POWER_REG4B, 0x00);
    upd(dev, ES7210_MIC1_GAIN_REG43, 0x10, 0x10);
    upd(dev, ES7210_MIC1_GAIN_REG43, 0x0f, gr);
    /* mic2 */
    upd(dev, ES7210_CLOCK_OFF_REG01, 0x0b, 0x00);
    wr(dev, ES7210_MIC12_POWER_REG4B, 0x00);
    upd(dev, ES7210_MIC2_GAIN_REG44, 0x10, 0x10);
    upd(dev, ES7210_MIC2_GAIN_REG44, 0x0f, gr);
    /* mic3 */
    upd(dev, ES7210_CLOCK_OFF_REG01, 0x0b, 0x00);
    wr(dev, ES7210_MIC34_POWER_REG4C, 0x00);
    upd(dev, ES7210_MIC3_GAIN_REG45, 0x10, 0x10);
    upd(dev, ES7210_MIC3_GAIN_REG45, 0x0f, gr);
    /* mic4 */
    upd(dev, ES7210_CLOCK_OFF_REG01, 0x0b, 0x00);
    wr(dev, ES7210_MIC34_POWER_REG4C, 0x00);
    upd(dev, ES7210_MIC4_GAIN_REG46, 0x10, 0x10);
    upd(dev, ES7210_MIC4_GAIN_REG46, 0x0f, gr);

    /* power on microphones */
    wr(dev, ES7210_MIC1_POWER_REG47, 0x08);
    wr(dev, ES7210_MIC2_POWER_REG48, 0x08);
    wr(dev, ES7210_MIC3_POWER_REG49, 0x08);
    wr(dev, ES7210_MIC4_POWER_REG4A, 0x08);
    wr(dev, ES7210_POWER_DOWN_REG06, 0x04);
    wr(dev, ES7210_MIC12_POWER_REG4B, 0x0F);
    wr(dev, ES7210_MIC34_POWER_REG4C, 0x0F);

    /* enable device */
    wr(dev, ES7210_RESET_REG00, 0x71);
    wr(dev, ES7210_RESET_REG00, 0x41);

    /* read-back verification (diagnostic for silent-mic issues) */
    uint8_t rb00 = 0, rb02 = 0, rb07 = 0, rb08 = 0, rb11 = 0;
    rd(dev, ES7210_RESET_REG00, &rb00);
    rd(dev, ES7210_MAINCLK_REG02, &rb02);
    rd(dev, ES7210_OSR_REG07, &rb07);
    rd(dev, ES7210_MODE_CONFIG_REG08, &rb08);
    rd(dev, ES7210_SDP_INTERFACE1_REG11, &rb11);
    ESP_LOGI(TAG, "init done (gain=0x%02x) readback: REG00=0x%02x REG02=0x%02x REG07=0x%02x REG08=0x%02x REG11=0x%02x",
             gr, rb00, rb02, rb07, rb08, rb11);

    return ESP_OK;
}
