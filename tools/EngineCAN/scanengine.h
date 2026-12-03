#pragma once
#include "usbv2link.h"
#include <QHash>
#include <QSet>
#include <QString>
#include <cmath>
#include <cstring>
#include <limits>

inline QString canIdentity(const UsbCanFrame &f) {
    return QString("%1:%2:%3:%4").arg(f.bus).arg(f.id, 0, 16).arg(f.flags).arg(f.dlc);
}
inline QString canSignature(const UsbCanFrame &f) { return canIdentity(f) + ':' + f.data.toHex(); }

class CanScanEngine {
public:
    enum Mode { Unknown, Exact, Greater, Less, Between, Changed, Unchanged, Increased, Decreased, IncreasedBy, DecreasedBy, Ignore };
    struct Options {
        int width = 1; // 0 = individual bits, 9 = float, 10 = double, 11 = byte pattern
        bool big = false, sign = false;
        Mode mode = Unknown;
        long double value = 0, upper = 0;
        QByteArray pattern, mask;
        bool first = false;
    };
    struct Candidate { QString key; int offset = 0, bit = -1; QByteArray first, previous, current; int valueType=1; };
    QVector<Candidate> candidates;
    QVector<Candidate> undoState;
    Options options;
    bool undoAvailable = false;
    static int size(const Options &o) { return o.width == 9 ? 4 : o.width == 10 ? 8 : o.width == 11 ? o.pattern.size() : qMax(1, o.width); }
    static long double number(const QByteArray &bytes, const Options &o, int bit = -1) {
        if (bytes.size() != size(o)) return std::numeric_limits<long double>::quiet_NaN();
        if (bit >= 0) return (quint8(bytes[0]) >> bit) & 1;
        quint64 u = 0;
        for (int i = 0; i < bytes.size(); ++i) u |= quint64(quint8(bytes[i])) << (8 * (o.big ? bytes.size() - i - 1 : i));
        if (o.width == 9) { quint32 v = quint32(u); float f; std::memcpy(&f, &v, 4); return f; }
        if (o.width == 10) { double d; std::memcpy(&d, &u, 8); return d; }
        if (o.sign && (u & (quint64(1) << (bytes.size()*8-1)))) {
            if (bytes.size() < 8) u |= ~((quint64(1) << (bytes.size()*8))-1);
            return static_cast<qint64>(u);
        }
        return u;
    }
    static QString valueText(const QByteArray &b, const Options &o, int bit = -1) {
        if (o.width == 11) return b.toHex(' ').toUpper();
        const auto n = number(b, o, bit);
        if (o.width != 9 && o.width != 10) return o.sign ? QString::number(qint64(n)) : QString::number(quint64(n));
        return QString::number(double(n), 'g', 15);
    }
    static bool matches(const Candidate &c, const Options &o) {
        const auto &ref = o.first ? c.first : c.previous;
        if (o.mode == Unknown || o.mode == Ignore) return true;
        if (o.width == 11) {
            if (o.mode == Changed) return c.current != ref;
            if (o.mode == Unchanged) return c.current == ref;
            if (o.mode != Exact || o.pattern.size() != c.current.size()) return false;
            for (int i=0;i<c.current.size();++i)
                if ((quint8(c.current[i]) & quint8(o.mask[i])) != (quint8(o.pattern[i]) & quint8(o.mask[i]))) return false;
            return true;
        }
        const auto a = number(c.current, o, c.bit), b = number(ref, o, c.bit);
        const long double value=o.width==9?static_cast<long double>(float(o.value)):o.width==10?static_cast<long double>(double(o.value)):o.value;
        const long double upper=o.width==9?static_cast<long double>(float(o.upper)):o.width==10?static_cast<long double>(double(o.upper)):o.upper;
        if (!std::isfinite(a)) return false;
        switch (o.mode) {
        case Exact: return a == value;
        case Greater: return a > value;
        case Less: return a < value;
        case Between: return a >= value && a <= upper;
        case Changed: return a != b;
        case Unchanged: return a == b;
        case Increased: return a > b;
        case Decreased: return a < b;
        case IncreasedBy: return a-b == o.value;
        case DecreasedBy: return b-a == o.value;
        default: return false;
        }
    }
    void scan(const QHash<QString, UsbCanFrame> &snapshot, const Options &o, bool next,
              const QSet<QString> &background = {}, bool exclude = false) {
        if(!next&&o.width==12){
            candidates.clear();undoState.clear();undoAvailable=false;options=o;
            for(int width:{1,2,4,8,0,9,10}){auto type=o;type.width=width;CanScanEngine part;part.scan(snapshot,type,false,background,exclude);candidates+=part.candidates;}
            return;
        }
        if (next) { undoState = candidates; undoAvailable = true; }
        else { candidates.clear(); undoState.clear(); undoAvailable = false; options = o; }
        QVector<Candidate> out;
        if (!next) {
            for (auto it = snapshot.begin(); it != snapshot.end(); ++it) {
                const auto &f = it.value();
                if ((f.flags & 2) || (exclude && background.contains(canSignature(f)))) continue;
                for (int offset=0;offset+size(o)<=f.data.size();++offset) {
                    for (int bit=0;bit<(o.width == 0 ? 8 : 1);++bit) {
                        Candidate c{it.key(),offset,o.width == 0 ? bit : -1,
                            f.data.mid(offset,size(o)),f.data.mid(offset,size(o)),f.data.mid(offset,size(o))};
                        c.valueType=o.width;
                        if(matches(c,o)) out.append(c);
                    }
                }
            }
        } else for (auto c : candidates) {
            if (!snapshot.contains(c.key)) continue;
            const auto &f = snapshot[c.key];
            auto type=options;if(type.width==12)type.width=c.valueType;
            if ((exclude && background.contains(canSignature(f))) || f.data.size()<c.offset+size(type)) continue;
            c.previous = c.current;
            c.current = f.data.mid(c.offset,size(type));
            auto effective = o; effective.width=type.width;effective.big=options.big;effective.sign=options.sign;
            if (matches(c,effective)) out.append(c);
        }
        candidates = out;
    }
    void undo() { if(undoAvailable) { candidates=undoState;undoState.clear();undoAvailable=false; } }
};
