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
    unsigned int InputWidth = 0;
    unsigned int MixerWidth = 0;
    unsigned int enable_mask = 0;   //connected bits of i_enable, 0 - always enabled
    unsigned int input;

    // One input and up to eight mixer pins, including the all-low case.
    int16_t levels[10] = {};
    void update_levels();
    unsigned high_inputs() const;
    virtual int16_t calc_sound_value() override;

public:
    Speaker(InterfaceManager *im, EmulatorConfigDevice *cd);
    void set_volume(unsigned int volume) override;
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
