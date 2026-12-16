// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: One bit sound device class

#pragma once

#include "emulator/core.h"
#include "emulator/devices/common/sound.h"

class Speaker: public GenericSound
{
private:
    bool timed = false;
    uint64_t area = 0;
    Interface i_input;
    Interface i_mixer;
    //Lets input through only while every connected bit is 1 (Микроша: PC1)
    Interface i_enable;
    unsigned int mode;
    unsigned int InputWidth;
    unsigned int MixerWidth;
    unsigned int enable_mask = 0;   //connected bits of i_enable, 0 - always enabled
    unsigned int input;

    //Last result of calc_sound_value() and the inputs it came from
    bool cache_valid = false;
    unsigned int cached_input = 0;
    unsigned int cached_mixer = 0;
    int64_t cached_amplitude = 0;
    int16_t cached_value = 0;

    virtual int16_t calc_sound_value() override;

public:
    Speaker(InterfaceManager *im, EmulatorConfigDevice *cd);
    void clock(unsigned counter) override;
    void save_state(StateWriter &w) override;
    emulator::Result load_state(const StateReader &r) override;

    virtual void reset(bool cold) override;
    virtual emulator::Result load_config(SystemData *sd) override;
    virtual void interface_callback(unsigned int callback_id, unsigned int new_value, unsigned int old_value) override;

    std::vector<DeviceFieldInfo> get_device_fields() override;
    bool get_field(const std::string &field, unsigned int from, unsigned int to, DeviceFieldValue &out) override;
};

ComputerDevice * create_speaker(InterfaceManager *im, EmulatorConfigDevice *cd);
