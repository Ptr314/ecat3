// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11 S09 pin vectors, raster surface, split slots and state.

#pragma once

#include <algorithm>
#include <cstring>
#include "headless/check_pk11_mmu.h"
#include "headless/renderer_null.h"
#include "emulator/devices/specific/pk11_display.h"

namespace pk11_video_checks {
using pk11_mmu_checks::Rig;
using pk11_mmu_checks::need;

inline bool check(std::string &message)
{
    try {
        NullRenderer renderer;
        Rig r(0x400000, true);
        auto d = dynamic_cast<PK11Display*>(r.dm->get_device_by_name("display"));
        need(d && d->own_frames(), "factory / own_frames");
        unsigned width, height;
        uint64_t num, den;
        d->get_screen_constraints(&width, &height);
        need(width == 832 && height == 300 && d->native_frame_rate(num, den) &&
             num == 15625 && den == 312, "native raster");

        // §6.4, without filling TAS[0] and [1]. Pin sampling is after
        // the D34 edge, not the static +2-row walk (check_video.py).
        uint8_t *ram = r.ram->get_buffer();
        ram[5] = 4;
        ram[9] = 8;
        for (unsigned i = 2; i < 302; ++i) ram[0x2001 + 4*i] = 12;
        ram[0x3001] = 16; ram[0x3002] = 0x40; ram[0x3003] = 0x1b;
        std::memset(ram + 0x4000, 0xe4, 4);
        ram[0x104d] = 28; ram[0x104e] = 224; ram[0x104f] = 3;
        ram[0x114d] = 24; ram[0x114e] = 224; ram[0x114f] = 7;

        auto field = [d](const char *key, unsigned i = 0) {
            DeviceFieldValue v;
            need(d->get_field(key, 0, 0, v) && i < v.values.size(), key);
            return v.values[i];
        };
        auto save = [d]() {
            StateWriter w(8);
            w.begin_device(d->name, d->type); d->save_state(w); w.end_device();
            return w.text();
        };
        // Replay both races from power-on. A device reset keeps D55 running.
        const auto initial = save();
        unsigned hooks = 0;
        d->set_frame_hook([&hooks]() { ++hooks; });
        d->clock(159743);
        need(!hooks && d->frames_done() == 0, "early frame");
        d->clock(1);
        need(hooks == 1 && d->frames_done() == 1 && field("frame_crc") == 0xe8f9928c &&
             field("dma") == 18463 && field("cas") == 36926, "frame without renderer");

        renderer.init_screen(nullptr, width, height, 1, 1);
        d->set_renderer(renderer);
        d->validate();
        const auto expected = renderer.get_screenshot();
        need(expected.size() == 998400, "surface size");
        const uint8_t rgb[4][4] = {{0,0,0,255}, {255,0,0,255}, {0,255,0,255}, {0,0,255,255}};
        for (unsigned y = 0; y < 300; ++y)
            for (unsigned x = 0; x < 832; ++x) {
                unsigned code = y >= 2 && x < 14 ? (x + 2) % 4 : 0;
                need(std::memcmp(&expected[(y*832+x)*4], rgb[code], 4) == 0, "visible CA sample");
            }

        r.restore(initial);
        // Replace the input after the low CAS, then change both maps.
        // On line 2 D34 still shifts the captured E4. Line 3 sees zero.
        d->advance(14332);
        need(field("last") == 14331 && field("pipeline", 2) == 0xe4e4e4e4, "p11 page");
        d->reset(true); // p12: neither the captured pair nor CLUT may be lost
        ram[0x4000] = 0;
        r.reg(true, 2, 01000); r.select(true); r.reg(false, 2, 01740);
        d->advance(2);
        need(field("pipeline", 3) == 0x1b40e4e4, "VRF low before high");
        for (unsigned i = 0; i < 4; ++i) {
            d->advance(1);
            need((field("pipeline", 8) & 3) == i && field("pipeline", 9) == (i ? 76+i : 64),
                 "D34 E4 black/red/green/blue");
        }
        const unsigned split = 14338;
        const auto partial = renderer.get_screenshot();
        const auto saved = save();
        d->was_updated = false;
        d->advance(319488 - split);
        need(d->was_updated && hooks == 2, "frame notification");
        const auto after = renderer.get_screenshot();
        size_t delta = 0;
        while (delta < expected.size() && expected[delta] == after[delta]) ++delta;
        need(delta / 4 == 3*832 && field("frame") == 1, "first changed T must be 15360");
        const auto whole = save();

        r.restore(saved);
        need(renderer.get_screenshot() == partial, "first SCREEN after restore");
        unsigned seed = 0x11a60000;
        for (unsigned t = split; t < 319488; ) {
            seed = seed * 1664525u + 1013904223u;
            const unsigned n = std::min(319488u - t, 1 + seed % 37);
            d->advance(n);
            t += n;
        }
        d->validate(true);
        need(hooks == 3 && renderer.get_screenshot() == after && whole == save(), "split/state");
        // A write one T before the same p11 must replace just this
        // quartet. Compare the entire frame with the late-write case.
        r.restore(initial);
        ram[0x4000] = 0xe4;
        d->advance(14330);
        ram[0x4000] = 0;
        d->advance(4);
        for (unsigned i = 0; i < 4; ++i) {
            d->advance(1);
            need(!(field("pipeline", 8) & 3), "early write missed D34");
        }
        d->advance(319488 - split);
        auto early = after;
        // First two codes preceded DAC_EN. The other two are at T=14336,14337.
        for (unsigned i = 0; i < 2; ++i)
            std::memcpy(&early[(2*832+i)*4], rgb[0], 4);
        need(renderer.get_screenshot() == early && hooks == 4, "early write, visible x=0,1");
        need(!r.field("reads") && !r.field("writes"), "DMA appeared on CPU bus");
        message = "319488T, 18463 pages, E4, raw RGBA, map switch, split/state";
        return true;
    } catch (const std::exception &e) {
        message = e.what();
        return false;
    }
}
}
