#include "camera_dev.h"
#include "camera_ae.h"
#include "display.h"
#include "ov02c10_regs.h"
#include <stdio.h>
#include <string.h>
#include "driver/isp.h"
#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_csi.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define SENSOR_ADDR 0x36
#define SENSOR_ID 0x5602
#define RAW_W 1288
#define RAW_H 728
#define FRAME_BYTES (RAW_W * RAW_H * 2)
#define CROPPED_BYTES (CAMERA_W * CAMERA_H * 2)
#define N_FRAMES 3
#define SKIP 3                  // pictures after a start that are not whole or not exposed
#define JPEG_MAX (1024 * 1024)

static i2c_master_dev_handle_t sensor;
static bool streaming;          // the sensor was told to send
static esp_ldo_channel_handle_t ldo;
static esp_cam_ctlr_handle_t csi;
static bool csi_enabled, csi_started, isp_enabled, ae_known;
static isp_proc_handle_t isp;
static ppa_client_handle_t ppa;
static jpeg_encoder_handle_t enc;
static jpeg_decoder_handle_t dec;
static SemaphoreHandle_t arrived;
static ae_t ae;
static int n_seen;

// ---------------------------------------------------------------- the sensor's registers
static esp_err_t put(uint16_t reg, uint8_t v) {
    uint8_t b[3] = {reg >> 8, reg & 255, v};
    return i2c_master_transmit(sensor, b, 3, 50);
}
static esp_err_t fetch(uint16_t reg, uint8_t *v) {
    uint8_t b[2] = {reg >> 8, reg & 255};
    return i2c_master_transmit_receive(sensor, b, 2, v, 1, 50);
}

static esp_err_t expose(void) {
    int lines;
    float gain;
    ae_split(&ae, &lines, &gain);
    unsigned g = (unsigned)(gain * 16 + 0.5f) << 4;
    esp_err_t err = put(0x3501, lines >> 8);
    if (err == ESP_OK) err = put(0x3502, lines & 255);
    if (err == ESP_OK) err = put(0x3508, g >> 8);
    if (err == ESP_OK) err = put(0x3509, g & 255);
    return err;
}

// ---------------------------------------------------------------- the image processor
static void colours(void) {
    static bool said;
    esp_isp_ccm_config_t c = {.saturation = true, .flags.update_once_configured = 1};
    ae_matrix(&ae, c.matrix);
    esp_err_t err = esp_isp_ccm_configure(isp, &c);
    static const color_component_t each[3] = {COLOR_COMPONENT_R, COLOR_COMPONENT_G, COLOR_COMPONENT_B};
    for (int i = 0; i < 3; i++) {
        uint8_t x[AE_CURVE], y[AE_CURVE];
        isp_gamma_curve_points_t pts;
        ae_curve(c.matrix[i], x, y);
        for (int k = 0; k < AE_CURVE; k++) { pts.pt[k].x = x[k]; pts.pt[k].y = y[k]; }
        esp_err_t e = esp_isp_gamma_configure(isp, each[i], &pts);
        if (err == ESP_OK) err = e;
    }
    if (err != ESP_OK && !said) { said = true; printf("CAMERA colours: %s\n", esp_err_to_name(err)); }
}

static void denoise(void) {   // more when the picture is dark and grainy
    int lines;
    float gain;
    ae_split(&ae, &lines, &gain);
    esp_isp_bf_config_t c = {.denoising_level = gain > 8 ? 6 : gain > 3 ? 4 : 2, .bf_template = {{1, 2, 1}, {2, 4, 2}, {1, 2, 1}},
                             .padding_mode = ISP_BF_EDGE_PADDING_MODE_SRND_DATA, .flags.update_once_configured = 1};
    esp_isp_bf_configure(isp, &c);
}

// ---------------------------------------------------------------- pictures in: three buffers, always the newest one out
static uint8_t *fb[N_FRAMES];
static DRAM_ATTR volatile int filling, next, ready, held;   // -1: none
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

// The controller asks for the next buffer just before it says that the current one is full.
static bool IRAM_ATTR on_next(esp_cam_ctlr_handle_t h, esp_cam_ctlr_trans_t *t, void *arg) {
    int i;
    portENTER_CRITICAL_ISR(&mux);
    for (i = 0; i < N_FRAMES && (i == filling || i == held || i == ready); i++) {}
    if (i == N_FRAMES) { i = ready; ready = -1; }   // nobody took it: the one being filled is newer
    if (filling < 0) filling = i; else next = i;
    portEXIT_CRITICAL_ISR(&mux);
    t->buffer = fb[i];
    t->buflen = FRAME_BYTES;
    return false;
}

static bool IRAM_ATTR on_full(esp_cam_ctlr_handle_t h, esp_cam_ctlr_trans_t *t, void *arg) {
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&mux);
    ready = filling;
    filling = next;
    portEXIT_CRITICAL_ISR(&mux);
    xSemaphoreGiveFromISR(arrived, &woken);
    return woken == pdTRUE;
}

const uint16_t *camera_dev_frame(int timeout_ms) {
    portENTER_CRITICAL(&mux);
    held = -1;
    portEXIT_CRITICAL(&mux);
    if (!csi_started || xSemaphoreTake(arrived, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return NULL;
    portENTER_CRITICAL(&mux);
    held = ready;
    ready = -1;
    portEXIT_CRITICAL(&mux);
    if (held < 0 || ++n_seen <= SKIP) return NULL;
    const uint16_t *f = (const uint16_t *)fb[held];
    if (n_seen % 3 == 0) {   // a change is seen two pictures later
        ae_stats_t s;
        ae_measure(f, RAW_W, RAW_H, &s);
        ae_step(&ae, &s);
        expose();
        colours();
        denoise();
    }
    return f;
}

bool camera_dev_settled(void) { return ae_settled(&ae) || n_seen > 30; }

// ---------------------------------------------------------------- pictures out
static bool scale(const void *in, int w, int h, int x, int y, void *out, int s16, bool mirror) {
    int ow = CAMERA_W * s16 / 16, oh = CAMERA_H * s16 / 16;
    const ppa_srm_oper_config_t c = {
        .in = {.buffer = in, .pic_w = w, .pic_h = h, .block_w = CAMERA_W, .block_h = CAMERA_H, .block_offset_x = x, .block_offset_y = y,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = out, .buffer_size = ((size_t)ow * oh * 2 + 127) & ~127, .pic_w = ow, .pic_h = oh, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0, .scale_x = s16 / 16.0f, .scale_y = s16 / 16.0f, .mirror_x = mirror,
        .mode = PPA_TRANS_MODE_BLOCKING};
    return ppa_do_scale_rotate_mirror(ppa, &c) == ESP_OK;
}

bool camera_dev_preview(const uint16_t *frame, uint16_t *out, int s16) {
    return scale(frame, RAW_W, RAW_H, (RAW_W - CAMERA_W) / 2, (RAW_H - CAMERA_H) / 2, out, s16, true);
}

void camera_dev_wipe(void *p, size_t size) {
    if (p) memset(p, 0, size);
    heap_caps_free(p);
}

uint8_t *camera_dev_jpeg(const uint16_t *frame, int s16, int quality, size_t *len) {
    int w = CAMERA_W * s16 / 16, h = CAMERA_H * s16 / 16;
    size_t in_size = (size_t)w * h * 2, got_in = 0, got_out = 0;
    const jpeg_encode_memory_alloc_cfg_t mi = {.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER}, mo = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    uint8_t *in = jpeg_alloc_encoder_mem((in_size + 127) & ~127, &mi, &got_in), *out = jpeg_alloc_encoder_mem(JPEG_MAX, &mo, &got_out), *jpg = NULL;
    const jpeg_encode_cfg_t c = {.width = w, .height = h, .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
                                 .sub_sample = JPEG_DOWN_SAMPLING_YUV422, .image_quality = quality};
    uint32_t n = 0;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (in && out && scale(frame, RAW_W, RAW_H, (RAW_W - CAMERA_W) / 2, (RAW_H - CAMERA_H) / 2, in, s16, false))
        err = jpeg_encoder_process(enc, &c, in, in_size, out, got_out, &n);
    if (err == ESP_OK && n && (jpg = heap_caps_aligned_alloc(128, (n + 127) & ~127, MALLOC_CAP_SPIRAM))) memcpy(jpg, out, n);
    camera_dev_wipe(in, got_in);
    camera_dev_wipe(out, n);
    if (!jpg) printf("CAMERA encode failed: %s\n", esp_err_to_name(err));
    *len = jpg ? n : 0;
    return jpg;
}

bool camera_dev_still(const uint8_t *jpg, size_t len, uint16_t *out, int s16) {
    const jpeg_decode_memory_alloc_cfg_t m = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    const jpeg_decode_cfg_t c = {.output_format = JPEG_DECODE_OUT_FORMAT_RGB565, .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
                                 .conv_std = JPEG_YUV_RGB_CONV_STD_BT601};
    size_t size = 0;
    uint32_t n = 0;
    uint8_t *px = jpeg_alloc_decoder_mem(CROPPED_BYTES, &m, &size);
    bool ok = px && jpeg_decoder_process(dec, &c, jpg, len, px, size, &n) == ESP_OK && scale(px, CAMERA_W, CAMERA_H, 0, 0, out, s16, false);
    camera_dev_wipe(px, size);
    return ok;
}

// ---------------------------------------------------------------- on and off
static esp_err_t start(const char **step) {
    esp_err_t err = ESP_OK;
#define TRY(name, call) do { *step = name; if ((err = (call)) != ESP_OK) return err; } while (0)
    i2c_master_bus_handle_t bus = board_i2c();
    const i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = SENSOR_ADDR, .scl_speed_hz = 100000};
    // Once: the bus is shared with the touch screen, and will not let a device go while that is talking.
    if (!sensor) TRY("i2c", bus ? i2c_master_bus_add_device(bus, &dc, &sensor) : ESP_FAIL);
    uint8_t hi = 0, lo = 0;
    TRY("no camera", fetch(0x300a, &hi));
    TRY("no camera", fetch(0x300b, &lo));
    if ((hi << 8 | lo) != SENSOR_ID) { *step = "unknown camera"; return ESP_ERR_NOT_SUPPORTED; }

    if (!arrived) arrived = xSemaphoreCreateBinary();
    *step = "memory";
    if (!arrived) return ESP_ERR_NO_MEM;
    xSemaphoreTake(arrived, 0);
    for (int i = 0; i < N_FRAMES; i++)
        if (!(fb[i] = heap_caps_aligned_calloc(128, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM))) return ESP_ERR_NO_MEM;
    filling = next = ready = held = -1;
    n_seen = 0;

    // The MIPI receiver's supply: the display's own channel, already on; it stays on when this lets go of it.
    const esp_ldo_channel_config_t lc = {.chan_id = 3, .voltage_mv = 2500};
    TRY("supply", esp_ldo_acquire_channel(&lc, &ldo));
    // Its input is what the image processor makes of the sensor's RAW10.
    const esp_cam_ctlr_csi_config_t cc = {
        .ctlr_id = 0, .clk_src = MIPI_CSI_PHY_CLK_SRC_DEFAULT, .h_res = RAW_W, .v_res = RAW_H, .data_lane_num = 1, .lane_bit_rate_mbps = 400,
        .input_data_color_type = CAM_CTLR_COLOR_RGB565, .output_data_color_type = CAM_CTLR_COLOR_RGB565, .queue_items = 1, .bk_buffer_dis = true};
    TRY("receiver", esp_cam_new_csi_ctlr(&cc, &csi));
    const esp_cam_ctlr_evt_cbs_t cbs = {.on_get_new_trans = on_next, .on_trans_finished = on_full};
    TRY("receiver", esp_cam_ctlr_register_event_callbacks(csi, &cbs, NULL));

    const esp_isp_processor_cfg_t ic = {
        .clk_src = ISP_CLK_SRC_DEFAULT, .clk_hz = 240000000, .input_data_source = ISP_INPUT_DATA_SOURCE_CSI, .has_line_start_packet = true,
        .has_line_end_packet = true, .h_res = RAW_W, .v_res = RAW_H, .yuv_range = ISP_COLOR_RANGE_FULL, .yuv_std = ISP_YUV_CONV_STD_BT601,
        .input_data_color_type = ISP_COLOR_RAW10, .output_data_color_type = ISP_COLOR_RGB565, .bayer_order = COLOR_RAW_ELEMENT_ORDER_BGGR};
    TRY("image processor", esp_isp_new_processor(&ic, &isp));
    TRY("image processor", esp_isp_enable(isp));
    isp_enabled = true;
    colours();
    denoise();
    esp_isp_ccm_enable(isp);
    esp_isp_gamma_enable(isp);
    esp_isp_bf_enable(isp);

    const ppa_client_config_t pc = {.oper_type = PPA_OPERATION_SRM};
    const jpeg_encode_engine_cfg_t ec = {.timeout_ms = 200};
    const jpeg_decode_engine_cfg_t dec_cfg = {.timeout_ms = 200};
    TRY("scaler", ppa_register_client(&pc, &ppa));
    TRY("encoder", jpeg_new_encoder_engine(&ec, &enc));
    TRY("decoder", jpeg_new_decoder_engine(&dec_cfg, &dec));

    // The sensor: reset, its lane quiet while the receiver starts, the mode, 15 pictures a second, then go.
    TRY("sensor", put(0x0100, 0));
    TRY("sensor", put(0x0103, 1));
    vTaskDelay(pdMS_TO_TICKS(10) + 1);
    TRY("sensor", put(0x4800, 1));
    for (size_t i = 0; i < sizeof(OV02C10_1288X728) / sizeof(OV02C10_1288X728[0]); i++)
        TRY("sensor", put(OV02C10_1288X728[i].reg, OV02C10_1288X728[i].value));
    TRY("sensor", put(0x380e, AE_VTS >> 8));
    TRY("sensor", put(0x380f, AE_VTS & 255));
    TRY("sensor", expose());
    TRY("receiver", esp_cam_ctlr_enable(csi));
    csi_enabled = true;
    TRY("receiver", esp_cam_ctlr_start(csi));
    csi_started = true;
    TRY("sensor", put(0x4800, 0x64));
    streaming = true;
    TRY("sensor", put(0x0100, 1));
    return ESP_OK;
#undef TRY
}

bool camera_dev_open(int mains_hz, char *why, size_t size) {
    const char *step = "";
    if (streaming) { snprintf(why, size, "still stopping"); return false; }
    if (!ae_known || ae.hz != mains_hz) ae_start(&ae, mains_hz);   // otherwise the light of the last time: a good guess
    ae_known = true;
    ae.steady = 0;
    esp_err_t err = start(&step);
    if (err == ESP_OK) { printf("CAMERA on\n"); return true; }
    snprintf(why, size, "%s", step);
    printf("CAMERA failed: %s, %s\n", step, esp_err_to_name(err));
    camera_dev_close();
    return false;
}

bool camera_dev_close(void) {
    if (streaming) {   // the sensor first: whatever else goes wrong, it sends nothing
        uint8_t v = 1;
        for (int i = 0; i < 3 && streaming; i++)
            if (put(0x0100, 0) == ESP_OK && fetch(0x0100, &v) == ESP_OK && !(v & 1)) streaming = false;
        printf(streaming ? "CAMERA did not confirm that it stopped\n" : "CAMERA off\n");
        if (!streaming) put(0x4800, 1);
    }
    if (csi_started) esp_cam_ctlr_stop(csi);
    if (csi_enabled) esp_cam_ctlr_disable(csi);
    csi_started = csi_enabled = false;
    if (isp_enabled) {
        esp_isp_ccm_disable(isp); esp_isp_gamma_disable(isp); esp_isp_bf_disable(isp);
        esp_isp_disable(isp);
    }
    isp_enabled = false;
    if (isp) esp_isp_del_processor(isp);
    if (csi) esp_cam_ctlr_del(csi);
    if (ldo) esp_ldo_release_channel(ldo);
    if (enc) jpeg_del_encoder_engine(enc);
    if (dec) jpeg_del_decoder_engine(dec);
    if (ppa) ppa_unregister_client(ppa);
    isp = NULL; csi = NULL; ldo = NULL; enc = NULL; dec = NULL; ppa = NULL;
    for (int i = 0; i < N_FRAMES; i++) { camera_dev_wipe(fb[i], fb[i] ? FRAME_BYTES : 0); fb[i] = NULL; }
    return !streaming;
}
