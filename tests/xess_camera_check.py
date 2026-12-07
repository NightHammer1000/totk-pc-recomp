"""Compile the actual camera extractor and verify XeSS matrices against device depth."""
import argparse
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default=shutil.which('clang') or 'C:/msys64/ucrt64/bin/clang.exe')
    ap.add_argument('--deps', type=Path, required=True)
    args = ap.parse_args()
    source = (ROOT / 'runtime/vk_fg.cpp').read_text(encoding='utf-8')
    begin = source.index('extern "C" int vk_fg_camera(')
    end = source.index('// ---------------------------------------------------------------- timing', begin)
    body = source[begin:end]
    fixture = r'''
#include <cassert>
#include <cmath>
#include <cstring>
#include "vk_fg.h"
#include "xess_geometry.h"
#define rt_log(...) ((void)0)
static struct { bool have, logged; float pos[3], fwd[3]; int inverted, infinite; } cam;
'''
    fixture += body
    present = (ROOT / 'runtime/gfx_present.c').read_text(encoding='utf-8')
    begin = present.index('void vk_reflex_present_frame(uint64_t id) {')
    end = present.index('\n}\n', begin) + 3
    fixture += r'''
static int g_pl, locked;
static uint64_t g_blit_pid;
static void plat_rmutex_lock(int *) { assert(!locked++); }
static void plat_rmutex_unlock(int *) { assert(!--locked); }
'''
    fixture += present[begin:end]
    fixture += r'''
static float depth(const float *p, float distance) {
    return (-p[10] * distance + p[11]) / (-p[14] * distance + p[15]);
}
int main() {
    for (int minus_w : {0, 1}) for (int reversed : {0, 1}) {
        cam = {};
        float rows[44] = {};
        rows[0] = rows[5] = rows[10] = 1;
        rows[3] = -3; rows[7] = -4; rows[11] = -5;
        const float near = 0.1f, far = 100.0f;
        rows[28] = rows[33] = 2;
        rows[38] = -(far + (minus_w ? near : 0)) / (far - near);
        rows[39] = -(minus_w ? 2 : 1) * far * near / (far - near);
        rows[42] = -1;
        float range[2] = {reversed ? 1.0f : 0.0f, reversed ? 0.0f : 1.0f};
        VkFgScene scene{};
        assert(vk_fg_camera(rows, minus_w, range, &scene));
        assert(!vk_fg_camera(rows, minus_w, range, &scene));
        assert(std::fabs(depth(scene.projection_matrix, near) - range[0]) < 0.0001f);
        assert(std::fabs(depth(scene.projection_matrix, far) - range[1]) < 0.0001f);
        assert(scene.inverted == reversed);
        assert(std::fabs(scene.near_m - near) < 0.0001f);
        assert(std::fabs(scene.far_m - far) < 0.02f);
        assert(scene.view_matrix[3] == -3 && scene.view_matrix[7] == -4 && scene.view_matrix[11] == -5);
        assert(scene.view_matrix[12] == 0 && scene.view_matrix[15] == 1);
        rows[3] -= 20;
        assert(vk_fg_camera(rows, minus_w, range, &scene));
    }
    // Intel receives the exact queued ID even with no NVIDIA/AMD latency owner.
    vk_reflex_present_frame(0x100000001ull);
    assert(g_blit_pid == 0x100000001ull && !locked);
    vk_reflex_present_frame(71);
    assert(g_blit_pid == 71 && !locked);
    const int crops[][4] = {{0, 0, 1280, 720}, {160, 90, 960, 540}, {0, 90, 960, 540}};
    const int target[4] = {0, 50, 1600, 900};
    for (const auto &crop : crops) {
        float p[16] = {}; p[0] = p[5] = p[10] = p[15] = 1;
        int rc[4]; float velocity[2];
        assert(xess_present_geometry(p, 1280, 720, 752, 416, 1600, 1000, crop, target, rc, velocity));
        for (int corner = 0; corner < 2; ++corner) {
            float x = 2.0f * (crop[0] + corner * crop[2]) / 1280 - 1;
            float y = 1 - 2.0f * (crop[1] + corner * crop[3]) / 720;
            float px = ((p[0] * x + p[3]) + 1) * 800;
            float py = (1 - (p[5] * y + p[7])) * 500;
            assert(std::fabs(px - (target[0] + corner * target[2])) < 0.001f);
            assert(std::fabs(py - (target[1] + corner * target[3])) < 0.001f);
        }
        assert(std::fabs(velocity[0] * rc[2] - 1600) < 0.001f);
        assert(std::fabs(velocity[1] * rc[3] - 900) < 0.001f);
        assert(p[10] == 1 && p[15] == 1);
    }
    float p[16] = {}, velocity[2]; int rc[4];
    assert(!xess_present_geometry(p, 1280, 720, 752, 416, 0, 1000, crops[0], target, rc, velocity));
}
'''
    fixture = '#include <initializer_list>\n' + fixture
    out = ROOT / 'build/checks/xess-camera'
    out.mkdir(parents=True, exist_ok=True)
    cpp, exe = out / 'check.cpp', out / 'check.exe'
    cpp.write_text(fixture, encoding='utf-8')
    subprocess.run([args.cc, '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-I', str(ROOT / 'runtime'), '-I', str(args.deps / 'include'), str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    print('XeSS camera: depth, cuts, queued IDs, crop/letterbox projection and velocity mapping passed')


if __name__ == '__main__':
    main()
