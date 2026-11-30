// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utility>

#include <QMetaObject>
#include <QObject>

#include "common/session_counter.h"

namespace QtCommon {

template <typename Action>
auto QueueForSession(QObject* receiver, const Common::SessionCounter& sessions, Action action) {
    return [receiver, bound = sessions.Bind(std::move(action))](auto... args) {
        QMetaObject::invokeMethod(
            receiver, [bound, args...] { bound(args...); }, Qt::QueuedConnection);
    };
}

template <typename Sender, typename Signal, typename Action>
void ConnectOnceForSession(const Sender* sender, Signal signal, const QObject* receiver,
                           const Common::SessionCounter& sessions, Action action) {
    QObject::connect(
        sender, signal, receiver, [bound = sessions.Bind(std::move(action))] { bound(); },
        Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
}

}
