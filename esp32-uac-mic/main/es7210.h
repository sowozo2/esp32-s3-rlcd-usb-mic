#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"

/* ES7210 audio ADC — used on Waveshare ESP32-S3-RLCD-4.2 as the dual-mic array.
 * ESP32 is the I2S MASTER (generates BCLK/WS/MCLK); ES7210 is the I2S SLAVE
 * (its reset default; init never touches the master/slave bit).
 * Register sequence ported 1:1 from the ESPHome es7210 component,
 * proven working on this exact board. */

#define ES7210_I2C_ADDR 0x40

/* ---- register addresses ---- */
#define ES7210_RESET_REG00        0x00
#define ES7210_CLOCK_OFF_REG01    0x01
#define ES7210_MAINCLK_REG02      0x02
#define ES7210_LRCK_DIVH_REG04    0x04
#define ES7210_LRCK_DIVL_REG05    0x05
#define ES7210_POWER_DOWN_REG06   0x06
#define ES7210_OSR_REG07          0x07
#define ES7210_MODE_CONFIG_REG08  0x08
#define ES7210_TIME_CONTROL0_REG09 0x09
#define ES7210_TIME_CONTROL1_REG0A 0x0A
#define ES7210_SDP_INTERFACE1_REG11 0x11
#define ES7210_SDP_INTERFACE2_REG12 0x12
#define ES7210_ADC34_HPF2_REG20   0x20
#define ES7210_ADC34_HPF1_REG21   0x21
#define ES7210_ADC12_HPF1_REG22   0x22
#define ES7210_ADC12_HPF2_REG23   0x23
#define ES7210_ANALOG_REG40       0x40
#define ES7210_MIC12_BIAS_REG41   0x41
#define ES7210_MIC34_BIAS_REG42   0x42
#define ES7210_MIC1_GAIN_REG43    0x43
#define ES7210_MIC2_GAIN_REG44    0x44
#define ES7210_MIC3_GAIN_REG45    0x45
#define ES7210_MIC4_GAIN_REG46    0x46
#define ES7210_MIC1_POWER_REG47   0x47
#define ES7210_MIC2_POWER_REG48   0x48
#define ES7210_MIC3_POWER_REG49   0x49
#define ES7210_MIC4_POWER_REG4A   0x4A
#define ES7210_MIC12_POWER_REG4B  0x4B
#define ES7210_MIC34_POWER_REG4C  0x4C

typedef struct {
    uint32_t mclk;     /* required MCLK frequency */
    uint32_t lrclk;    /* sample rate */
    uint8_t  adc_div;
    uint8_t  dll;
    uint8_t  doubler;
    uint8_t  osr;
    uint8_t  lrck_h;
    uint8_t  lrck_l;
} es7210_coeff_t;

/* Initialize ES7210 as a 16-bit I2S master ADC.
 * dev      : I2C device handle (already created on the shared I2C bus)
 * sample_rate : 16000 or 48000 (must have a matching coefficient)
 * bits     : 16/18/20/24/32
 * mic_gain_db : 0..37.5 dB
 */
esp_err_t es7210_init(i2c_master_dev_handle_t dev,
                      uint32_t sample_rate,
                      uint8_t bits,
                      float mic_gain_db);

/* Change mic gain at runtime (gr: 0-14 -> 0..37.5dB in ~3dB steps). */
void es7210_set_gain(i2c_master_dev_handle_t dev, uint8_t gr);
