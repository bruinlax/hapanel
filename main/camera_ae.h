// The camera's exposure and white balance: from a few hundred points of each picture to the sensor's exposure time and
// gain, the colour matrix and the gamma curves. Pure C, host-tested (test/host/test_look.c); camera_dev.c applies it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define AE_VTS 2328                       // lines in a picture, dark ones included: 15 pictures a second
#define AE_LINE_S (1.0f / (30 * 1164))    // time of one line
#define AE_GAIN_MAX 15.5f
#define AE_CURVE 16

typedef struct {
    float mean;                // brightness, 0 to 1, linear; the middle of the picture counts three times
    float clipped;             // part of the middle that is white beyond measure
    float r, g, b;             // averages of what is neither black nor clipped, linear
} ae_stats_t;

typedef struct {
    int hz;                    // of the mains: lamps flicker at twice this
    float light;               // exposure in lines times gain
    float wr, wb;              // white balance: gain of red and blue over green
    int steady;                // steps since anything had to change much
} ae_t;

void ae_start(ae_t *a, int hz);
void ae_measure(const uint16_t *rgb565, int w, int h, ae_stats_t *s);
void ae_step(ae_t *a, const ae_stats_t *s);
bool ae_settled(const ae_t *a);
void ae_split(const ae_t *a, int *lines, float *gain);   // whole periods of the lamps where there is light enough
void ae_matrix(const ae_t *a, float m[3][3]);            // white balance and the sensor's colours in one
// The gamma curve of one colour (its row of the matrix): 16 points, the sensor's black level taken off.
void ae_curve(const float row[3], uint8_t x[AE_CURVE], uint8_t y[AE_CURVE]);
