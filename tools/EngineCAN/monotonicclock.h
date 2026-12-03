#ifndef MONOTONICCLOCK_H
#define MONOTONICCLOCK_H

#include <QElapsedTimer>
#include <QtGlobal>

inline quint64 hostMonotonicUs()
{
    static const QElapsedTimer clock = [] { QElapsedTimer value; value.start(); return value; }();
    return quint64(clock.nsecsElapsed() / 1000);
}

#endif
