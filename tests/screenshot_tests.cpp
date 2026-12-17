// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Qt screenshot action and render surface resize regressions.

#include <QAction>
#include <QApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QTimer>
#include <future>
#include <iostream>
#include <thread>
#include "mainwindow.h"
#include "emulator/emulator.h"

static bool load(MainWindow &window, const QString &name)
{
    QString path = QFileInfo(name).absoluteFilePath();
    if (!QMetaObject::invokeMethod(&window, "load_config", Qt::DirectConnection,
            Q_ARG(QString, path), Q_ARG(bool, false), Q_ARG(bool, false)) || !window.e->loaded)
        return false;
    while (!window.e->started()) std::this_thread::yield();
    return true;
}

// A new SCREEN pass must have consumed all earlier resize requests.
static bool check(Emulator &e, unsigned width, unsigned height, bool wait)
{
    if (wait) {
        e.request_screenshot("");
        while (e.is_screenshot_pending()) std::this_thread::yield();
    }
    unsigned x, y, w, h;
    const auto pixels = e.grab_screen(&x, &y);
    e.get_screen_size(&w, &h);
    std::cout << (wait ? "after " : "immediate ") << x << "x" << y
              << " bytes " << pixels.size() << std::endl;
    if (x != width || y != height || x != w || y != h || pixels.size() != size_t(x) * y * 4)
        return false;
    if (wait) {
        std::vector<unsigned char> png;
        if (!e.take_screenshot_png(png)) return false;
        const QImage shot = QImage::fromData(png.data(), int(png.size()), "PNG");
        if (shot.size() != QSize(int(x), int(y))) return false;
    }
    return true;
}

static bool menu(MainWindow &window, unsigned width, unsigned height)
{
    auto display = dynamic_cast<GenericDisplay*>(window.e->dm->get_device_by_name("display"));
    auto action = window.findChild<QAction*>("actionScreenshot");
    if (!display || !action) return false;

    // If the action bypasses the lock the dialog opens while held is true.
    // The deadline lets a correctly blocked action proceed.
    std::promise<void> locked, release;
    auto start = locked.get_future(), stop = release.get_future();
    std::atomic<bool> held{false};
    std::thread owner([&] {
        display->lock_surface();
        held = true;
        locked.set_value();
        stop.wait_for(std::chrono::seconds(2));
        held = false;
        display->unlock_surface();
    });
    start.wait();
    bool passed = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] {
        auto dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        timer.stop();
        const bool overlap = held.load();
        std::cout << "dialog while locked: " << overlap << std::endl;
        release.set_value();
        // A lock kept across the modal dialog would deadlock this read.
        passed = !overlap && check(*window.e, width, height, false);
        dialog->reject();
    });
    timer.start(10);
    action->trigger();
    owner.join();
    return passed;
}

static bool exercise(MainWindow &window, const QString &fixture)
{
    if (!load(window, fixture)) return false;
    Emulator &e = *window.e;
    unsigned width, height;
    e.get_screen_size(&width, &height);
    if (!width || !height || !check(e, width, height, true)) return false;
    bool ok = menu(window, width, height);
    e.set_scale(2);
    ok &= check(e, width, height, false) && check(e, width, height, true);
    e.set_ratio(SCREEN_RATIO_SQ);
    ok &= check(e, width, height, false) && check(e, width, height, true);
    e.set_filtering(SCREEN_FILTERING_LINEAR);
    ok &= check(e, width, height, false) && check(e, width, height, true);

    return ok;
}

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    if (argc != 2) return 2;
    MainWindow window;
    const bool ok = exercise(window, app.arguments().at(1));
    window.e->stop_emulation();
    return ok ? 0 : 1;
}
