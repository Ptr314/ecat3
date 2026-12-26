// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Debug window of the СМК-512 memory board

#include "smkwindow.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSpinBox>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "dialogs/numfmt.h"
#include "dialogs/debugger/memorywindow.h"
#include "dialogs/debugger/memoryview.h"

static const unsigned int WINDOW = 0100000;     //the board's window, 0100000-0177777
static const unsigned int PAGE_SIZE = SMK512::SEGMENTS_PER_PAGE * BKMemory::SEGMENT_BYTES;

//The modes in the order of their codes, bits 4-6 of the register
static const char * const MODE_NAMES[8] = { "Hlt11", "All", "RAM11", "Std10", "Hlt10", "RAM10", "Std11", "SYS" };

SMKWindow::SMKWindow(QWidget *parent, Emulator * e, SMK512 * d):
    GenericDbgWnd(parent),
    e(e),
    d(d),
    m_panel(nullptr),
    m_latched(0),
    m_read_off(false),
    m_selected{7, 0}
{
    m_cpu = dynamic_cast<CPU*>(e->dm->get_device_by_name("cpu", false));
    m_base = view_base(d);

    setWindowTitle(QString::fromStdString(d->name + " : " + d->type));
    setWindowFlags(windowFlags() | Qt::WindowMinMaxButtonsHint);
    resize(960, 520);

    QHBoxLayout * layout = new QHBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);

    QWidget * left = new QWidget(this);
    left->setFixedWidth(300);
    QVBoxLayout * left_box = new QVBoxLayout(left);
    left_box->setContentsMargins(4, 4, 4, 4);
    QFormLayout * form = new QFormLayout();

    m_view = new QComboBox(left);
    m_view->setObjectName("view");
    m_view->addItem(tr("Window now"));
    m_view->addItem(tr("Window in a mode"));
    m_view->addItem(tr("Page of the board"));
    form->addRow(tr("View:"), m_view);

    m_mode = new QComboBox(left);
    m_mode->setObjectName("mode");
    for (unsigned int m = 0; m < 8; m++)
        m_mode->addItem(fmt_num(m << SMK512::MODE_SHIFT, m_base, 3) + " " + MODE_NAMES[m]);
    form->addRow(tr("Mode:"), m_mode);

    m_page = new QSpinBox(left);
    m_page->setRange(0, 15);
    m_page->setDisplayIntegerBase(m_base);
    form->addRow(tr("Page:"), m_page);
    left_box->addLayout(form);

    m_register = new QLabel(left);
    left_box->addWidget(m_register);

    m_layout = new QTreeWidget(left);
    m_layout->setColumnCount(2);
    m_layout->setHeaderLabels(QStringList() << tr("Address") << tr("Contents"));
    m_layout->setRootIsDecorated(false);
    m_layout->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    //A segment clicked or chosen with Enter is brought to the top of the dump
    auto show_segment = [this](QTreeWidgetItem * item) {
        if (item != nullptr && m_panel != nullptr) m_panel->view()->go_to(item->data(0, Qt::UserRole).toUInt());
    };
    connect(m_layout, &QTreeWidget::itemClicked, this, show_segment);
    connect(m_layout, &QTreeWidget::itemActivated, this, show_segment);
    left_box->addWidget(m_layout, 1);
    layout->addWidget(left);

    m_dump_box = new QVBoxLayout();
    layout->addLayout(m_dump_box, 1);

    m_save_timer = new QTimer(this);
    m_save_timer->setSingleShot(true);
    m_save_timer->setInterval(1000);
    connect(m_save_timer, &QTimer::timeout, this, &SMKWindow::write_choice);
    load_choice();
    read_board();
    show_register();
    rebuild();

    connect(m_view, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this, [this]() {
        save_choice();
        rebuild();
    });
    connect(m_mode, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index < 0) return;
        m_selected.mode = index;
        save_choice();
        rebuild();
    });
    connect(m_page, static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged), this, [this](int page) {
        m_selected.page = page;
        save_choice();
        rebuild();
    });

    //The machine runs meanwhile: what it writes and how it switches show up,
    //while there is a window to show it in
    QTimer * timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this]() {
        if (isVisible() && !isMinimized()) update_view();
    });
    timer->start(500);
}

SMKWindow::~SMKWindow()
{
    if (m_save_timer->isActive()) write_choice();
}

// What the processor reads at an offset of the board window.
QString SMKWindow::describe(unsigned int mode, unsigned int offset, int src) const
{
    if (src == BKMemory::ROM) return tr("ROM of the board");
    if (src == BKMemory::NONE) {
        //Above 0177000 the machine answers with its registers, each at its own
        //address; a segment is shown by the device the board leaves it to
        if (offset >= SMK512::OFF_HIGH)
            return d->machine_disabled(mode, 7) ? tr("no answer") : tr("registers of the machine");
        AddressableDevice * owner = d->machine_device(mode, offset);
        return (owner == nullptr) ? tr("no answer") : tr("machine: %1").arg(QString::fromStdString(owner->name));
    }
    return segment_text(src);
}

QString SMKWindow::segment_text(unsigned int src) const
{
    return tr("page %1, segment %2").arg(src / SMK512::SEGMENTS_PER_PAGE, 0, m_base)
                                    .arg(src % SMK512::SEGMENTS_PER_PAGE);
}

QString SMKWindow::cell_text(int src, unsigned int at) const
{
    Memory * memory = src == BKMemory::ROM ? d->board_rom() : d->board_ram();
    QString text = QString::fromStdString(memory->name) + " + " + fmt_num(at, m_base, addr_digits(at, m_base));
    if (src >= 0) text += " (" + segment_text(src) + ")";
    return text;
}

QString SMKWindow::board_text(unsigned int mode, unsigned int offset, int src) const
{
    if (src == BKMemory::NONE) return describe(mode, offset, src);
    return cell_text(src, BKMemory::address(src == BKMemory::ROM ? 0 : src, offset));
}

//What the processor sees: the board, the memory of the machine and its registers
MemorySource SMKWindow::source_now()
{
    MemorySource s;
    s.title = QString::fromStdString(d->name);
    s.size = PAGE_SIZE;
    s.base = m_base;
    s.origin = WINDOW;
    if (m_cpu == nullptr) {
        s.read = [](unsigned int) { return 0xFFu; };
        return s;
    }
    const MemorySource c = memory_of_cpu(m_cpu);
    s.read = [c](unsigned int a) { return c.read(WINDOW + a); };
    s.write = [c](unsigned int a, unsigned int v) { c.write(WINDOW + a, v); };
    s.writable = [c](unsigned int a) { return c.writable(WINDOW + a); };
    //The register is taken when asked: the dump of this view stays while the
    //board switches, only the owner of a cell changes
    MemoryMapper * mm = m_cpu->mm;
    const int base = m_base;
    s.owner = [this, mm, base](unsigned int a) -> QString {
        const int src = m_current.source(a, MODE_R);
        if (src != BKMemory::NONE || mm == nullptr) return board_text(m_current.mode, a, src);
        unsigned int offset = 0;
        AddressableDevice * owner = mm->peek_owner(WINDOW + a, offset);
        if (owner == nullptr) return tr("nothing");
        return QString::fromStdString(owner->name) + " + " + fmt_num(offset, base, addr_digits(offset, base));
    };
    return s;
}

//The board's part of the window in another mode and page. The memory of the
//machine under the board is not reached there: the mapper answers for the mode
//set now, so those cells read FF
MemorySource SMKWindow::source_mode(SMK512::Layout layout)
{
    MemorySource s;
    s.title = QString::fromStdString(d->name);
    s.size = PAGE_SIZE;
    s.base = m_base;
    s.origin = WINDOW;
    Memory * ram = d->board_ram();
    Memory * rom = d->board_rom();
    s.read = [layout, ram, rom](unsigned int a) -> unsigned int {
        const int src = layout.source(a, MODE_R);
        if (src == BKMemory::NONE) return 0xFF;
        if (src == BKMemory::ROM) return rom->get_direct(BKMemory::address(0, a)) & 0xFF;
        return ram->get_direct(BKMemory::address(src, a)) & 0xFF;
    };
    // Edit the displayed cell, even if a bus write would select a different segment.
    s.writable = [layout](unsigned int a) { return layout.source(a, MODE_R) >= 0; };
    s.write = [layout, ram](unsigned int a, unsigned int v) {
        const int src = layout.source(a, MODE_R);
        if (src >= 0) ram->set_value(BKMemory::address(src, a), v & 0xFF, true);
    };
    s.owner = [this, layout](unsigned int a) {
        return board_text(layout.mode, a, layout.source(a, MODE_R));
    };
    return s;
}

//One 32 KB page of the board's RAM
MemorySource SMKWindow::source_page(unsigned int page)
{
    MemorySource s;
    s.title = QString::fromStdString(d->name);
    s.size = PAGE_SIZE;
    s.base = m_base;
    Memory * ram = d->board_ram();
    const unsigned int from = page * PAGE_SIZE;
    s.read = [ram, from](unsigned int a) { return ram->get_direct(from + a) & 0xFF; };
    s.writable = [](unsigned int) { return true; };
    s.write = [ram, from](unsigned int a, unsigned int v) { ram->set_value(from + a, v & 0xFF, true); };
    s.owner = [this, from](unsigned int a) {
        const unsigned int at = from + a;
        return cell_text(at / BKMemory::SEGMENT_BYTES, at);
    };
    return s;
}

//The register as the board latched it, read where the board lives
void SMKWindow::read_board()
{
    SMK512 * smk = d;
    unsigned int value = 0;
    SMK512::Layout layout{};
    bool off = false;
    e->invoke([smk, &value, &layout, &off]() {
        value = smk->latched();
        layout = smk->layout();
        off = smk->read_off();
    });
    m_latched = value;
    m_current = layout;
    m_read_off = off;
}

void SMKWindow::show_register()
{
    QString s = tr("0177130: %1").arg(fmt_num(m_latched, m_base, (m_base == 8) ? 6 : 4));
    if (m_read_off) s += "  " + tr("reading off");
    m_register->setText(s);
}

//The selectors follow the board in the view of the window now
void SMKWindow::show_selection(const SMK512::Layout &layout)
{
    const bool now = m_view->currentIndex() == VIEW_NOW;
    m_mode->setEnabled(m_view->currentIndex() == VIEW_MODE);
    m_page->setEnabled(!now);
    m_mode->blockSignals(true);
    m_page->blockSignals(true);
    m_mode->setCurrentIndex(layout.mode);
    m_page->setValue(layout.page);
    m_mode->blockSignals(false);
    m_page->blockSignals(false);
}

//The view, mode and page are kept between runs in [SMK512] of the ini
static int setup_int(Emulator * e, const char * key, int def, int max)
{
    bool ok = false;
    const int v = QString::fromStdString(e->read_setup("SMK512", key, "")).toInt(&ok);
    return (ok && v >= 0 && v <= max) ? v : def;
}

void SMKWindow::load_choice()
{
    m_selected.mode = setup_int(e, "mode", 7, 7);
    m_selected.page = setup_int(e, "page", 0, 15);
    m_view->blockSignals(true);
    m_view->setCurrentIndex(setup_int(e, "view", VIEW_NOW, VIEW_PAGE));
    m_view->blockSignals(false);
}

//Every ini write saves the whole file: a page stepped with the wheel would
//write it three times a step
void SMKWindow::save_choice()
{
    m_save_timer->start();
}

void SMKWindow::write_choice()
{
    e->write_setup("SMK512", "view", std::to_string(m_view->currentIndex()));
    e->write_setup("SMK512", "mode", std::to_string(m_selected.mode));
    e->write_setup("SMK512", "page", std::to_string(m_selected.page));
}

//The list of segments for the selection
void SMKWindow::show_layout()
{
    const int view = m_view->currentIndex();
    const SMK512::Layout &layout = (view == VIEW_NOW) ? m_current : m_selected;
    show_selection(layout);

    m_layout->clear();
    if (view == VIEW_PAGE) {
        for (unsigned int s = 0; s < SMK512::SEGMENTS_PER_PAGE; s++) {
            const unsigned int offset = s * BKMemory::SEGMENT_BYTES;
            const unsigned int a = layout.page * PAGE_SIZE + offset;
            QTreeWidgetItem * item = new QTreeWidgetItem(m_layout);
            item->setText(0, fmt_num(offset, m_base, addr_digits(0, m_base)));
            item->setText(1, QString::fromStdString(d->board_ram()->name) + " + " + fmt_num(a, m_base, addr_digits(a, m_base)));
            item->setData(0, Qt::UserRole, offset);
        }
    } else {
        for (unsigned int s = 0; s <= SMK512::SEGMENTS_PER_PAGE; s++) {
            const unsigned int offset = (s < SMK512::SEGMENTS_PER_PAGE) ? s * BKMemory::SEGMENT_BYTES : SMK512::OFF_HIGH;
            QTreeWidgetItem * item = new QTreeWidgetItem(m_layout);
            item->setText(0, fmt_num(WINDOW + offset, m_base, addr_digits(0, m_base)));
            item->setText(1, describe(layout.mode, offset, layout.source(offset, MODE_R)));
            item->setData(0, Qt::UserRole, offset);
        }
    }
}

//The layout and the dump for the selection; the cursor stays where it was.
//Only a choice in the window comes here: the panel goes away under the
//handlers of its own view otherwise (an edit in the dump updates every window)
void SMKWindow::rebuild()
{
    show_layout();
    const int view = m_view->currentIndex();

    unsigned int cursor = 0;
    if (m_panel != nullptr) {
        cursor = m_panel->view()->cursor();
        delete m_panel;
    }
    MemorySource src;
    if (view == VIEW_NOW) src = source_now();
    else if (view == VIEW_MODE) src = source_mode(m_selected);
    else src = source_page(m_selected.page);
    m_panel = new MemoryPanel(e, src, this);
    m_dump_box->addWidget(m_panel);
    connect(m_panel->view(), &MemoryView::memory_changed, this, [this]() { emit data_changed(this); });
    m_panel->view()->go_to(cursor);
}

void SMKWindow::update_view()
{
    const unsigned int was = m_latched;
    read_board();
    show_register();
    if (m_view->currentIndex() == VIEW_NOW && m_latched != was) show_layout();
    if (m_panel != nullptr) m_panel->refresh();
}

GenericDbgWnd * CreateSMKWindow(QWidget *parent, Emulator * e, ComputerDevice * d)
{
    if (SMK512 * smk = dynamic_cast<SMK512*>(d)) return new SMKWindow(parent, e, smk);
    return CreateMemoryWindow(parent, e, d);
}
