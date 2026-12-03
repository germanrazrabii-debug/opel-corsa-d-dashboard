#include "packet_log.h"

#include "coder.h"
#include "T_ID.h"

#include <QDebug>

bool PACKET_LOG::value_to_text(const T_Packet& packet,QString& text)
{
    const ID::T_INFO* info = ID::info(packet.id);
    if (info == nullptr)return false;

    switch (info->value_type)
    {
    case ID::T_VALUE_TYPE::uint8:
    {
        std::uint8_t value = 0;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value);
        return true;
    }
    case ID::T_VALUE_TYPE::int32:
    {
        std::int32_t value = 0;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value);
        return true;
    }
    case ID::T_VALUE_TYPE::uint32:
    {
        std::uint32_t value = 0;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value);
        return true;
    }
    case ID::T_VALUE_TYPE::uint64:
    {
        std::uint64_t value = 0;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value);
        return true;
    }
    case ID::T_VALUE_TYPE::float32:
    {
        float value = 0.0F;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value,'g',8);
        return true;
    }
    case ID::T_VALUE_TYPE::float64:
    {
        double value = 0.0;
        if (!CODER::read_value(packet,value))return false;
        text = QString::number(value,'g',16);
        return true;
    }
    case ID::T_VALUE_TYPE::string:
    {
        std::string value;
        if (!CODER::read_value(packet,value))return false;
        text = QString::fromUtf8(
            value.data(),static_cast<qsizetype>(value.size()));
        return true;
    }
    case ID::T_VALUE_TYPE::binary:
    case ID::T_VALUE_TYPE::fixed_binary:
        text = QStringLiteral("<binary %1 bytes>").arg(packet.value.size());
        return true;
    case ID::T_VALUE_TYPE::event:
        text = QStringLiteral("<event>");
        return packet.value.empty();
    }

    return false;
}

void PACKET_LOG::print(const QString& source,const T_Packet& packet)
{
    QString value;

    if (!value_to_text(packet,value))
    {
        qWarning().noquote()
            << QStringLiteral("[DATA][%1] ID 0x%2 | VALUE decode error")
                   .arg(source)
                   .arg(packet.id,4,16,QLatin1Char('0'));
        return;
    }

    qInfo().noquote()
        << QStringLiteral("[DATA][%1] ID 0x%2 | %3 | VALUE %4")
               .arg(source)
               .arg(packet.id,4,16,QLatin1Char('0'))
               .arg(QString::fromUtf8(ID::name(packet.id)))
               .arg(value);
}
