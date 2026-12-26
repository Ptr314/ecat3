// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Debug window of the СМК-512 memory board, header

#pragma once

#include "dialogs/genericdbgwnd.h"
#include "emulator/emulator.h"
#include "emulator/devices/specific/smk512.h"

class QComboBox;
class QLabel;
class QSpinBox;
class QTreeWidget;
class QTimer;
class QVBoxLayout;
class MemoryPanel;
struct MemorySource;

//The window 0100000-0177777 of the СМК-512 as the processor sees it now, as it
//would see it in another mode and page, or one 32 KB page of the board.
//The window only looks: the board's mode stays as the machine set it
class SMKWindow : public GenericDbgWnd
{
    Q_OBJECT
public:
    SMKWindow(QWidget *parent, Emulator * e, SMK512 * d);
    ~SMKWindow() override;

public slots:
    void update_view() override;

private:
    enum View { VIEW_NOW = 0, VIEW_MODE = 1, VIEW_PAGE = 2 };

    Emulator * e;
    SMK512 * d;
    CPU * m_cpu;
    int m_base;

    QComboBox * m_view;
    QComboBox * m_mode;
    QSpinBox * m_page;
    QLabel * m_register;
    QTreeWidget * m_layout;
    QVBoxLayout * m_dump_box;
    MemoryPanel * m_panel;
    QTimer * m_save_timer;      //the choice goes to the ini a second after the last change

    unsigned int m_latched;     //the board's register at the last read
    SMK512::Layout m_current;
    bool m_read_off;

    //The mode and page chosen by hand: the selectors show the board's own in
    //the view of the window now, and get these back when it is left
    SMK512::Layout m_selected;

    QString describe(unsigned int mode, unsigned int offset, int src) const;
    QString segment_text(unsigned int src) const;
    QString cell_text(int src, unsigned int at) const;
    QString board_text(unsigned int mode, unsigned int offset, int src) const;
    MemorySource source_now();
    MemorySource source_mode(SMK512::Layout layout);
    MemorySource source_page(unsigned int page);
    void read_board();
    void show_register();
    void show_selection(const SMK512::Layout &layout);
    void load_choice();
    void save_choice();
    void write_choice();
    void show_layout();
    void rebuild();
};

GenericDbgWnd * CreateSMKWindow(QWidget *parent, Emulator * e, ComputerDevice * d);
