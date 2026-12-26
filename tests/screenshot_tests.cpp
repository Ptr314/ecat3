// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Qt screenshot, render surface resize, disk autosave and debug window regressions.

#include <QAction>
#include <QApplication>
#include <QByteArrayView>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <future>
#include <iostream>
#include <thread>
#include "mainwindow.h"
#include "dialogs/genericdbgwnd.h"
#include "dialogs/i8255window.h"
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
static bool check(Emulator &e, unsigned width, unsigned height, bool wait,
                  QByteArrayView reference = {})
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
        if (!reference.isEmpty()) {
            const QByteArrayView raw(pixels.data(), pixels.size());
            const auto rgba = shot.convertToFormat(QImage::Format_RGBA8888);
            const QByteArrayView decoded(rgba.constBits(), rgba.sizeInBytes());
            if (raw != reference || decoded != reference) {
                std::cerr << "Snapshot RGBA mismatch, grab_screen=" << (raw != reference)
                          << " SCREEN=" << (decoded != reference) << std::endl;
                return false;
            }
        }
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

static bool exercise(MainWindow &window, const QString &fixture, const QByteArray &reference)
{
    if (!load(window, fixture)) return false;
    Emulator &e = *window.e;
    unsigned width, height;
    e.get_screen_size(&width, &height);
    if (!width || !height || !check(e, width, height, true, reference)) return false;
    bool ok = menu(window, width, height);
    auto resized = [&] {
        return check(e, width, height, false) && check(e, width, height, true, reference);
    };
    e.set_scale(2);
    ok &= resized();
    e.set_ratio(SCREEN_RATIO_SQ);
    ok &= resized();
    e.set_filtering(SCREEN_FILTERING_LINEAR);
    ok &= resized();

    return ok;
}

// A queued refresh cannot finish until the emulation thread leaves this call.
// An idle autosave tick, on the other hand, must finish while it is held.
static bool check_tick(Emulator &e, const std::function<bool()> &tick, bool must_wait)
{
    std::promise<void> entered, release;
    auto start = entered.get_future(), stop = release.get_future();
    std::atomic<bool> timeout{false};
    std::thread owner([&] {
        e.invoke([&] {
            entered.set_value();
            timeout = stop.wait_for(std::chrono::milliseconds(must_wait ? 250 : 2000))
                == std::future_status::timeout;
        });
    });
    start.wait();
    const bool ok = tick();
    release.set_value();
    owner.join();
    return ok && timeout == must_wait;
}

static bool diagnostic_windows(MainWindow &window, const QString &fixture, const QString &next)
{
    if (!load(window, fixture)) return false;
    auto &e = *window.e;
    auto chip = dynamic_cast<I8255*>(e.dm->get_device_by_name("ppi", false));
    auto address = dynamic_cast<PortAddress*>(e.dm->get_device_by_name("addr", false));
    if (!chip || !address) return false;
    auto open = [&](const char *name) -> QPointer<GenericDbgWnd> {
        unsigned index = e.dm->get_device_index(name);
        if (!QMetaObject::invokeMethod(&window, "onDeviceMenuCalled", Qt::DirectConnection,
                                      Q_ARG(unsigned int, index))) return nullptr;
        for (auto w : window.findChildren<GenericDbgWnd*>())
            if (w->property("ecat_device").toString() == name) return w;
        return nullptr;
    };
    auto ppi = open("ppi"), port = open("wide"), addr = open("addr"), reg = open("latch");
    auto tick = [](GenericDbgWnd *w) {
        auto timer = w->findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
        return timer && timer->isActive() &&
               QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
    };
    bool ok = true;
    e.invoke([&] { e.debug_run(false); });
    for (auto w : {ppi, port, addr, reg}) {
        if (!w) return false;
        const bool queued = check_tick(e, [&] { return tick(w); }, true);
        std::cout << w->windowTitle().toStdString() << " queued: " << queued << std::endl;
        ok &= queued;
    }
    auto shows = [](GenericDbgWnd *w, const char *field, const char *expected) {
        auto edit = w->findChild<QLineEdit*>(field);
        if (edit && edit->text() == expected) return true;
        std::cerr << w->windowTitle().toStdString() << " " << field << " expected " << expected
                  << ", got " << (edit ? edit->text().toStdString() : "no field") << std::endl;
        return false;
    };
    auto mode = ppi->findChild<QLabel*>("modeA");
    if (!mode) return false;
    // Octal fixture. A bus read would give zero on the wide port and clear addr.
    ok &= shows(ppi, "hexA", "245") && shows(ppi, "hexB", "074") &&
          shows(ppi, "hexC", "264") && shows(ppi, "hexD", "233") &&
          shows(ppi, "binCH", "1011") && shows(ppi, "binCL", "0100") &&
          shows(port, "hexEdit", "11064") && shows(addr, "hexEdit", "132") &&
          shows(reg, "hexEdit", "303");
    e.invoke([&] {
        e.debug_pause();
        ok &= address->get_direct(0) == 0x5A;
        chip->set_value(3, 0x80);
        chip->set_value(0, 0x42);
    });
    ok &= tick(ppi) && shows(ppi, "hexA", "102") && shows(ppi, "hexD", "200") &&
          mode->text() == I8255Window::tr("Output");
    e.reset(false);
    ok &= tick(ppi) && shows(ppi, "hexA", "245") && shows(ppi, "hexD", "233") &&
          mode->text() == I8255Window::tr("Input");
    ok &= tick(addr) && shows(addr, "hexEdit", "132");
    if (!reg->close()) return false;
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return ok && !reg && load(window, next) && !ppi && !port && !addr;
}

// Exercise the real window actions on disposable, machine-independent media.
// A command-line script disables autosave and cannot cover these paths.
static bool autosave(MainWindow &window, const QString &fixture)
{
    QTemporaryDir temp;
    if (!temp.isValid() || !load(window, fixture)) return false;
    auto action = window.findChild<QAction*>("actionDiskAutosave");
    auto backups = window.findChild<QAction*>("actionDiskBackups");
    auto &e = *window.e;
    auto a = dynamic_cast<FDD*>(e.dm->get_device_by_name("disk0", false));
    auto b = dynamic_cast<FDD*>(e.dm->get_device_by_name("disk1", false));
    if (!a || !b || !action || !backups) return false;
    action->setChecked(true);
    backups->setChecked(true);
    const auto tick = [&] {
        return QMetaObject::invokeMethod(&window, "update_fdds", Qt::DirectConnection);
    };
    const auto eject = [&](unsigned n) {
        return QMetaObject::invokeMethod(&window, "fdd_eject", Qt::DirectConnection, Q_ARG(unsigned int, n));
    };
    if (!check_tick(e, tick, false)) return false;

    const QString one = temp.filePath("a.dsk"), two = temp.filePath("a.ecat-tmp.dsk");
    const QByteArray blank(512, 0);
    for (const auto &path : {one, two}) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(blank) != blank.size()) return false;
    }
    auto contents = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    auto mount = [&](const QString &other) {
        bool ok = false;
        e.invoke([&] {
            ok = a->load_image(one.toStdString()) && b->load_image(other.toStdString())
                && a->SeekSector(0, 1) == 512 && b->SeekSector(0, 1) == 512;
            if (ok) { a->WriteByte(11); b->WriteByte(22); }
        });
        return ok;
    };
    // Neither eject nor a machine change may discard conflicting edits.
    if (!mount(one) || !tick() || !eject(0) || contents(one) != blank ||
        !a->get_loaded() || !b->get_loaded() || !a->is_modified() || !b->is_modified()) return false;
    if (window.close() || !load(window, fixture) || e.dm->get_device_by_name("disk0", false) != a ||
        !a->is_modified() || contents(one) != blank) return false;

    e.invoke([&] { a->unload(); b->unload(); });
    if (!mount(two) || !tick()) return false;
    QByteArray x = blank, y = blank;
    x[0] = 11;
    y[0] = 22;
    if (contents(one) != x || contents(two) != y || a->is_modified() || b->is_modified()) return false;
    e.invoke([&] { a->WriteByte(33); b->WriteByte(44); });
    // Block replacement after the initial save. An explicit eject must retry
    // even after a failed timer tick on this generation.
    const QString saved = temp.filePath("saved.dsk");
    if (!QFile::rename(one, saved) || !QDir().mkdir(one) || !tick() ||
        !eject(0) || !a->is_modified() || !a->get_loaded() || contents(saved) != x ||
        !QDir().rmdir(one) || !QFile::rename(saved, one)) return false;
    x[0] = 33;
    y[0] = 44;
    if (contents(two) != y) return false;
    e.invoke([&] { b->WriteByte(55); });
    y[0] = 55;
    if (!eject(0) || a->get_loaded() || contents(one) != x || !load(window, fixture) ||
        contents(two) != y) return false;
    // Each generation gets only one backup, containing the unmodified original.
    const QDir dir(temp.path());
    const auto files = dir.entryList(QDir::Files);
    if (files.size() != 4) return false;
    for (const auto &file : files) {
        const QString path = dir.filePath(file);
        if (path != one && path != two && contents(path) != blank) return false;
    }
    std::cout << "idle timer, conflicting mounts, autosave, backups, retry, eject, switch and close: ok" << std::endl;
    return true;
}

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    if (argc != 3 && argc != 4) return 2;
    QByteArray reference;
    if (argc == 4) {
        QFile file(app.arguments().at(3));
        if (!file.open(QIODevice::ReadOnly)) return 2;
        reference = file.readAll();
        if (reference.isEmpty()) return 2;
    }
    MainWindow window;
    const auto machine = app.arguments().at(1), fixture = app.arguments().at(2);
    const bool ok = exercise(window, machine, reference) && autosave(window, fixture) &&
                    diagnostic_windows(window, fixture, machine);
    if (window.e) window.e->stop_emulation();
    return ok ? 0 : 1;
}
