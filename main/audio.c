#include "audio.h"
#include "privacy.h"
#include "board.h"
#include "display.h"
#include "store.h"
#include "decim.h"
#include "status.h"
#include <stdio.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#define CHUNK 384             // frames per DMA buffer: 6 of them hold 48 ms at 48 kHz, the mic task's headroom
#define DMA_BUFS 6
#define MIC_READ 1023         // stereo frames per codec read (a multiple of 3: whole 16 kHz samples), 4 KB
// Microphone gain: the codec's analog PGA is at its maximum after open; this adds digital gain (6 dB steps).
#define MIC_DIGITAL_GAIN_DB 30

static esp_codec_dev_handle_t dev;
static i2s_chan_handle_t tx, rx;
static bool ok;
static char error[64] = "not started";
static int volume;
static SemaphoreHandle_t write_lock;
static int16_t *stereo_out;     // DMA-capable scratch for the speaker
static int16_t *stereo_in;      // and for the microphone
static decim3_t decim;          // 48 -> 16 kHz for the microphone (one reader)
static int64_t filter_us, filter_frames;   // the filter's cost, logged now and then

bool audio_ok(void) { return ok; }
const char *audio_error(void) { return error; }

static void amp(bool on) { gpio_set_level(BOARD_AMP_GPIO, on); }

void audio_amp_off(void) {
    gpio_set_level(BOARD_AMP_GPIO, 0);   // set the level before the pin becomes an output: no glitch high
    gpio_config_t pa = {.pin_bit_mask = 1ULL << BOARD_AMP_GPIO, .mode = GPIO_MODE_OUTPUT,
                        .pull_down_en = GPIO_PULLDOWN_ENABLE};
    gpio_config(&pa);
    amp(false);
}

esp_err_t audio_start(void) {
    audio_amp_off();   // the codec starts with the amplifier off; it is switched on only around playback
    write_lock = xSemaphoreCreateMutex();
    stereo_out = heap_caps_malloc(CHUNK * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    stereo_in = heap_caps_malloc(MIC_READ * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    decim3_init(&decim);
    volume = store_get_int("volume", CONFIG_HAPANEL_SPEAKER_VOLUME_DEFAULT);
    if (volume > CONFIG_HAPANEL_SPEAKER_VOLUME_MAX) volume = CONFIG_HAPANEL_SPEAKER_VOLUME_MAX;
    status_edit()->volume = volume; status_done();

    const char *step = "bus";
    esp_err_t err = ESP_FAIL;
    i2c_master_bus_handle_t bus = board_i2c();
    if (!bus || !stereo_out || !stereo_in) goto fail;
    step = "codec-probe";
    if ((err = i2c_master_probe(bus, BOARD_CODEC_ADDR, 100)) != ESP_OK) goto fail;

    // I2S1 master, full duplex, Philips 48 kHz 16-bit stereo, MCLK = 256 x fs (12.288 MHz).
    step = "i2s";
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cc.dma_desc_num = DMA_BUFS; cc.dma_frame_num = CHUNK; cc.auto_clear = true;   // silence when nothing is written
    if ((err = i2s_new_channel(&cc, &tx, &rx)) != ESP_OK) goto fail;
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_OUT_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = BOARD_I2S_MCLK, .bclk = BOARD_I2S_BCLK, .ws = BOARD_I2S_WS,
                     .dout = BOARD_I2S_DOUT, .din = BOARD_I2S_DIN},
    };
    std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    if ((err = i2s_channel_init_std_mode(tx, &std)) != ESP_OK || (err = i2s_channel_init_std_mode(rx, &std)) != ESP_OK)
        goto fail;

    // The codec as an I2S slave on our MCLK, analog microphone. The amplifier pin is ours (pa_pin -1).
    step = "codec";
    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_1, .rx_handle = rx, .tx_handle = tx};
    audio_codec_i2c_cfg_t i2c_cfg = {.port = 0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (!data_if || !ctrl_if || !gpio_if) goto fail;
    es8311_codec_cfg_t es = {.ctrl_if = ctrl_if, .gpio_if = gpio_if, .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
                             .pa_pin = -1, .master_mode = false, .use_mclk = true, .digital_mic = false,
                             .hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3}};
    const audio_codec_if_t *codec_if = es8311_codec_new(&es);
    if (!codec_if) goto fail;
    esp_codec_dev_cfg_t dc = {.dev_type = ESP_CODEC_DEV_TYPE_IN_OUT, .codec_if = codec_if, .data_if = data_if};
    if (!(dev = esp_codec_dev_new(&dc))) goto fail;
    esp_codec_dev_sample_info_t fs = {.sample_rate = AUDIO_OUT_RATE, .channel = 2, .bits_per_sample = 16};
    step = "open";
    if ((err = esp_codec_dev_open(dev, &fs)) != ESP_CODEC_DEV_OK) goto fail;
    // In full duplex the clocks come from the transmitter: keep it running (it sends silence).
    err = i2s_channel_enable(tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) goto fail;
    esp_codec_dev_set_in_gain(dev, MIC_DIGITAL_GAIN_DB);
    esp_codec_dev_set_in_mute(dev, privacy_muted());
    esp_codec_dev_set_out_vol(dev, volume);
    ok = true;
    error[0] = 0;
    status_edit()->mic_ok = true; status_done();
    printf("AUDIO codec ready at %d Hz (microphone %d Hz), volume %d%%\n", AUDIO_OUT_RATE, AUDIO_RATE, volume);
    return ESP_OK;
fail:
    snprintf(error, sizeof(error), "%s %s", step, esp_err_to_name(err == ESP_OK ? ESP_FAIL : err));
    printf("AUDIO unavailable: %s\n", error);
    return ESP_FAIL;
}

void audio_mic_mute(bool on) { if (ok) esp_codec_dev_set_in_mute(dev, on); }

esp_err_t audio_mic_read(int16_t *mono, int frames) {
    if (!ok) return ESP_ERR_INVALID_STATE;
    // Three 48 kHz frames make one 16 kHz sample, so reading 3 x n frames yields exactly n (the filter's phase
    // carries over between calls).
    while (frames > 0) {
        int n = frames > MIC_READ / 3 ? MIC_READ / 3 : frames;
        if (esp_codec_dev_read(dev, stereo_in, n * 3 * 4) != ESP_CODEC_DEV_OK) return ESP_FAIL;
        int64_t t = esp_timer_get_time();
        int got = 0;
        for (int i = 0; i < n * 3; i++) got += decim3_push(&decim, stereo_in[2 * i], &mono[got]);   // left slot: the microphone
        filter_us += esp_timer_get_time() - t;
        if ((filter_frames += got) >= 60 * AUDIO_RATE) {   // once a minute of audio
            printf("AUDIO mic filter: %lld us per second of audio\n", filter_us * AUDIO_RATE / filter_frames);
            filter_us = filter_frames = 0;
        }
        mono += got; frames -= got;
    }
    return ESP_OK;
}

void audio_play_begin(void) {
    if (!ok) return;
    xSemaphoreTake(write_lock, portMAX_DELAY);
    amp(true);
    vTaskDelay(pdMS_TO_TICKS(20));
}

esp_err_t audio_play_write(const int16_t *mono, int frames) {
    if (!ok) return ESP_ERR_INVALID_STATE;
    while (frames > 0) {
        int n = frames > CHUNK ? CHUNK : frames;
        for (int i = 0; i < n; i++) stereo_out[2 * i] = stereo_out[2 * i + 1] = mono[i];
        if (esp_codec_dev_write(dev, stereo_out, n * 4) != ESP_CODEC_DEV_OK) return ESP_FAIL;
        mono += n; frames -= n;
    }
    return ESP_OK;
}

void audio_play_end(void) {
    if (!ok) return;
    // Let the DMA buffers drain (6 x 384 frames = 48 ms) before the amplifier goes off.
    memset(stereo_out, 0, CHUNK * 4);
    for (int i = 0; i < DMA_BUFS + 2; i++) esp_codec_dev_write(dev, stereo_out, CHUNK * 4);
    amp(false);
    xSemaphoreGive(write_lock);
}

int audio_volume(void) { return volume; }

void audio_set_volume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > CONFIG_HAPANEL_SPEAKER_VOLUME_MAX) percent = CONFIG_HAPANEL_SPEAKER_VOLUME_MAX;
    volume = percent;
    if (ok) esp_codec_dev_set_out_vol(dev, volume);
    store_set_int("volume", volume);
    status_edit()->volume = volume; status_done();
}
