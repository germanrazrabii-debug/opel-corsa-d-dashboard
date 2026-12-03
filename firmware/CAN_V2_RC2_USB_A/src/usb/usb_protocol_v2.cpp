#include "usb_protocol_v2.h"

#include <algorithm>
#include <cstring>

namespace
{
std::uint16_t readU16(const std::uint8_t* p)
{ return static_cast<std::uint16_t>(p[0]) |
    static_cast<std::uint16_t>(p[1]) << 8U; }

std::uint32_t readU32(const std::uint8_t* p)
{ return static_cast<std::uint32_t>(p[0]) |
    static_cast<std::uint32_t>(p[1]) << 8U |
    static_cast<std::uint32_t>(p[2]) << 16U |
    static_cast<std::uint32_t>(p[3]) << 24U; }

std::uint64_t readU64(const std::uint8_t* p)
{
    std::uint64_t value=0U;
    for (std::size_t i=0;i<8U;++i)
        value|=static_cast<std::uint64_t>(p[i])<<(8U*i);
    return value;
}

void writeU16(std::uint8_t* p,std::uint16_t v)
{ p[0]=static_cast<std::uint8_t>(v); p[1]=static_cast<std::uint8_t>(v>>8U); }

void writeU32(std::uint8_t* p,std::uint32_t v)
{ for (std::size_t i=0;i<4U;++i)p[i]=static_cast<std::uint8_t>(v>>(8U*i)); }

void writeU64(std::uint8_t* p,std::uint64_t v)
{ for (std::size_t i=0;i<8U;++i)p[i]=static_cast<std::uint8_t>(v>>(8U*i)); }

bool roleBusValid(UsbV2::Role role,std::uint8_t bus)
{
    if (role == UsbV2::Role::CAN_HIGH)return bus == 0U;
    if (role == UsbV2::Role::CAN_MULTI)return bus == 1U || bus == 2U;
    return false;
}

bool roleValid(UsbV2::Role role)
{
    return role==UsbV2::Role::HOST || role==UsbV2::Role::CAN_HIGH ||
        role==UsbV2::Role::CAN_MULTI;
}

bool controlTypeValid(UsbV2::ControlType type)
{
    const auto value=static_cast<std::uint8_t>(type);
    return value>=static_cast<std::uint8_t>(UsbV2::ControlType::HELLO) &&
        value<=static_cast<std::uint8_t>(UsbV2::ControlType::ERROR);
}

bool raw14FieldsValid(
    std::uint32_t canId,std::uint8_t flags,std::uint8_t dlc,
    const std::uint8_t* data)
{
    if (data==nullptr || (flags&static_cast<std::uint8_t>(
            ~UsbV2::ALLOWED_FLAGS))!=0U || dlc>8U)return false;
    const bool extended=(flags&UsbV2::FLAG_EXTENDED)!=0U;
    if (canId>(extended?UsbV2::EXTENDED_ID_MAX:UsbV2::STANDARD_ID_MAX))
        return false;
    return true;
}

bool raw14CanonicalValid(
    std::uint32_t canId,std::uint8_t flags,std::uint8_t dlc,
    const std::uint8_t* data)
{
    if (!raw14FieldsValid(canId,flags,dlc,data))return false;
    const bool rtr=(flags&UsbV2::FLAG_RTR)!=0U;
    for (std::size_t i=dlc;i<8U;++i)if (data[i]!=0U)return false;
    if (rtr)
        for (std::size_t i=0;i<8U;++i)if (data[i]!=0U)return false;
    return true;
}

bool txIdWhitelisted(std::uint32_t id)
{
    return id==0x7DFU || id==0x7E0U;
}

}

std::uint32_t UsbV2::crc32(const std::uint8_t* data,std::size_t length)
{
    std::uint32_t crc=0xFFFFFFFFU;
    for (std::size_t i=0;i<length;++i)
    {
        crc^=data[i];
        for (std::uint8_t bit=0;bit<8U;++bit)
            crc=(crc>>1U)^((crc&1U)!=0U?0xEDB88320U:0U);
    }
    return crc^0xFFFFFFFFU;
}

bool UsbV2::canRxValid(const CanRxRecord& record)
{
    return roleBusValid(record.role,record.bus) &&
        raw14CanonicalValid(
            record.canId,record.flags,record.dlc,record.data.data());
}

bool UsbV2::encodeCanRx(
    const CanRxRecord& record,
    std::array<std::uint8_t,CAN_RX_RECORD_SIZE>& wire)
{
    if (!roleBusValid(record.role,record.bus) ||
        !raw14FieldsValid(
            record.canId,record.flags,record.dlc,record.data.data()))return false;
    wire.fill(0U);
    wire[0]=MAGIC;
    wire[1]=static_cast<std::uint8_t>((VERSION<<7U)|
        (CAN_RX_TYPE<<4U)|
        (static_cast<std::uint8_t>(record.role)<<2U)|record.bus);
    writeU16(wire.data()+2U,record.sequence);
    writeU16(wire.data()+4U,record.deltaTimeMs);
    writeU32(wire.data()+6U,record.canId);
    wire[10]=record.flags;
    wire[11]=record.dlc;
    if ((record.flags&FLAG_RTR)==0U)
        std::copy_n(record.data.begin(),record.dlc,wire.begin()+12U);
    writeU32(wire.data()+20U,crc32(wire.data(),20U));
    return true;
}

bool UsbV2::decodeCanRx(
    const std::uint8_t* wire,std::size_t length,CanRxRecord& record)
{
    if (wire==nullptr || length!=CAN_RX_RECORD_SIZE || wire[0]!=MAGIC)
        return false;
    const std::uint8_t header=wire[1];
    if ((header>>7U)!=VERSION || ((header>>4U)&0x07U)!=CAN_RX_TYPE)
        return false;
    const Role role=static_cast<Role>((header>>2U)&0x03U);
    const std::uint8_t bus=header&0x03U;
    if (!roleBusValid(role,bus) ||
        readU32(wire+20U)!=crc32(wire,20U))return false;
    CanRxRecord candidate;
    candidate.role=role;
    candidate.bus=bus;
    candidate.sequence=readU16(wire+2U);
    candidate.deltaTimeMs=readU16(wire+4U);
    candidate.canId=readU32(wire+6U);
    candidate.flags=wire[10];
    candidate.dlc=wire[11];
    std::copy_n(wire+12U,8U,candidate.data.begin());
    if (!canRxValid(candidate))return false;
    record=candidate;
    return true;
}

UsbV2::SequenceClass UsbV2::classifySequence(
    std::uint16_t previous,std::uint16_t current,bool first)
{
    if (first)return SequenceClass::ANCHOR;
    const std::uint16_t delta=static_cast<std::uint16_t>(current-previous);
    if (delta==0U)return SequenceClass::DUPLICATE;
    if (delta<0x8000U)return SequenceClass::FORWARD;
    if (delta==0x8000U)return SequenceClass::AMBIGUOUS;
    return SequenceClass::STALE;
}

std::uint16_t UsbV2::deltaTimeMs(
    std::uint32_t previousMs,std::uint32_t currentMs,bool first)
{
    if (first)return 0U;
    const std::uint32_t delta=currentMs-previousMs;
    return static_cast<std::uint16_t>(std::min<std::uint32_t>(delta,0xFFFFU));
}

std::uint8_t UsbV2::usbBWireBusForInternal(std::uint8_t internalBus)
{
    return internalBus==1U || internalBus==2U ? internalBus : 0xFFU;
}

UsbV2::BusClockSample UsbV2::BusClock::next(
    std::uint8_t wireBus,std::uint32_t nowMs)
{
    if (wireBus>2U)return {};
    const BusClockSample result={
        sequences_[wireBus]++,
        deltaTimeMs(lastMs_[wireBus],nowMs,!hasLastMs_[wireBus])};
    lastMs_[wireBus]=nowMs;
    hasLastMs_[wireBus]=true;
    return result;
}

void UsbV2::BusClock::reset()
{
    sequences_.fill(0U);
    lastMs_.fill(0U);
    hasLastMs_.fill(false);
}

bool UsbV2::encodeControl(
    const ControlRecord& record,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    wireLength=0U;
    if (!controlTypeValid(record.type) || record.type==ControlType::CAN_RX ||
        !roleValid(record.role) || record.bus>2U ||
        record.payloadLength>CONTROL_MAX_PAYLOAD)return false;
    const std::size_t total=CONTROL_HEADER_SIZE+record.payloadLength+CONTROL_CRC_SIZE;
    wire.fill(0U);
    wire[0]=CONTROL_MAGIC;
    wire[1]=static_cast<std::uint8_t>((VERSION<<7U)|
        (static_cast<std::uint8_t>(record.type)<<4U)|
        (static_cast<std::uint8_t>(record.role)<<2U)|record.bus);
    writeU16(wire.data()+2U,record.payloadLength);
    std::copy_n(record.payload.begin(),record.payloadLength,wire.begin()+4U);
    writeU32(wire.data()+total-CONTROL_CRC_SIZE,crc32(wire.data(),total-CONTROL_CRC_SIZE));
    wireLength=total;
    return true;
}

bool UsbV2::decodeControl(
    const std::uint8_t* wire,std::size_t wireLength,ControlRecord& record)
{
    if (wire==nullptr || wireLength<CONTROL_HEADER_SIZE+CONTROL_CRC_SIZE ||
        wireLength>CONTROL_MAX_RECORD_SIZE || wire[0]!=CONTROL_MAGIC)return false;
    const std::uint8_t header=wire[1];
    const ControlType type=static_cast<ControlType>((header>>4U)&0x07U);
    const Role role=static_cast<Role>((header>>2U)&0x03U);
    const std::uint8_t bus=header&0x03U;
    const std::uint16_t payloadLength=readU16(wire+2U);
    const std::size_t expected=CONTROL_HEADER_SIZE+payloadLength+CONTROL_CRC_SIZE;
    if ((header>>7U)!=VERSION || !controlTypeValid(type) ||
        type==ControlType::CAN_RX || !roleValid(role) || bus>2U ||
        payloadLength>CONTROL_MAX_PAYLOAD || expected!=wireLength ||
        readU32(wire+expected-CONTROL_CRC_SIZE)!=crc32(wire,expected-CONTROL_CRC_SIZE))
        return false;
    record=ControlRecord();
    record.type=type;
    record.role=role;
    record.bus=bus;
    record.payloadLength=payloadLength;
    std::copy_n(wire+4U,payloadLength,record.payload.begin());
    return true;
}

bool UsbV2::encodeHello(
    const Hello& hello,std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    if ((hello.role!=Role::CAN_HIGH && hello.role!=Role::CAN_MULTI) ||
        hello.busCount>hello.buses.size())return false;
    for (std::size_t i=0;i<hello.busCount;++i)
        if (!roleBusValid(hello.role,hello.buses[i].bus) ||
            (hello.availableBusMask&(1U<<hello.buses[i].bus))==0U)
            return false;
    ControlRecord record;
    record.type=ControlType::HELLO;
    record.role=hello.role;
    record.bus=0U;
    record.payloadLength=static_cast<std::uint16_t>(32U+hello.busCount*5U);
    writeU32(record.payload.data(),hello.capabilities);
    writeU64(record.payload.data()+4U,hello.authorization.bootEpoch);
    writeU64(record.payload.data()+12U,hello.authorization.sessionToken);
    writeU64(record.payload.data()+20U,hello.hardwareId);
    record.payload[28]=hello.availableBusMask;
    record.payload[29]=hello.busCount;
    writeU16(record.payload.data()+30U,SERVICE_BUDGET_BYTES_PER_SECOND);
    for (std::size_t i=0;i<hello.busCount;++i)
    {
        record.payload[32U+i*5U]=hello.buses[i].bus;
        writeU32(record.payload.data()+33U+i*5U,hello.buses[i].bitrate);
    }
    return encodeControl(record,wire,wireLength);
}

bool UsbV2::decodeHello(const ControlRecord& record,Hello& hello)
{
    if (record.type!=ControlType::HELLO ||
        (record.role!=Role::CAN_HIGH && record.role!=Role::CAN_MULTI) ||
        record.bus!=0U || record.payloadLength<32U)return false;
    const std::uint8_t count=record.payload[29];
    if (count>hello.buses.size() || record.payloadLength!=32U+count*5U ||
        readU16(record.payload.data()+30U)!=SERVICE_BUDGET_BYTES_PER_SECOND)
        return false;
    hello=Hello();
    hello.role=record.role;
    hello.capabilities=readU32(record.payload.data());
    hello.authorization.bootEpoch=readU64(record.payload.data()+4U);
    hello.authorization.sessionToken=readU64(record.payload.data()+12U);
    hello.hardwareId=readU64(record.payload.data()+20U);
    hello.availableBusMask=record.payload[28];
    hello.busCount=count;
    for (std::size_t i=0;i<count;++i)
    {
        hello.buses[i].bus=record.payload[32U+i*5U];
        hello.buses[i].bitrate=readU32(record.payload.data()+33U+i*5U);
        if (!roleBusValid(hello.role,hello.buses[i].bus) ||
            (hello.availableBusMask&(1U<<hello.buses[i].bus))==0U)return false;
    }
    return true;
}

bool UsbV2::encodeHealth(
    Role role,std::uint8_t bus,const Health& health,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    if (!roleBusValid(role,bus))return false;
    ControlRecord record;
    record.type=ControlType::HEALTH;
    record.role=role;
    record.bus=bus;
    record.payloadLength=84U;
    record.payload[0]=2U;
    record.payload[1]=health.stateFlags;
    writeU16(record.payload.data()+2U,0U);
    const std::uint32_t values[]={health.mcpOverflow,health.rawDrops,
        health.transportDrops,health.parserErrors,health.parserTimeouts,
        health.txAccepted,health.txRejected,health.txResults,
        health.queueHighWatermark,health.deadlineLate,health.busOff,
        health.recoveries,health.uartDrops,health.currentQueueDepth,
        health.maxQueueDepth,health.writerMaxLatencyMs,health.writerLateCount,
        health.uartBytesWritten,health.uartWriteAttempts,
        health.uartWriteFailures};
    for (std::size_t i=0;i<sizeof(values)/sizeof(values[0]);++i)
        writeU32(record.payload.data()+4U+i*4U,values[i]);
    return encodeControl(record,wire,wireLength);
}

bool UsbV2::decodeHealth(const ControlRecord& record,Health& health)
{
    if (record.type!=ControlType::HEALTH ||
        !roleBusValid(record.role,record.bus) ||
        ((record.payloadLength!=52U || record.payload[0]!=1U) &&
         (record.payloadLength!=84U || record.payload[0]!=2U)) ||
        record.payload[2]!=0U || record.payload[3]!=0U)return false;
    health=Health();
    health.stateFlags=record.payload[1];
    std::uint32_t* const fields[]={&health.mcpOverflow,&health.rawDrops,
        &health.transportDrops,&health.parserErrors,&health.parserTimeouts,
        &health.txAccepted,&health.txRejected,&health.txResults,
        &health.queueHighWatermark,&health.deadlineLate,&health.busOff,
        &health.recoveries};
    for (std::size_t i=0;i<sizeof(fields)/sizeof(fields[0]);++i)
        *fields[i]=readU32(record.payload.data()+4U+i*4U);
    if (record.payloadLength==84U)
    {
        std::uint32_t* const diagnostics[]={&health.uartDrops,
            &health.currentQueueDepth,&health.maxQueueDepth,
            &health.writerMaxLatencyMs,&health.writerLateCount,
            &health.uartBytesWritten,&health.uartWriteAttempts,
            &health.uartWriteFailures};
        for (std::size_t i=0;i<sizeof(diagnostics)/sizeof(diagnostics[0]);++i)
            *diagnostics[i]=readU32(record.payload.data()+52U+i*4U);
    }
    return true;
}

bool UsbV2::encodeTxResult(
    Role role,std::uint8_t bus,const TxResult& result,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    if (!roleBusValid(role,bus) || result.correlationId==0U)return false;
    ControlRecord record;
    record.type=ControlType::TX_RESULT;
    record.role=role;
    record.bus=bus;
    record.payloadLength=20U;
    writeU32(record.payload.data(),result.correlationId);
    record.payload[4]=static_cast<std::uint8_t>(result.code);
    record.payload[5]=result.txBuffer;
    writeU16(record.payload.data()+6U,0U);
    writeU32(record.payload.data()+8U,result.canId);
    writeU64(record.payload.data()+12U,result.timestampUs);
    return encodeControl(record,wire,wireLength);
}

bool UsbV2::decodeTxResult(const ControlRecord& record,TxResult& result)
{
    if (record.type!=ControlType::TX_RESULT ||
        !roleBusValid(record.role,record.bus) ||
        record.payloadLength!=20U || record.payload[6]!=0U ||
        record.payload[7]!=0U)return false;
    const auto code=static_cast<TxResultCode>(record.payload[4]);
    if (static_cast<std::uint8_t>(code)>
        static_cast<std::uint8_t>(TxResultCode::DELIVERY_UNKNOWN))return false;
    result.correlationId=readU32(record.payload.data());
    result.code=code;
    result.txBuffer=record.payload[5];
    result.canId=readU32(record.payload.data()+8U);
    result.timestampUs=readU64(record.payload.data()+12U);
    return result.correlationId!=0U;
}

bool UsbV2::encodeLifecycle(
    Role role,std::uint8_t bus,const Lifecycle& lifecycle,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    if (!roleBusValid(role,bus))return false;
    ControlRecord record;
    record.type=ControlType::ERROR;
    record.role=role;
    record.bus=bus;
    record.payloadLength=20U;
    record.payload[0]=lifecycle.event;
    record.payload[1]=lifecycle.stateFlags;
    writeU16(record.payload.data()+2U,0U);
    writeU32(record.payload.data()+4U,lifecycle.sequence);
    writeU32(record.payload.data()+8U,lifecycle.reason);
    writeU64(record.payload.data()+12U,lifecycle.timestampUs);
    return encodeControl(record,wire,wireLength);
}

bool UsbV2::decodeLifecycle(const ControlRecord& record,Lifecycle& lifecycle)
{
    if (record.type!=ControlType::ERROR ||
        !roleBusValid(record.role,record.bus) ||
        record.payloadLength!=20U || record.payload[2]!=0U ||
        record.payload[3]!=0U)return false;
    lifecycle.event=record.payload[0];
    lifecycle.stateFlags=record.payload[1];
    lifecycle.sequence=readU32(record.payload.data()+4U);
    lifecycle.reason=readU32(record.payload.data()+8U);
    lifecycle.timestampUs=readU64(record.payload.data()+12U);
    return true;
}

bool UsbV2::encodeTxRequest(
    std::uint8_t bus,std::uint32_t correlationId,
    const TxAuthorization& authorization,const Can::Frame& frame,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength)
{
    if (bus>2U || correlationId==0U ||
        !raw14FieldsValid(frame.id,frame.flags,frame.dlc,frame.data.data()))
        return false;
    ControlRecord record;
    record.type=ControlType::TX_REQUEST;
    record.role=Role::HOST;
    record.bus=bus;
    record.payloadLength=34U;
    writeU32(record.payload.data(),correlationId);
    writeU64(record.payload.data()+4U,authorization.bootEpoch);
    writeU64(record.payload.data()+12U,authorization.sessionToken);
    writeU32(record.payload.data()+20U,frame.id);
    record.payload[24]=frame.flags;
    record.payload[25]=frame.dlc;
    if ((frame.flags&FLAG_RTR)==0U)
        std::copy_n(
            frame.data.begin(),frame.dlc,record.payload.begin()+26U);
    return encodeControl(record,wire,wireLength);
}

UsbV2::TxRequestValidation UsbV2::decodeAuthorizedTxRequest(
    const ControlRecord& record,const TxAuthorization& authorization,
    std::uint8_t writableBusMask,std::uint8_t internalBus,Can::TxRequest& decoded)
{
    if (record.type!=ControlType::TX_REQUEST || record.role!=Role::HOST ||
        record.bus>2U || record.payloadLength!=34U ||
        readU32(record.payload.data())==0U)return TxRequestValidation::INVALID_REQUEST;
    if (readU64(record.payload.data()+4U)!=authorization.bootEpoch ||
        readU64(record.payload.data()+12U)!=authorization.sessionToken)
        return TxRequestValidation::UNAUTHORIZED;
    if ((writableBusMask&(1U<<record.bus))==0U)
        return TxRequestValidation::UNSUPPORTED_BUS;
    const std::uint32_t id=readU32(record.payload.data()+20U);
    const std::uint8_t flags=record.payload[24U];
    const std::uint8_t dlc=record.payload[25U];
    if (!raw14CanonicalValid(id,flags,dlc,record.payload.data()+26U))
        return TxRequestValidation::INVALID_REQUEST;
    if (!txIdWhitelisted(id))return TxRequestValidation::NOT_WHITELISTED;
    decoded=Can::TxRequest();
    decoded.requestId=readU32(record.payload.data());
    decoded.sessionGeneration=sessionGeneration(authorization.bootEpoch);
    decoded.frame.bus=internalBus;
    decoded.frame.id=id;
    decoded.frame.flags=flags;
    decoded.frame.dlc=dlc;
    std::copy_n(record.payload.data()+26U,8U,decoded.frame.data.begin());
    return TxRequestValidation::ACCEPTED;
}

void UsbV2::StreamParser::discard(std::size_t count,bool noise)
{
    count=std::min(count,size_);
    if (noise)noiseBytes_+=static_cast<std::uint32_t>(count);
    if (count<size_)std::memmove(buffer_.data(),buffer_.data()+count,size_-count);
    size_-=count;
}

void UsbV2::StreamParser::reset()
{
    size_=0U;
    candidateStarted_=false;
}

bool UsbV2::StreamParser::feed(std::uint8_t byte,CanRxRecord& record)
{
    return feed(byte,record,0U);
}

bool UsbV2::StreamParser::feed(
    std::uint8_t byte,CanRxRecord& record,std::uint32_t nowMs)
{
    if (candidateStarted_ &&
        static_cast<std::uint32_t>(nowMs-candidateStartedMs_)>INCOMPLETE_TIMEOUT_MS)
    {
        discard(size_,true);
        candidateStarted_=false;
        ++timeoutErrors_;
        ++resyncEvents_;
    }
    if (size_==buffer_.size()){ discard(1U,true); ++resyncEvents_; }
    buffer_[size_++]=byte;
    while (size_>0U && buffer_[0]!=MAGIC)
    {
        std::size_t marker=1U;
        while (marker<size_ && buffer_[marker]!=MAGIC)++marker;
        if (marker==size_){ discard(size_-1U,true); return false; }
        discard(marker,true);
        ++resyncEvents_;
    }
    if (size_>0U && !candidateStarted_)
    {
        candidateStarted_=true;
        candidateStartedMs_=nowMs;
    }
    if (size_<CAN_RX_RECORD_SIZE)return false;
    if (!decodeCanRx(buffer_.data(),CAN_RX_RECORD_SIZE,record) ||
        record.role!=expectedRole_)
    {
        const bool crcOk=readU32(buffer_.data()+20U)==crc32(buffer_.data(),20U);
        if (crcOk)++framingErrors_;else ++crcErrors_;
        discard(1U,true);
        candidateStarted_=false;
        ++resyncEvents_;
        return false;
    }
    discard(CAN_RX_RECORD_SIZE,false);
    candidateStarted_=false;
    return true;
}

void UsbV2::ControlStreamParser::discard(std::size_t count,bool noise)
{
    count=std::min(count,size_);
    if (noise)statistics_.noiseBytes+=static_cast<std::uint32_t>(count);
    if (count<size_)std::memmove(buffer_.data(),buffer_.data()+count,size_-count);
    size_-=count;
}

void UsbV2::ControlStreamParser::reset()
{
    size_=0U;
    candidateStarted_=false;
}

bool UsbV2::ControlStreamParser::expire(std::uint32_t nowMs)
{
    if (!candidateStarted_ ||
        static_cast<std::uint32_t>(nowMs-candidateStartedMs_)<=
            INCOMPLETE_TIMEOUT_MS)return false;
    discard(size_,true);
    candidateStarted_=false;
    ++statistics_.timeoutErrors;
    return true;
}

bool UsbV2::ControlStreamParser::feed(
    std::uint8_t byte,ControlRecord& record,std::uint32_t nowMs)
{
    ++statistics_.inputBytes;
    (void)expire(nowMs);
    if (size_==buffer_.size())
    {
        discard(1U,true);
        ++statistics_.framingErrors;
    }
    buffer_[size_++]=byte;
    while (size_>0U && buffer_[0]!=CONTROL_MAGIC)
    {
        std::size_t marker=1U;
        while (marker<size_ && buffer_[marker]!=CONTROL_MAGIC)++marker;
        if (marker==size_){ discard(size_-1U,true);return false; }
        discard(marker,true);
    }
    if (size_>0U && !candidateStarted_)
    {
        candidateStarted_=true;
        candidateStartedMs_=nowMs;
    }
    if (size_<CONTROL_HEADER_SIZE)return false;
    const std::uint16_t payloadLength=readU16(buffer_.data()+2U);
    if (payloadLength>CONTROL_MAX_PAYLOAD)
    {
        discard(1U,true);
        candidateStarted_=false;
        ++statistics_.framingErrors;
        return false;
    }
    const std::size_t total=CONTROL_HEADER_SIZE+payloadLength+CONTROL_CRC_SIZE;
    if (size_<total)
    {
        // An inner valid A7 can be ordinary CAN payload. Preserve the outer
        // candidate until its full CRC/format fails or the candidate expires.
        return false;
    }
    if (!decodeControl(buffer_.data(),total,record))
    {
        const bool crcOk=readU32(buffer_.data()+total-CONTROL_CRC_SIZE)==
            crc32(buffer_.data(),total-CONTROL_CRC_SIZE);
        if (crcOk)++statistics_.framingErrors;else ++statistics_.crcErrors;
        discard(1U,true);
        candidateStarted_=false;
        return false;
    }
    discard(total,false);
    candidateStarted_=false;
    ++statistics_.validFrames;
    return true;
}

void UsbV2::ServiceBudget::prune(std::uint32_t nowMs)
{
    while (count_>0U &&
        static_cast<std::uint32_t>(nowMs-events_[head_].atMs)>=SERVICE_WINDOW_MS)
    {
        used_-=events_[head_].bytes;
        head_=(head_+1U)%MAX_EVENTS;
        --count_;
    }
}

bool UsbV2::ServiceBudget::admit(
    std::uint8_t,std::size_t length,std::uint32_t nowMs)
{
    prune(nowMs);
    if (length>SERVICE_BUDGET_BYTES_PER_SECOND ||
        used_+length>SERVICE_BUDGET_BYTES_PER_SECOND || count_==MAX_EVENTS)
        return false;
    const std::size_t tail=(head_+count_)%MAX_EVENTS;
    events_[tail]={nowMs,static_cast<std::uint16_t>(length)};
    ++count_;
    used_+=static_cast<std::uint32_t>(length);
    return true;
}

bool UsbV2::admitControlOnce(
    ServiceBudget& budget,bool& charged,std::uint8_t kind,
    std::size_t length,std::uint32_t nowMs)
{
    if (charged)return true;
    if (!budget.admit(kind,length,nowMs))return false;
    charged=true;
    return true;
}

UsbV2::TxResponseReservation UsbV2::TxResponseCredits::reserve(
    std::uint32_t correlationId)
{
    if (correlationId==0U)return TxResponseReservation::ZERO_CORRELATION;
    for (const Entry& entry : entries_)
        if (entry.correlationId==correlationId)
            return TxResponseReservation::ALREADY_RESERVED;
    if (full())return TxResponseReservation::FULL;
    for (Entry& entry : entries_)
        if (entry.correlationId==0U)
        {
            entry.correlationId=correlationId;
            entry.queued=false;
            ++count_;
            return TxResponseReservation::RESERVED;
        }
    return TxResponseReservation::FULL;
}

bool UsbV2::TxResponseCredits::markQueued(std::uint32_t correlationId)
{
    for (Entry& entry : entries_)
        if (entry.correlationId==correlationId && !entry.queued)
        {
            entry.queued=true;
            return true;
        }
    return false;
}

bool UsbV2::TxResponseCredits::restorePending(std::uint32_t correlationId)
{
    for (Entry& entry : entries_)
        if (entry.correlationId==correlationId && entry.queued)
        {
            entry.queued=false;
            return true;
        }
    return false;
}

bool UsbV2::TxResponseCredits::releaseQueued(std::uint32_t correlationId)
{
    for (Entry& entry : entries_)
        if (entry.correlationId==correlationId && entry.queued)
        {
            entry=Entry();
            --count_;
            return true;
        }
    return false;
}

bool UsbV2::TxRequestRateLimiter::admit(std::uint32_t nowMs)
{
    while (count_>0U &&
        static_cast<std::uint32_t>(nowMs-times_[head_])>=SERVICE_WINDOW_MS)
    {
        head_=(head_+1U)%TX_REQUEST_MAX_PER_WINDOW;
        --count_;
    }
    if (count_==TX_REQUEST_MAX_PER_WINDOW)return false;
    const std::size_t tail=(head_+count_)%TX_REQUEST_MAX_PER_WINDOW;
    times_[tail]=nowMs;
    ++count_;
    return true;
}
