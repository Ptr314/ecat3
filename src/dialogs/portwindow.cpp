// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2025 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Port debug window, source

#include <QTimer>

#include "portwindow.h"
#include "ui_portwindow.h"

#include "emulator/devices/common/register.h"
#include "dialogs/numfmt.h"

PortWindow::PortWindow(QWidget *parent) :
    GenericDbgWnd(parent),
    ui(new Ui::PortWindow)
{
    ui->setupUi(this);
}

PortWindow::PortWindow(QWidget *parent, Emulator * e, ComputerDevice * d):
    PortWindow(parent)
{
    this->e = e;
    this->d = d;
    setWindowTitle(QString::fromStdString(d->name + " : " + d->type));

    timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &PortWindow::update);
    timer->start(100);
}

PortWindow::~PortWindow()
{
    delete ui;
}

void PortWindow::update()
{
    auto port = dynamic_cast<Port*>(d);
    auto reg = dynamic_cast<Register*>(d);
    if (!port && !reg) return;

    unsigned v;
    int base;
    e->invoke([&]() {
        v = port ? port->get_direct(0) : (reg->get_value() & 0xFF);
        base = view_base(d);
    });

    ui->binaryEdit->setText(QString("%1").arg(v, 8, 2, QChar('0')));
    ui->hexEdit->setText(fmt_num(v, base, cell_digits(base, false)));
}

GenericDbgWnd * CreatePortWindow(QWidget *parent, Emulator * e, ComputerDevice * d)
{
    return new PortWindow(parent, e, d);
}
