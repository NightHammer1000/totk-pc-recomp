// XeSS-FG's camera and guides must describe the same crop and window rectangle
// as the two colour images. The shared motion/depth images are output-sized.
#pragma once
#include <stdint.h>

static inline int xess_present_geometry(float projection[16], unsigned game_w, unsigned game_h,
    unsigned render_w, unsigned render_h, unsigned window_w, unsigned window_h,
    const int crop[4], const int target[4], int render_crop[4], float velocity_scale[2]) {
    if (!game_w || !game_h || !render_w || !render_h || !window_w || !window_h ||
        crop[0] < 0 || crop[1] < 0 || crop[2] <= 0 || crop[3] <= 0 ||
        (uint64_t)crop[0] + crop[2] > game_w || (uint64_t)crop[1] + crop[3] > game_h ||
        target[0] < 0 || target[1] < 0 || target[2] <= 0 || target[3] <= 0 ||
        (uint64_t)target[0] + target[2] > window_w || (uint64_t)target[1] + target[3] > window_h) return 0;
    int x0 = (int)((uint64_t)crop[0] * render_w / game_w);
    int y0 = (int)((uint64_t)crop[1] * render_h / game_h);
    int x1 = (int)(((uint64_t)crop[0] + crop[2]) * render_w / game_w);
    int y1 = (int)(((uint64_t)crop[1] + crop[3]) * render_h / game_h);
    if (x1 <= x0 || y1 <= y0) return 0;
    render_crop[0] = x0; render_crop[1] = y0;
    render_crop[2] = x1 - x0; render_crop[3] = y1 - y0;
    velocity_scale[0] = (float)target[2] / (x1 - x0);
    velocity_scale[1] = (float)target[3] / (y1 - y0);
    float ax = (float)target[2] / window_w * game_w / crop[2];
    float ay = (float)target[3] / window_h * game_h / crop[3];
    float bx = 2.0f * target[0] / window_w + (float)target[2] / window_w * ((float)game_w - 2 * crop[0]) / crop[2] - 1;
    float by = 1 - 2.0f * target[1] / window_h - (float)target[3] / window_h * ((float)game_h - 2 * crop[1]) / crop[3];
    for (int k = 0; k < 4; ++k) {
        projection[k] = ax * projection[k] + bx * projection[12 + k];
        projection[4 + k] = ay * projection[4 + k] + by * projection[12 + k];
    }
    return 1;
}
