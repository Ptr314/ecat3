// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: PK-11 D59 command, timing, media and state invariants.

#pragma once

#include "headless/check_pk11_storage.h"
#include "emulator/devices/common/fdd.h"
#include "dsk_tools/core.h"
#include <filesystem>
#include <fstream>

namespace pk11_fd_checks {
using pk11_io_checks::good;
using pk11_io_checks::need;
namespace fs = std::filesystem;

struct Media {
    fs::path dir;
    Media() {
        dir = fs::temp_directory_path() / ("ecat3-d59-" +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        need(fs::create_directory(dir), "temporary FD directory");
    }
    ~Media() {
        std::error_code ec;
        for (auto f : {"a.dsk","b.dsk","short.dsk","out.dsk","raw.hfe"}) fs::remove(dir/f,ec);
        fs::remove(dir,ec);
    }
    std::string path(const char *name) const { return (dir/name).generic_string(); }
    void create(const char *name, unsigned size) {
        std::ofstream f(dir/name, std::ios::binary);
        for (unsigned i = 0; i < size; ++i) f.put(char(i/512 + 7*i));
        need(f.good(), "test image");
    }
};

inline bool check(std::string &message)
{
    std::ostringstream trace;
    try {
        Media m;
        m.create("a.dsk",819200);
        m.create("b.dsk",839680);
        m.create("short.dsk",819199);
        EmulatorConfig config;
        std::string cfg =
            "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "s : pk11-storage { fdc = fdc\n hdc = hdc }\n"
            "fdc : upd765 { drives = a|b }\n"
            "hdc : wd1010 {}\n"
            "mapper : memory-mapper { @memory[&161040-&161057] = s\n"
            "@memory[&161070-&161077] = s[&30] }\n";
        for (unsigned i = 0; i < 2; ++i) {
            cfg += std::string(i ? "b" : "a") +
                " : fdd { mode = mfm_ibm\n sides = 2\n tracks = _80\n max_tracks = _82\n"
                "sectors = _10\n sector_size = _512\n strict_mfm = 1\n files = DSK\n"
                "~select = s.select[0-1]\n ~side = s.side\n ~motor_on = s.motor_on\n"
                "selector_value = " + std::to_string(i) + " }\n";
        }
        good(config.load_from_text(cfg));
        SystemData sd;
        sd.radix = 8;
        std::unique_ptr<DeviceManager> dm(new DeviceManager());
        InterfaceManager im(dm.get());
        register_all_devices(dm.get());
        for (unsigned i = 0; i < config.get_devices_count(); ++i)
            if (!config.get_device(i)->type.empty()) good(dm->add_device(&im, config.get_device(i)));
        good(dm->load_devices_config(&sd));
        dm->reset_devices(true);
        auto *s = dynamic_cast<PK11Storage*>(dm->get_device_by_name("s"));
        auto *a = dynamic_cast<FDD*>(dm->get_device_by_name("a"));
        auto *b = dynamic_cast<FDD*>(dm->get_device_by_name("b"));
        auto *fdc = dynamic_cast<FDC*>(dm->get_device_by_name("fdc"));
        need(a && b && s && fdc && !fdc->get_busy() && !fdc->get_selected_drive(), "D59 configuration");
        good(a->load_image(m.path("a.dsk")));
        good(b->load_image(m.path("b.dsk")));
        need(!a->load_image(m.path("short.dsk")) && a->get_tracks()==80 && b->get_tracks()==82, "geometry");

        const unsigned buf=0, sdh=014, csr=016, msr=030, data=032, cnt=036;
        auto field = [&](const char *name, unsigned i=0) {
            DeviceFieldValue v;
            need(s->get_field(name,0,0,v), name);
            return v.values.at(i);
        };
        auto save = [&]() { return pk11_storage_checks::save_controllers(*dm); };
        auto restore = [&](const std::string &text) {
            pk11_storage_checks::restore_controllers(*dm, sd, text);
        };
        auto cmd = [&](std::initializer_list<unsigned> input) {
            for (unsigned value : input) {
                need((s->get_value(msr)&0xc0)==0x80, "command RQM/DIO");
                s->set_value_word(data, value);
                s->set_value(data,0xff); // RQM still low
                dm->clock(0, 15);
                need(!(s->get_value(msr)&0x80), "RQM before 2 us");
                dm->clock(0, 1);
            }
        };
        auto result = [&](std::initializer_list<unsigned> expected) {
            for (auto value : expected) {
                const unsigned actual = s->get_direct_word(data);
                if ((s->get_value(msr)&0xf0)!=0xd0 || value!=actual) {
                    trace << " command " << std::hex << field("fd_cmd") << " MSR " << s->get_value(msr)
                          << " expected " << value << " got " << actual;
                    throw std::runtime_error("result");
                }
                if (expected.size()==7 && field("fd_phase",4)==7) need(field("irq_fd"), "peek ack");
                need(s->get_value_word(data)==value, "word result");
                if (expected.size()==7 && field("fd_phase",4)) need(!field("irq_fd"), "first result ack");
            }
            need((s->get_value(msr)&0xf0)==0x80, "result length");
        };
        auto drain = [&]() {
            for (unsigned i=0; field("fd_sis"); ++i) {
                need(i<8 && field("irq_fd"), "SIS stuck");
                cmd({8});
                s->get_value(data);
                s->get_value(data);
            }
            need(!field("irq_fd"), "SIS IRQ");
        };
        auto load = [&](unsigned n, unsigned seed) {
            s->get_value(sdh);
            s->set_value(cnt,4-n);
            for (unsigned j=0; j<n*512; ++j) s->set_value(buf, seed + j*17 + j/512);
            s->get_value(csr);
            s->set_value(cnt,4-n);
        };
        auto read = [&](unsigned n, unsigned sector) {
            s->get_value(sdh);
            s->set_value(cnt,4-n);
            cmd({0106,0,0,0,sector,2,037,5,0377});
        };
        auto wait = [&]() {
            for (unsigned i=0; i<5000 && field("fd_phase")==2; ++i)
                dm->clock(0, field("fd_phase",2));
            need(field("fd_phase")==3, "execution timeout");
        };

        s->set_value(cnt,020);
        need(!s->get_value(msr), "reset");
        s->set_value(cnt,0);
        need(s->get_value(msr)==128 && !field("ir1"), "reset release offline");
        cmd({003,0301,002});
        cmd({8}); result({0x80});
        cmd({0}); result({0x80});
        cmd({003,0341,002});
        s->set_value(sdh,022);
        dm->clock(0, 2399999);
        need(!field("fd_motion",4), "early ready");
        dm->clock(0, 1);
        need(field("fd_motion",4) && field("irq_fd"), "spinup");
        cmd({8}); result({0xc0,0});
        cmd({4,0}); result({0x38});

        // At 300 ms + 48 CLC the angle is 800048. Sector 1 DAM at
        // byte 101, payload starts at 102. Count from the previous index.
        read(1,1);
        need(fdc->get_busy(), "D59 busy");
        const unsigned first = 800000+103*256-48-9*16;
        dm->clock(0, first-1);
        need(!field("transfers",2) && s->get_value(msr)==16, "premature DACK");
        dm->clock(0, 1);
        need(field("transfers",2)==1 && field("buffer_pos")==1537, "first DACK");
        auto mid = save();
        dm->clock(0, 511*256-1);
        need(field("transfers",2)==511 && !field("tc") && !field("ir1"), "early TC");
        dm->clock(0, 1);
        auto end = save();
        restore(mid);
        for (unsigned j=0; j<511; ++j) { dm->clock(0, 17); dm->clock(0, 239); }
        need(save()==end && field("tc")==1, "split DMA/state");
        result({0,0,0,0,0,2,2});
        trace << "RUN=0 ready=2400000 DACK1=" << 3200000+103*256
              << " DACK512=TC=IRQ=" << 3200000+614*256;
        for (unsigned n=1; n<=4; ++n) {
            const unsigned count = field("transfers",2), tc = field("tc");
            load(n, 31*n);
            cmd({0105,0,0,0,1,2,037,5,0377});
            wait();
            result({0,0,0,0,0,1+n,2});
            read(n,1);
            wait();
            result({0,0,0,0,0,1+n,2});
            need(field("transfers",2)==count+1024*n && field("tc")==tc+2, "sector count");
            s->set_value(cnt,4-n);
            s->get_value(csr);
            for (unsigned j=0; j<n*512; ++j)
                need(s->get_value(buf)==((31*n + j*17 + j/512)&255), "sector readback");
        }
        trace << " 1..4 RW";
        s->set_value(cnt,020);
        s->set_value(cnt,0);
        need(field("ir1"), "reset with READY high");
        cmd({8}); result({0xc0,0});
        cmd({8}); result({0x80});

        good(a->save_image(m.path("out.dsk")));
        need(fs::file_size(m.dir/"out.dsk")==819200, "flat length");
        // Autosave supplies its own open destination. Never reopen the format hint.
        size_t exported = 0;
        good(a->save_image(m.path("absent/out.dsk"),
            [&](const std::string &, const uint8_t *, size_t size) {
                exported = size;
                return emulator::Result::ok();
            }));
        need(exported==819200, "autosave destination");
        // Export is only the first part of autosave. A rejected destination
        // must leave the live disk available for another attempt.
        need(!a->save_image(m.path("a.dsk"),
            [](const std::string &, const uint8_t *, size_t) {
                return emulator::Result::error(emulator::ErrorCode::FileError);
            }) && a->get_loaded() && a->is_modified() &&
            std::ifstream(m.dir/"a.dsk",std::ios::binary).get()==0, "failed autosave lost changes");
        need(!a->save_image(m.path("absent/out.dsk")) && !a->save_image(m.path("absent/out.hfe")),
             "failed export reported success");
        a->change_protection();
        cmd({4,0}); result({0x78});
        cmd({0105,0,0,0,1,2,037,5,0377}); result({0x40,2,0,0,0,1,2});
        a->change_protection();
        read(1,11);
        wait();
        result({0x40,4,0,0,0,11,2});
        cmd({0106,0,1,0,1,2,037,5,0377}); wait(); result({0x40,4,16,1,0,1,2});
        cmd({0106,0,0,0,1,7,037,5,0377}); result({0x40,4,0,0,0,1,7});
        const unsigned old = field("tc");
        s->set_value(cnt,2);
        cmd({0106,0,0,0,1,2,1,5,0377}); wait(); result({0x40,128,0,1,0,1,2});
        need(field("tc")==old, "EOT before TC");
        s->set_value(cnt,2);
        cmd({0xc6,0,0,0,10,2,10,5,0377}); wait(); result({4,0,0,0,1,2,2});
        need(field("tc")==old+1, "MT");
        s->get_value(csr);
        s->set_value(cnt,2);
        need(s->get_value(buf)==9, "block 9");
        s->set_value(cnt,3);
        need(s->get_value(buf)==10, "block 10");
        s->set_value(sdh,023);
        s->set_value(cnt,3);
        cmd({0106,4,0,1,10,2,037,5,0377}); wait(); result({4,0,0,0,1,11,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==19, "block 19");
        s->set_value(sdh,022);
        cmd({017,0,1});
        dm->clock(0, 32000);
        cmd({8}); result({0x20,1});
        s->set_value(cnt,3);
        cmd({0106,0,1,0,1,2,037,5,0377}); wait(); result({0,0,0,1,0,2,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==20, "block 20");
        cmd({007,0});
        dm->clock(0, 32000);
        cmd({8}); result({0x20,0});

        // Two physical drives stepping in parallel, with independent PCN.
        cmd({017,0,3});
        s->set_value(sdh,026);
        cmd({017,1,2});
        need((s->get_value(msr)&3)==3, "simultaneous seeks");
        dm->clock(0, 2*32000);
        need(field("fd_motion")==2 && field("fd_motion",5)==2, "SRT");
        cmd({8}); result({0xc8,0});
        cmd({8}); result({0x21,2});
        dm->clock(0, 32000);
        cmd({8}); result({0x20,3});
        cmd({8}); result({0x80});
        dm->clock(0, 2400000);
        drain();
        s->set_value(sdh,027);
        cmd({017,5,81});
        dm->clock(0, 79*32000);
        cmd({8}); result({0x25,81});
        s->set_value(cnt,3);
        cmd({0106,5,81,1,10,2,037,5,0377}); wait(); result({5,0,0,81,1,11,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==(1639&255), "last sector");
        cmd({007,1});
        dm->clock(0, 81*32000);
        cmd({8}); result({0x21,0});
        s->set_value(sdh,022);
        dm->clock(0, 2400000);
        drain();
        cmd({017,0,80});
        dm->clock(0, 77*32000);
        cmd({8}); result({0x20,80});
        cmd({0106,0,80,0,1,2,037,5,0377}); wait(); result({0x40,4,0,80,0,1,2});
        cmd({007,0}); dm->clock(0, 80*32000);
        cmd({8}); result({0x20,0});
        trace << " seek/80/82";

        // 512 bytes end at TC even when the physical sector is 1024.
        auto format = [&](unsigned n) {
            s->get_value(sdh);
            s->set_value(cnt,3);
            for (unsigned r : {37,12,19}) for (unsigned x : {0u,0u,r,n}) s->set_value(buf,x);
            s->get_value(csr);
            s->set_value(cnt,3);
            cmd({0115,0,n,3,30,0123}); wait(); result({0,0,0,0,0,20,n});
        };
        format(3);
        load(1,41);
        cmd({0105,0,0,0,37,3,0377,5,0377}); wait(); result({0,0,0,0,0,38,3});
        s->get_value(sdh);
        s->set_value(cnt,2);
        cmd({0106,0,0,0,37,3,0377,5,0377}); wait(); result({0,0,0,0,0,38,3});
        s->get_value(csr);
        s->set_value(cnt,2);
        for (unsigned i=0; i<1024; ++i)
            need(s->get_value(buf)==(i<512 ? (41+i*17)&255 : 0), "partial TC zero fill");
        format(2);
        cmd({0x4a,0}); wait(); result({0,0,0,0,0,37,2});
        s->get_value(sdh);
        s->set_value(cnt,3);
        cmd({0x42,0,0,0,37,2,3,5,0377}); wait(); result({0,0,0,0,0,37,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==0123, "format filler");
        load(1,55);
        cmd({0x49,0,0,0,12,2,037,5,0377}); wait(); result({0,0,0,0,0,13,2});
        need(!a->save_image(m.path("out.dsk")), "lossy DSK export");
        good(a->save_image(m.path("raw.hfe")));
        {
            // Simulate a file shortened between the size query and the read.
            const unsigned gen = a->get_generation();
            const auto path = a->image_path;
            const auto bytes = fs::file_size(m.dir/"raw.hfe");
            need(!a->load_hfe(m.path("raw.hfe"), bytes+512) && a->get_generation()==gen &&
                 a->image_path==path && a->is_modified(), "short HFE read replaced disk");
            // The first HFE LUT entry counts encoded bytes on both sides.
            // 6260 bytes still fit in the same 49 blocks as 6250.
            std::fstream f(m.dir/"raw.hfe", std::ios::binary|std::ios::in|std::ios::out);
            auto length = [&](unsigned n) {
                f.seekp(512+2);
                f.put(char(4*n)).put(char(4*n>>8)).flush();
                need(f.good(), "HFE length");
            };
            length(6260);
            need(!a->load_image(m.path("raw.hfe")) && a->get_generation()==gen &&
                 a->image_path==path && a->is_modified(), "overlong HFE replaced disk");
            length(6250);
        }
        good(a->load_image(m.path("raw.hfe")));
        read(1,12); wait(); result({0x40,0,0x40,0,0,12,2});
        s->set_value(cnt,3);
        cmd({0x4c,0,0,0,12,2,037,5,0377}); wait(); result({0,0,0,0,0,13,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==55, "HFE deleted");
        trace << " format/track/ID/deleted";

        good(a->load_image(m.path("a.dsk")));
        std::vector<uint8_t> raw;
        need(a->read_track(0,0,raw), "read physical track");
        raw.at(102) ^= 1;
        need(a->write_track(0,0,raw), "inject CRC error");
        read(1,1); wait(); result({0x40,0x20,0x20,0,0,1,2});
        good(a->load_image(m.path("a.dsk")));
        load(1,55);
        cmd({0x49,0,0,0,1,2,037,5,0377}); wait(); result({0,0,0,0,0,2,2});
        s->get_value(sdh);
        s->set_value(cnt,3);
        cmd({0x66,0,0,0,1,2,037,5,0377}); wait(); result({0,0,0,0,0,3,2});
        s->get_value(csr);
        s->set_value(cnt,3);
        need(s->get_value(buf)==1, "SK");
        good(a->load_image(m.path("a.dsk")));
        for (unsigned code : {0x51,0x59,0x5d,0x51}) {
            const unsigned sector = code==0x5d ? 2 : 1;
            const bool miss = code==0x51 && field("fd_cmd")==0x5d;
            s->get_value(sdh);
            s->set_value(cnt,3);
            for (unsigned j=0; j<512; ++j)
                s->set_value(buf, j*7 + (code==0x59 || miss ? 1 : 0));
            s->get_value(csr);
            s->set_value(cnt,3);
            cmd({code,0,0,0,sector,2,037,5,2}); wait();
            result({miss?64u:0u,0,miss?4u:code==0x51?8u:0u,0,0,sector,2});
        }
        trace << " scan";
        s->get_value(sdh);
        s->set_value(cnt,2);
        for (unsigned j=0; j<1024; ++j) s->set_value(buf, 2 + j*7);
        s->get_value(csr);
        s->set_value(cnt,2);
        cmd({0x51,0,0,0,1,2,3,5,2}); wait(); result({0,0,8,0,0,3,2});
        s->set_value(sdh,020);
        read(1,1);
        while (!field("fd_phase",6) && field("fd_phase")==2)
            dm->clock(0, field("fd_phase",2));
        need(field("fd_phase",2)==128, "500 kbit/s");
        wait(); result({0,0,0,0,0,2,2});
        s->set_value(sdh,022);
        format(0);
        s->get_value(sdh);
        s->set_value(cnt,3);
        cmd({0x46,0,0,0,37,0,37,5,17}); wait(); result({64,128,0,1,0,1,0});
        need(field("buffer_pos")==1536+17, "N=0 DTL");
        good(a->load_image(m.path("a.dsk")));
        cmd({003,0341,003});
        read(1,1);
        while (!field("fd_phase",5)) dm->clock(0, field("fd_phase",2));
        need(s->get_value(msr)==0xf0 && s->get_value(data)==0, "NDMA read");
        dm->clock(0, 256);
        need(s->get_direct(data)==7 && field("irq_fd"), "NDMA second");
        dm->clock(0, 256);
        result({64,16,0,0,0,1,2});
        cmd({003,0341,002});

        // Never flush a staged sector to replacement media.
        for (unsigned reset=0; reset<=1; ++reset) {
            load(1,95);
            cmd({0105,0,0,0,1,2,037,5,0377});
            while (field("fd_phase",6)<17 && field("fd_phase")==2)
                dm->clock(0, field("fd_phase",2));
            need(field("fd_phase",6)==17, "partial write");
            if (reset) {
                s->set_value(cnt,020);
                dm->clock(0, 4000000);
                need(!field("ir1") && !a->is_modified(), "reset mid-write");
                s->set_value(cnt,0);
                drain();
            } else {
                a->unload();
                good(a->load_image(m.path("b.dsk")));
                dm->clock(0, 4000000);
                result({0x48,0,0,0,0,1,2});
                need(!a->is_modified(), "replacement media touched");
            }
        }
        a->unload();
        dm->clock(0, 1);
        drain();
        read(1,1);
        result({0x48,0,0,0,0,1,2});
        need(field("fd_unsupported")==1, "only invalid command is unsupported");
        good(a->load_image(m.path("a.dsk")));
        dm->clock(0, 2400000);
        drain();
        // Unmarked A1s before the real DAM must not redirect a flat export.
        std::vector<uint8_t> gap;
        need(a->read_track(0,0,gap) && gap.at(101)==0xfb, "DAM");
        gap[77]=gap[78]=gap[79]=0xa1;
        gap[80]=0xfb;
        need(a->write_track(0,0,gap), "gap");
        good(a->save_image(m.path("raw.hfe")));
        good(a->load_image(m.path("raw.hfe")));
        good(a->save_image(m.path("out.dsk")));
        {
            std::ifstream f(m.dir/"out.dsk",std::ios::binary);
            for (unsigned i=0; i<819200; ++i)
                need(f.get()==int((i/512 + 7*i)&255), "unmarked DAM in DSK export");
            need(f.get()==EOF, "trailing DSK bytes");
        }

        // One missing clock at the decoy, four at the real DAM. Both
        // used to turn into triples and redirect D59 to byte 80.
        {
            std::ifstream file(m.dir/"raw.hfe", std::ios::binary);
            dsk_tools::BYTES bytes((std::istreambuf_iterator<char>(file)), {});
            file.close();
            dsk_tools::HfeImage img;
            need(bool(dsk_tools::hfe_read(bytes,img)), "read HFE cells");
            dsk_tools::BYTES track, flags;
            dsk_tools::mfm_decode(img.cells.at(0),6250,track,flags);
            track[97]=0xa1;
            flags[77]=flags[97]=1;
            dsk_tools::mfm_encode(track.data(),flags.data(),track.size(),img.cells[0]);
            bytes.clear();
            dsk_tools::hfe_write(img,bytes);
            std::ofstream out(m.dir/"raw.hfe",std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            out.close();
            need(out.good(), "write HFE cells");
            good(a->load_image(m.path("raw.hfe")));
            read(1,1); wait(); result({0,0,0,0,0,2,2});
            good(a->save_image(m.path("raw.hfe")));
            good(a->load_image(m.path("raw.hfe")));
            std::vector<uint8_t> actual;
            need(a->read_track(0,0,gap,&actual) && actual==flags && gap==track, "HFE A1 positions");

            // A single and a triple must also survive the state text.
            // Replace the live disk first, so no in-memory marks can help.
            StateWriter writer(8);
            writer.begin_device(a->name, a->type);
            a->save_state(writer);
            writer.end_device();
            good(a->load_image(m.path("a.dsk")));
            EmulatorConfig archived;
            good(archived.load_from_text(writer.text()));
            std::string error;
            StateReader saved(archived.get_device("a"), &sd, nullptr, &error);
            good(a->load_state(saved));
            a->state_restored();
            need(saved.ok() && a->read_track(0,0,gap,&actual) && actual==flags && gap==track,
                 "saved HFE A1 positions");
        }

        // The common HxC writer must respect the buffer bounds even if
        // the first track is longer than the second.
        HXC_MFM_TRACK_INFO tracks[] = {{0,0,3,0},{0,1,1,3}};
        const uint8_t payload[] = {11,22,33,44};
        std::vector<uint8_t> mfm;
        need(encode_mfm_file(mfm,2,1,tracks,payload,4) && mfm.size()==2052 &&
             std::equal(payload,payload+4,mfm.begin()+2048), "MFM track lengths");
        need(!encode_mfm_file(mfm,2,1,tracks,payload,3), "MFM truncated track");

        auto swap_disk = [&]() {
            a->unload();
            good(a->load_image(m.path("b.dsk")));
        };
        cmd({003,0341,002});
        cmd({0106,0,0,0,1,2,037,5});
        restore(save());
        s->set_value(cnt,3);
        cmd({0377}); wait(); result({0,0,0,0,0,2,2});
        for (unsigned delay : {0u,15u,16u}) {
            load(1,95);
            cmd({0105,0,0,0,1,2,037,5});
            s->set_value(data,0377);
            dm->clock(0,delay);
            const auto pending = save();
            swap_disk();
            restore(pending);
            dm->clock(0,4000000);
            result({0x48,0,0,0,0,1,2});
            need(!a->is_modified(), "write across Accept");
        }
        cmd({0115,0,2});
        swap_disk();
        cmd({3,30,0123});
        result({0x48,0,0,0,0,1,2});
        need(!a->is_modified(), "format across swap");

        // Last NDMA byte can commit immediately, without an intervening clock.
        cmd({003,0341,003});
        cmd({0105,0,0,0,1,2,1,5,0377});
        for (unsigned i=0; i<512; ++i) {
            for (int k=0; k<10 && !field("fd_phase",5); ++k) dm->clock(0,field("fd_phase",2));
            need(field("fd_phase",5), "NDMA byte");
            if (i==511) swap_disk();
            s->set_value(data,0x6a);
        }
        result({0x48,0,0,0,0,1,2});
        need(!a->is_modified(), "NDMA into replacement");
        cmd({003,0341,002});
        cmd({0105,0,0});
        s->set_value(sdh,010);
        s->set_value(sdh,022);
        restore(save());
        cmd({0,1,2,037,5,0377});
        result({0x48,0,0,0,0,1,2});
        dm->clock(0,2400000);
        drain();
        cmd({0x0f,0,4});
        dm->clock(0,32000);
        swap_disk();
        restore(save());
        dm->clock(0,200000);
        cmd({8}); result({0x68,1});
        need(field("fd_motion")==1, "lost physical position");
        a->unload();
        m.create("out.dsk", 17);
        need(!a->save_image(m.path("out.dsk")) && fs::file_size(m.dir/"out.dsk")==17,
             "empty save overwrote existing file or reported success");
        fs::remove(m.dir/"out.dsk");
        need(!a->save_image(m.path("out.dsk")) && !fs::exists(m.dir/"out.dsk"), "empty save");
        trace << " NDMA/eject/reset/export";
        message = trace.str();
        return true;
    } catch (const std::exception &e) {
        message = trace.str() + " " + e.what();
        return false;
    }
}
}
