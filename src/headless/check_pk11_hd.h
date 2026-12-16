// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: D62 register, physical track, timing and combined D59 IRQ checks.

#pragma once

#include "headless/check_pk11_storage.h"
#include "emulator/devices/common/hdd_unit.h"
#include <filesystem>
#include <fstream>
#include <array>

namespace pk11_hd_checks {
using pk11_io_checks::good;
using pk11_io_checks::need;
namespace fs = std::filesystem;

struct Blank {
    fs::path path;
    Blank() {
        const auto dir = fs::temp_directory_path() / ("ecat3-d62-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        need(fs::create_directory(dir), "temporary MFM directory");
        path = dir/"new.p11hd";
        std::ofstream f(path, std::ios::binary);
        f.seekp(22671360 + 2460*512);
        f.write("ECATMF01\x67\x02\x04",11);
        f.seekp(22671360 + 2461*512 - 1);
        f.put(0);
        need(f.good(), "new ST-225");
    }
    ~Blank() {
        std::error_code ec;
        fs::remove(path, ec);
        fs::remove(path.parent_path(), ec);
    }
};

inline bool check(std::string &message)
{
    std::ostringstream trace;
    try {
        Blank blank;
        EmulatorConfig config;
        std::string cfg =
            "system { radix = 8 }\n"
            "cpu : 1801vm2 { clock = _8000000\n stopped = 1 }\n"
            "s : pk11-storage { fdc = fdc\n hdc = hdc }\n"
            "fdc : upd765 { drives = a|b }\n"
            "hdc : wd1010 { drive = h }\n"
            "h : hdd-unit {}\n"
            "mapper : memory-mapper { @memory[&161040-&161057] = s\n"
            "@memory[&161070-&161077] = s[&30] }\n";
        for (auto name : {"a", "b"})
            cfg += std::string(name) + " : fdd { mode = mfm_ibm\n sides = 2\n tracks = _80\n"
                "sectors = _10\n sector_size = _512\n strict_mfm = 1\n selector_value = 0\n files = DSK }\n";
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
        auto *h = dynamic_cast<HddUnit*>(dm->get_device_by_name("h"));
        need(s && h, "D62 fixture");
        auto mount = [&]() { need(h->attach_file(blank.path.generic_string(), true), "attach"); };
        auto field = [&](const char *name, unsigned i = 0) {
            DeviceFieldValue out;
            need(s->get_field(name,0,0,out), name);
            return out.values.at(i);
        };
        auto save = [&]() { return pk11_storage_checks::save_controllers(*dm); };
        auto restore = [&](const std::string &text) {
            pk11_storage_checks::restore_controllers(*dm, sd, text);
        };
        enum { Buf=0, Err=2, Count=4, ID=6, Lo=010, Hi=012, SDH=014, CSR=016, FD=032, Page=036 };
        auto setup = [&](unsigned c, unsigned head, unsigned id, unsigned n, unsigned size = 040) {
            s->set_value(Err,100);
            s->set_value(Count,n);
            s->set_value(ID,id);
            s->set_value(Lo,c);
            s->set_value(Hi,c>>8);
            s->set_value(SDH,size|010|head);
        };
        auto start = [&](unsigned cmd, unsigned page) {
            s->set_value(Page,page&3);
            s->set_value(CSR,cmd);
            need((s->get_direct(CSR)&0202)==0202 && !field("irq_hd"), "command start");
        };
        auto ack = [&](unsigned error = 0) {
            const unsigned status = s->get_direct_word(CSR);
            if ((status & 0203) != unsigned(error!=0) || s->get_direct(Err)!=error || !field("irq_hd")) {
                trace << " cmd=" << std::oct << field("hd_cmd") << " csr=" << status
                      << " err=" << s->get_direct(Err) << " expected=" << error;
                throw std::runtime_error("completion");
            }
            need(status==s->get_value_word(CSR+1) && !field("irq_hd"), "CSR acknowledge");
            return status;
        };
        auto wait = [&]() {
            unsigned elapsed = 0;
            for (unsigned i=0; field("hd_phase"); ++i) {
                need(i<5000, "HD timeout");
                const unsigned clocks = (field("hd_phase",1)+14)/15;
                elapsed += clocks;
                dm->clock(0, clocks);
            }
            return elapsed;
        };
        auto fill = [&](unsigned page, const std::vector<uint8_t> &bytes) {
            s->get_value(SDH);
            s->set_value(Page,page);
            for (auto v : bytes) s->set_value(Buf,v);
        };
        auto check_data = [&](unsigned page, const std::vector<uint8_t> &bytes) {
            s->set_value(Page,page);
            for (auto v : bytes) need(s->get_value(Buf)==v, "SRAM data");
        };
        auto format = [&](const std::vector<uint8_t> &pairs) {
            std::vector<uint8_t> table = pairs;
            table.resize(512);
            fill(3,table);
            start(0120,2);
            wait();
            ack();
        };
        auto pattern = [](unsigned n, unsigned seed) {
            std::vector<uint8_t> data(n);
            for (unsigned i=0; i<n; ++i) data[i] = uint8_t(i*13 + i/256 + seed);
            return data;
        };

        setup(0,0,255,1);
        start(020,0);
        need(wait()==128 && ack(2)==1, "offline RESTORE");
        start(040,0);
        wait(); ack(4);
        mount();
        need(s->get_direct(CSR)==0121, "ready after attach");
        start(020,0);
        need(wait()==8128, "track 0 settle");
        ack();
        start(041,0);
        need(wait()==133462, "T search");
        ack(020);
        start(040,0);
        need(wait()==400128, "retry search");
        ack(020);
        setup(2,0,0,1);
        start(0161,0);
        dm->clock(0, 4127);
        need(!field("hd_motion"), "early STEP");
        dm->clock(0, 1);
        need(field("hd_motion")==1 && wait()==12000, "rate 1");
        ack();
        start(020,0);
        need(wait()==8688 && !s->get_direct(Lo), "rate 0");
        ack();
        trace << "RESTORE 8688, timeout 133462/400128";

        // Format a standard first track, independent of any guest table.
        std::vector<uint8_t> marks(36);
        for (unsigned i=0; i<18; ++i) marks[2*i+1] = uint8_t(i ? i : 255);
        setup(0,0,16,18);
        format(marks);
        setup(0,0,255,1);
        start(040,3); wait(); ack();
        check_data(3,std::vector<uint8_t>(512)); // no signature
        auto data = pattern(512,11);
        data[510]=0x2e;
        data[511]=0xa6; // wrong signature is still an ordinary sector
        fill(3,data);
        start(060,2); wait(); ack();
        h->detach(); mount();
        start(040,3); wait(); ack(); check_data(3,data);
        uint8_t raw[512];
        need(h->read_block(0,raw) && std::equal(data.begin(),data.end(),raw), "ID 377 position");
        setup(0,0,0,1);
        start(041,0); wait(); ack(020);
        trace << ", 377 at 0";

        // 18 slots per track. An ID is not a slot number. Test both
        // ends of every band in appendix B8.5 using independently
        // specified first and last file offsets (blocks).
        struct Band { unsigned c, nc, head, nh, base, first, last; };
        const Band bands[] = {
            {0,36,0,4,0,1,2591}, {36,18,0,4,32,2592,3887},
            {54,72,0,4,64,3888,9071}, {126,18,0,4,96,9072,10367},
            {144,200,0,2,128,10368,24731}, {144,200,2,2,160,10404,24767},
            {344,271,0,2,192,24768,44243}, {344,271,2,2,224,24804,44279}
        };
        for (auto b : bands) for (bool last : {false,true}) {
            const unsigned l = last ? b.nc*b.nh*18-1 : unsigned(!b.c);
            const unsigned c = b.c+l/18/b.nh, head = b.head+l/18%b.nh, id = b.base+l%18;
            if (c || head) {
                for (unsigned i=0; i<18; ++i) marks[2*i+1]=uint8_t(b.base+i);
                setup(c,head,16,18);
                format(marks);
            }
            data = pattern(512,id);
            setup(c,head,id,1);
            fill(3,data); start(064,2); wait(); ack();
            need(h->read_block(last ? b.last : b.first,raw) &&
                 std::equal(data.begin(),data.end(),raw), "physical sector offset");
            start(040,3); wait(); ack(); check_data(3,data);
            if (!last) trace << " " << c << "/" << head << "/" << id;
        }
        setup(614,3,241,2);
        start(045,2); wait(); ack(020);
        need(field("hd_phase",5)==512 && s->get_direct(Count)==1, "last track overflow");
        setup(615,0,0,1);
        start(041,0); wait(); ack(020);
        setup(0,4,255,1);
        start(041,0); wait(); ack(020);

        setup(0,1,255,18);
        fill(3,pattern(512,1));
        start(0120,2); wait(); ack(4);
        setup(0,1,16,6);
        format({0,37, 0,39, 0,41, 0,38, 0,40, 1,42});
        h->detach(); mount();
        setup(0,1,42,1);
        start(0101,0); wait(); ack(0200);
        need(h->read_block(44281,raw), "second track record");
        raw[256] = 0100;
        raw[257] = 1;
        raw[258] = 020;
        need(h->write_block(44281,raw), "temporary CRC faults");
        setup(0,1,37,1);
        start(0100,0); need(wait()>266666, "SCAN retries"); ack(0100);
        start(0101,0); need(wait()<150000, "SCAN T"); ack(0100);
        setup(0,1,39,1);
        start(041,0); wait(); ack(1);
        setup(0,1,41,1);
        start(041,0); wait(); ack(020);
        raw[258] = 0;
        need(h->write_block(44281,raw), "repair ID CRC");
        setup(0,1,5,1); // same low five bits as 37
        start(041,0); wait(); ack(020);
        for (unsigned n=1; n<=4; ++n) {
            data = pattern(n*512,n);
            setup(0,1,37,n);
            fill(4-n,data);
            start(064,3-n);
            wait(); ack();
            need(!s->get_direct(Count) && s->get_direct(ID)==36+n, "write progression");
            need(h->read_block(18+(n==2 ? 3 : n==4 ? 4 : n/2),raw) &&
                 std::equal(data.end()-512,data.end(),raw), "interleave");
            fill(4-n,std::vector<uint8_t>(n*512));
            s->set_value(Count,n);
            s->set_value(ID,37);
            start(044,4-n);
            dm->clock(0, 1000000);
            need(ack()==0130 && !s->get_direct(Count) && !field("buffer_pos"), "read progression");
            check_data(4-n,data);
            need(!field("tc") && !(s->get_direct(CSR)&010), "HD TC/DRQ");
        }
        setup(0,1,37,0);
        start(044,0); wait(); ack(4);
        need(s->get_direct(Count)==252 && field("hd_phase",5)==2048, "256 sectors and SRAM end");
        setup(0,1,41,2);
        start(044,2); wait(); ack(0200);
        need(s->get_direct(Count)==1 && field("hd_phase",5)==512, "partial error");
        setup(0,1,37,1);
        const auto before = field("transfers",3);
        start(0100,0); wait(); ack();
        need(field("transfers",3)==before, "SCAN touched D61");

        // Angle zero, slot zero. 25 byte times after ID for first byte.
        dm->reset_devices(true);
        setup(0,1,37,1);
        start(050,3);
        s->set_value(CSR,020);
        s->set_value(ID,42);
        dm->clock(0, 133653);
        need(!field("transfers",3) && (s->get_direct(CSR)&010), "early read");
        dm->clock(0, 1);
        need(field("transfers",3)==1 && field("hd_counts",6)==2, "first /BCS or busy writes");
        const auto state = save();
        dm->clock(0, 6540);
        need(field("transfers",3)==511 && !field("irq_hd"), "early IRQ");
        dm->clock(0, 1);
        need(field("irq_hd") && s->get_value(CSR)==0332 && !field("irq_hd"), "I data IRQ");
        dm->clock(0, 101);
        need(!field("irq_hd"), "early I");
        dm->clock(0, 1);
        need(ack()==0130, "I completion");
        const auto done = save();
        restore(state);
        for (unsigned i=0; i<6643; ++i) dm->clock(0, 1);
        ack();
        need(save()==done, "byte split replay");
        trace << ", CLC 133654/140195/140297";

        for (unsigned code : {0u,2u,3u}) {
            const unsigned bytes = code==0 ? 256 : code==2 ? 1024 : 128;
            setup(1,1,16,4,code<<5);
            format({0,1,0,2,0,3,0,4});
            setup(1,1,1,2,code<<5);
            data=pattern(2*bytes,code);
            fill(0,data);
            start(064,3); wait(); ack();
            setup(1,1,2,1,code<<5);
            fill(0,pattern(bytes,71));
            start(060,3); wait(); ack();
            setup(1,1,1,1,code<<5);
            start(040,0); wait(); ack();
            data.resize(bytes);
            check_data(0,data);
            if (bytes==1024) {
                start(040,3); wait(); ack(4);
                need(field("buffer_pos")==1536, "overrun");
            }
        }

        setup(0,0,255,1);
        h->hdd_image().set_write_protect(true);
        start(060,2); wait(); need((ack(4)&040)!=0, "WP");
        h->hdd_image().set_write_protect(false);
        fill(3,pattern(512,13));
        start(060,2);
        while (!field("hd_phase",3) && field("hd_phase")) dm->clock(0, (field("hd_phase",1)+14)/15);
        need(field("hd_phase",3)==1, "write first byte");
        const auto writes=h->writes();
        h->detach(); mount();
        restore(save());
        dm->clock(0, 1000000); ack(4);
        need(h->writes()==writes, "write into replacement");
        // Real Recalibrate/SIS and D62. No second edge on partial ack.
        s->set_value(SDH,0);
        for (unsigned v : {7,0}) { s->set_value(FD,v); dm->clock(0, 16); }
        dm->clock(0, 500000);
        need(field("irq_fd"), "D59 request");
        setup(0,0,255,1);
        start(040,3); wait();
        need(field("irq_fd") && field("irq_hd"), "both pending");
        ack();
        need(field("ir1") && field("irq_fd"), "partial ack");
        s->set_value(FD,8); dm->clock(0, 16);
        s->get_value(FD); s->get_value(FD);
        need(!field("ir1") && !field("unsupported"), "SIS/unsupported");
        s->set_value(SDH,0);
        restore(save()); // previous sector was longer than the new SDH size
        const auto angle = field("hd_motion",1);
        dm->clock(0, 800000000);
        need(field("hd_motion",1)==angle, "6000 turns drift");
        trace << ", FD+HD, SRAM 1..4, 128..1024, WP, remount";
        message=trace.str();
        return true;
    } catch (const std::exception &e) {
        message=trace.str()+" "+e.what();
        return false;
    }
}
}
