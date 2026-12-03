#pragma once

#include <QDebug>

inline bool DEBUG = false;

#define CORSA_DEBUG_LOG if (!DEBUG) {} else qDebug()
