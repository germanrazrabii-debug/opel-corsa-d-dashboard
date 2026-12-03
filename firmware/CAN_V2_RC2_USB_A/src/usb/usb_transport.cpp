#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
#undef Serial
#endif
#include "usb_transport.h"

#include <esp_system.h>
#include <esp_timer.h>
#include <driver/uart.h>

#include <algorithm>

namespace
{
constexpr std::size_t OUTPUT_QUEUE_LENGTH = 256U;
constexpr std::size_t CRITICAL_CONTROL_QUEUE_LENGTH = 64U;
constexpr std::size_t DEFERRED_CONTROL_QUEUE_LENGTH = 64U;
constexpr std::size_t UART_WRITE_CHUNK = 256U;
constexpr std::uint32_t CAN_BITRATE = 500000U;
static_assert(UsbV2::TX_RESPONSE_CREDIT_WINDOW<=CRITICAL_CONTROL_QUEUE_LENGTH);
static_assert(UsbV2::TX_RESPONSE_CREDIT_WINDOW<=DEFERRED_CONTROL_QUEUE_LENGTH);

std::uint32_t littleU32(const std::uint8_t* value)
{
    return static_cast<std::uint32_t>(value[0]) |
        static_cast<std::uint32_t>(value[1])<<8U |
        static_cast<std::uint32_t>(value[2])<<16U |
        static_cast<std::uint32_t>(value[3])<<24U;
}

bool txRequestHasResponseCorrelation(
    const UsbV2::ControlRecord& record,std::uint32_t& correlationId)
{
    if (record.type!=UsbV2::ControlType::TX_REQUEST ||
        record.role!=UsbV2::Role::HOST || record.bus>2U ||
        record.payloadLength!=34U)return false;
    correlationId=littleU32(record.payload.data());
    return correlationId!=0U;
}

UsbV2::TxResultCode resultCode(Usb::TxResultCode code)
{
    switch (code)
    {
    case Usb::TxResultCode::SENT:return UsbV2::TxResultCode::SENT;
    case Usb::TxResultCode::DELIVERY_UNKNOWN:
        return UsbV2::TxResultCode::DELIVERY_UNKNOWN;
    case Usb::TxResultCode::TOKEN_REJECTED:
        return UsbV2::TxResultCode::UNAUTHORIZED;
    case Usb::TxResultCode::NOT_WHITELISTED:
        return UsbV2::TxResultCode::NOT_WHITELISTED;
    case Usb::TxResultCode::UNSUPPORTED_BUS:
        return UsbV2::TxResultCode::UNSUPPORTED_BUS;
    case Usb::TxResultCode::BACKPRESSURED:
        return UsbV2::TxResultCode::BACKPRESSURED;
    case Usb::TxResultCode::INVALID_REQUEST:
        return UsbV2::TxResultCode::INVALID_REQUEST;
    default:return UsbV2::TxResultCode::CONTROLLER_REJECTED;
    }
}
}

bool Usb::Transport::begin(TxRequestHandler handler,void* context)
{
    txHandler_=handler;
    txContext_=context;
    hardwareId_=ESP.getEfuseMac();
    authorization_.bootEpoch=
        (static_cast<std::uint64_t>(esp_random())<<32U)|esp_random();
    authorization_.sessionToken=
        (static_cast<std::uint64_t>(esp_random())<<32U)|esp_random();
    clocks_.reset();
    Serial.setTxBufferSize(8192U);
    Serial.begin(BAUD);
    queue_=xQueueCreate(OUTPUT_QUEUE_LENGTH,sizeof(EncodedRecord));
    criticalQueue_=xQueueCreate(
        CRITICAL_CONTROL_QUEUE_LENGTH,sizeof(EncodedRecord));
    deferredControlQueue_=xQueueCreate(
        DEFERRED_CONTROL_QUEUE_LENGTH,sizeof(EncodedRecord));
    if (queue_==nullptr || criticalQueue_==nullptr ||
        deferredControlQueue_==nullptr)
    {
        if (queue_!=nullptr)vQueueDelete(queue_);
        if (criticalQueue_!=nullptr)vQueueDelete(criticalQueue_);
        if (deferredControlQueue_!=nullptr)vQueueDelete(deferredControlQueue_);
        queue_=nullptr;
        criticalQueue_=nullptr;
        deferredControlQueue_=nullptr;
        return false;
    }
    if (xTaskCreatePinnedToCore(
            writerTaskEntry,"usb-v2-writer",6144,this,8,&writerTask_,0)!=pdPASS)
    {
        vQueueDelete(queue_);
        vQueueDelete(criticalQueue_);
        vQueueDelete(deferredControlQueue_);
        queue_=nullptr;
        criticalQueue_=nullptr;
        deferredControlQueue_=nullptr;
        return false;
    }
    lastHelloAttemptMs_=millis();
    (void)makeHello();
    return true;
}

bool Usb::Transport::makeHello()
{
    UsbV2::Hello hello;
    hello.role=UsbV2::Role::CAN_HIGH;
    hello.hardwareId=hardwareId_;
    hello.authorization=authorization_;
    hello.capabilities=UsbV2::CAP_CAN_RX|UsbV2::CAP_HEALTH|
        UsbV2::CAP_LIFECYCLE|UsbV2::CAP_TX_FLOW_CONTROL|
        UsbV2::CAP_TX_BUS0;
    hello.availableBusMask=0x01U;
    hello.busCount=1U;
    hello.buses[0]={0U,CAN_BITRATE};
    std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return UsbV2::encodeHello(hello,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(UsbV2::ControlType::HELLO),false);
}

bool Usb::Transport::sendCanFrame(const Can::Frame& frame)
{
    UsbV2::CanRxRecord record;
    record.role=UsbV2::Role::CAN_HIGH;
    record.bus=frame.bus;
    const std::uint32_t nowMs=static_cast<std::uint32_t>(
        esp_timer_get_time()/1000LL);
    const UsbV2::BusClockSample clock=clocks_.next(record.bus,nowMs);
    record.sequence=clock.sequence;
    record.deltaTimeMs=clock.deltaTimeMs;
    record.canId=frame.id;
    record.flags=frame.flags;
    record.dlc=frame.dlc;
    record.data=frame.data;
    std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
    return UsbV2::encodeCanRx(record,wire) &&
        enqueueRaw(wire.data(),wire.size());
}

bool Usb::Transport::sendHealth(
    std::uint8_t bus,const std::uint32_t* counters,std::size_t counterCount,
    std::uint64_t,std::uint32_t busOffEvents,std::uint32_t recoveries,
    std::uint8_t stateFlags)
{
    if (bus!=0U)return false;
    const auto at=[counters,counterCount](std::size_t index)
    { return counters!=nullptr && index<counterCount?counters[index]:0U; };
    const Statistics stats=statistics();
    UsbV2::Health health;
    health.stateFlags=stateFlags;
    health.mcpOverflow=at(0U);
    health.rawDrops=at(1U);
    health.transportDrops=at(2U);
    health.parserErrors=stats.parser.crcErrors+stats.parser.framingErrors;
    health.parserTimeouts=stats.parser.timeoutErrors;
    health.txAccepted=at(4U);
    health.txRejected=at(5U);
    health.txResults=at(6U);
    health.queueHighWatermark=at(7U);
    health.deadlineLate=at(8U);
    health.busOff=busOffEvents;
    health.recoveries=recoveries;
    health.uartDrops=stats.uartDrops;
    health.currentQueueDepth=stats.currentQueueDepth;
    health.maxQueueDepth=stats.maxQueueDepth;
    health.writerMaxLatencyMs=stats.writerMaxLatencyMs;
    health.writerLateCount=stats.writerLateCount;
    health.uartBytesWritten=stats.uartBytesWritten;
    health.uartWriteAttempts=stats.uartWriteAttempts;
    health.uartWriteFailures=stats.uartWriteFailures;
    std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return UsbV2::encodeHealth(UsbV2::Role::CAN_HIGH,bus,health,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(UsbV2::ControlType::HEALTH),false);
}

bool Usb::Transport::sendTxResult(
    std::uint8_t bus,TxResultCode code,std::uint8_t txBuffer,
    std::uint32_t correlationId,std::uint32_t canId,std::uint64_t timestampUs)
{
    if (!markTxResponseQueued(correlationId))
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.unreservedTxResults;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    UsbV2::TxResult result;
    result.correlationId=correlationId;
    result.code=resultCode(code);
    result.txBuffer=txBuffer;
    result.canId=canId;
    result.timestampUs=timestampUs;
    std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    if (!UsbV2::encodeTxResult(
            UsbV2::Role::CAN_HIGH,bus,result,wire,length))
    {
        restoreTxResponsePending(correlationId);
        return false;
    }
    const bool queued=enqueueControl(wire.data(),length,
        static_cast<std::uint8_t>(UsbV2::ControlType::TX_RESULT),true,
        true,correlationId);
    if (!queued)
    {
        restoreTxResponsePending(correlationId);
        return false;
    }
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.txResults;
    portEXIT_CRITICAL(&statsMux_);
    return true;
}

bool Usb::Transport::sendLifecycle(
    std::uint8_t bus,std::uint8_t event,std::uint8_t stateFlags,
    std::uint32_t sequence,std::uint32_t reason,std::uint64_t timestampUs)
{
    UsbV2::Lifecycle lifecycle;
    lifecycle.event=event;
    lifecycle.stateFlags=stateFlags;
    lifecycle.sequence=sequence;
    lifecycle.reason=reason;
    lifecycle.timestampUs=timestampUs;
    std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return UsbV2::encodeLifecycle(
            UsbV2::Role::CAN_HIGH,bus,lifecycle,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(UsbV2::ControlType::ERROR),false);
}

bool Usb::Transport::queueOutput(
    const EncodedRecord& record,bool control)
{
    QueueHandle_t target=queue_;
    if (control && record.kind==
        static_cast<std::uint8_t>(UsbV2::ControlType::TX_RESULT))
        target=criticalQueue_;
    if (target==nullptr || xQueueSend(target,&record,0)!=pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        if (control)++statistics_.controlDrops;else ++statistics_.queueDrops;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    const std::uint32_t depth=uxQueueMessagesWaiting(target);
    portENTER_CRITICAL(&statsMux_);
    statistics_.currentQueueDepth=queue_==nullptr?0U:uxQueueMessagesWaiting(queue_);
    statistics_.maxQueueDepth=std::max(statistics_.maxQueueDepth,depth);
    statistics_.queueHighWatermark=std::max(statistics_.queueHighWatermark,depth);
    portEXIT_CRITICAL(&statsMux_);
    return true;
}

UsbV2::TxResponseReservation Usb::Transport::reserveTxResponse(
    std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    const UsbV2::TxResponseReservation result=
        txResponseCredits_.reserve(correlationId);
    portEXIT_CRITICAL(&statsMux_);
    return result;
}

bool Usb::Transport::markTxResponseQueued(std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    const bool marked=txResponseCredits_.markQueued(correlationId);
    portEXIT_CRITICAL(&statsMux_);
    return marked;
}

void Usb::Transport::restoreTxResponsePending(std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    (void)txResponseCredits_.restorePending(correlationId);
    portEXIT_CRITICAL(&statsMux_);
}

void Usb::Transport::releaseTxResponse(std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    (void)txResponseCredits_.releaseQueued(correlationId);
    portEXIT_CRITICAL(&statsMux_);
}

bool Usb::Transport::txResponseCreditsFull() const
{
    portENTER_CRITICAL(&statsMux_);
    const bool full=txResponseCredits_.full();
    portEXIT_CRITICAL(&statsMux_);
    return full;
}

bool Usb::Transport::sendProtocolDiagnostic(
    UsbV2::ProtocolDiagnosticReason reason)
{
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.protocolDiagnostics;
    const std::uint32_t sequence=++diagnosticSequence_;
    portEXIT_CRITICAL(&statsMux_);
    return sendLifecycle(0U,UsbV2::PROTOCOL_DIAGNOSTIC_EVENT,0U,sequence,
        static_cast<std::uint32_t>(reason),
        static_cast<std::uint64_t>(esp_timer_get_time()));
}

void Usb::Transport::reportParserDiagnostics()
{
    const UsbV2::ParserStatistics current=controlParser_.statistics();
    if (current.crcErrors>parserReported_.crcErrors)
        (void)sendProtocolDiagnostic(UsbV2::ProtocolDiagnosticReason::PARSER_CRC);
    if (current.framingErrors>parserReported_.framingErrors)
        (void)sendProtocolDiagnostic(UsbV2::ProtocolDiagnosticReason::PARSER_FRAMING);
    if (current.timeoutErrors>parserReported_.timeoutErrors)
        (void)sendProtocolDiagnostic(UsbV2::ProtocolDiagnosticReason::PARSER_TIMEOUT);
    parserReported_=current;
}

bool Usb::Transport::enqueueRaw(const std::uint8_t* bytes,std::size_t length)
{
    if (bytes==nullptr || length!=UsbV2::CAN_RX_RECORD_SIZE)return false;
    EncodedRecord record;
    record.length=static_cast<std::uint8_t>(length);
    record.kind=UsbV2::CAN_RX_TYPE;
    std::copy_n(bytes,length,record.bytes.begin());
    return queueOutput(record,false);
}

bool Usb::Transport::enqueueControl(
    const std::uint8_t* bytes,std::size_t length,std::uint8_t kind,bool critical,
    bool txResultReservation,std::uint32_t resultCorrelationId)
{
    if (bytes==nullptr || length==0U || length>UsbV2::CONTROL_MAX_RECORD_SIZE)
        return false;
    EncodedRecord record;
    record.length=static_cast<std::uint8_t>(length);
    record.kind=kind;
    record.txResultReservation=txResultReservation;
    record.resultCorrelationId=resultCorrelationId;
    std::copy_n(bytes,length,record.bytes.begin());
    bool admitted=false;
    portENTER_CRITICAL(&statsMux_);
    admitted=UsbV2::admitControlOnce(
        serviceBudget_,record.budgetCharged,kind,length,millis());
    portEXIT_CRITICAL(&statsMux_);
    if (admitted)
    {
        if (queueOutput(record,true))return true;
        // The service budget has already accepted this TX_RESULT.  Keep a
        // bounded durable copy instead of silently losing the result merely
        // because the writer is temporarily full.
        if (critical && deferredControlQueue_!=nullptr &&
            xQueueSend(deferredControlQueue_,&record,0)==pdTRUE)
        {
            portENTER_CRITICAL(&statsMux_);
            ++statistics_.controlDeferred;
            --statistics_.controlDrops;
            portEXIT_CRITICAL(&statsMux_);
            return true;
        }
        if (critical)
        {
            portENTER_CRITICAL(&statsMux_);
            ++statistics_.criticalOverruns;
            portEXIT_CRITICAL(&statsMux_);
        }
        return false;
    }
    if (!critical)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.controlDrops;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    if (deferredControlQueue_!=nullptr &&
        xQueueSend(deferredControlQueue_,&record,0)==pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.controlDeferred;
        portEXIT_CRITICAL(&statsMux_);
        return true;
    }
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.criticalOverruns;
    ++statistics_.controlDrops;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

void Usb::Transport::drainDeferredControl()
{
    if (deferredControlQueue_==nullptr || criticalQueue_==nullptr ||
        uxQueueSpacesAvailable(criticalQueue_)==0U)return;
    EncodedRecord record;
    if (xQueuePeek(deferredControlQueue_,&record,0)!=pdTRUE)return;
    if (!record.budgetCharged)
    {
        bool admitted=false;
        portENTER_CRITICAL(&statsMux_);
        admitted=UsbV2::admitControlOnce(serviceBudget_,record.budgetCharged,
            record.kind,record.length,millis());
        portEXIT_CRITICAL(&statsMux_);
        if (!admitted)return;
    }
    if (xQueueReceive(deferredControlQueue_,&record,0)==pdTRUE)
    {
        // If another producer occupied the final writer slot, retain the
        // record in the deferred queue.  It was either already charged or
        // will be charged only once on its next successful admission.
        if (!queueOutput(record,true))
        {
            (void)xQueueSendToFront(deferredControlQueue_,&record,0);
            portENTER_CRITICAL(&statsMux_);
            --statistics_.controlDrops;
            portEXIT_CRITICAL(&statsMux_);
        }
    }
}

bool Usb::Transport::writeRecord(const EncodedRecord& record)
{
    std::size_t offset=0U;
    const std::uint32_t startedAt=millis();
    while (offset<record.length &&
        static_cast<std::uint32_t>(millis()-startedAt)<20U)
    {
        std::size_t available=0U;
        if (uart_get_tx_buffer_free_size(UART_NUM_0,&available)!=ESP_OK)
        { taskYIELD(); continue; }
        const std::size_t chunk=std::min<std::size_t>(
            record.length-offset,std::min(available,UART_WRITE_CHUNK));
        if (chunk==0U){taskYIELD();continue;}
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.uartWriteAttempts;
        portEXIT_CRITICAL(&statsMux_);
        // UART0 is the physical CH340 stream.  Bypass Arduino's global
        // Serial facade here: binary-only builds deliberately replace that
        // facade in every other translation unit to suppress log text.
        const int written=uart_write_bytes(
            UART_NUM_0,
            reinterpret_cast<const char*>(record.bytes.data()+offset),
            chunk);
        portENTER_CRITICAL(&statsMux_);
        if (written>0)statistics_.uartBytesWritten+=static_cast<std::uint32_t>(written);
        else ++statistics_.uartWriteFailures;
        portEXIT_CRITICAL(&statsMux_);
        if (written<=0){ taskYIELD();continue; }
        offset+=static_cast<std::size_t>(written);
    }
    if (offset==record.length)return true;
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.uartDrops;
    if (offset!=0U)++statistics_.partialWrites;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

bool Usb::Transport::requeueReservedTxResult(const EncodedRecord& record)
{
    if (criticalQueue_!=nullptr &&
        xQueueSendToFront(criticalQueue_,&record,0)==pdTRUE)return true;
    if (deferredControlQueue_!=nullptr &&
        xQueueSendToFront(deferredControlQueue_,&record,0)==pdTRUE)return true;
    // Keep the credit reserved even in this impossible state: accepting a
    // later CAN transmission would be less safe than applying hard ingress
    // backpressure until the output path is repaired.
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.criticalOverruns;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

void Usb::Transport::writerLoop()
{
    EncodedRecord record;
    for (;;)
        if ((criticalQueue_!=nullptr &&
             xQueueReceive(criticalQueue_,&record,0)==pdTRUE) ||
            xQueueReceive(queue_,&record,pdMS_TO_TICKS(20))==pdTRUE)
        {
            const std::uint32_t startedAt=millis();
            const bool written=writeRecord(record);
            const std::uint32_t latency=static_cast<std::uint32_t>(millis()-startedAt);
            portENTER_CRITICAL(&statsMux_);
            statistics_.currentQueueDepth=queue_==nullptr?0U:uxQueueMessagesWaiting(queue_);
            statistics_.writerMaxLatencyMs=std::max(statistics_.writerMaxLatencyMs,latency);
            if (latency>=20U)++statistics_.writerLateCount;
            portEXIT_CRITICAL(&statsMux_);
            if (record.txResultReservation)
            {
                if (written)releaseTxResponse(record.resultCorrelationId);
                else (void)requeueReservedTxResult(record);
            }
        }
}

void Usb::Transport::writerTaskEntry(void* parameter)
{
    static_cast<Transport*>(parameter)->writerLoop();
}

void Usb::Transport::handleControl(const UsbV2::ControlRecord& record)
{
    if (record.type!=UsbV2::ControlType::TX_REQUEST)return;
    std::uint32_t correlationId=0U;
    if (!txRequestHasResponseCorrelation(record,correlationId))
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        portEXIT_CRITICAL(&statsMux_);
        const bool zeroCorrelation=record.role==UsbV2::Role::HOST &&
            record.bus<=2U && record.payloadLength==34U &&
            littleU32(record.payload.data())==0U;
        (void)sendProtocolDiagnostic(zeroCorrelation
            ? UsbV2::ProtocolDiagnosticReason::ZERO_CORRELATION
            : UsbV2::ProtocolDiagnosticReason::MALFORMED_TX_REQUEST);
        return;
    }
    const UsbV2::TxResponseReservation reservation=
        reserveTxResponse(correlationId);
    if (reservation==UsbV2::TxResponseReservation::ALREADY_RESERVED)
    {
        (void)sendProtocolDiagnostic(
            UsbV2::ProtocolDiagnosticReason::DUPLICATE_CORRELATION);
        return;
    }
    if (reservation!=UsbV2::TxResponseReservation::RESERVED)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txAdmissionBackpressure;
        portEXIT_CRITICAL(&statsMux_);
        (void)sendProtocolDiagnostic(
            UsbV2::ProtocolDiagnosticReason::TX_CREDITS_EXHAUSTED);
        return;
    }
    bool withinRate=false;
    portENTER_CRITICAL(&statsMux_);
    withinRate=txRequestRateLimiter_.admit(millis());
    portEXIT_CRITICAL(&statsMux_);
    const std::uint32_t canId=littleU32(record.payload.data()+20U);
    if (!withinRate)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        ++statistics_.txAdmissionBackpressure;
        portEXIT_CRITICAL(&statsMux_);
        (void)sendTxResult(0U,TxResultCode::BACKPRESSURED,0xFFU,
            correlationId,canId,static_cast<std::uint64_t>(esp_timer_get_time()));
        return;
    }
    Can::TxRequest request;
    const UsbV2::TxRequestValidation validation=
        UsbV2::decodeAuthorizedTxRequest(
            record,authorization_,0x01U,0U,request);
    if (validation!=UsbV2::TxRequestValidation::ACCEPTED)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        portEXIT_CRITICAL(&statsMux_);
        UsbV2::TxResultCode code=UsbV2::TxResultCode::INVALID_REQUEST;
        if (validation==UsbV2::TxRequestValidation::UNAUTHORIZED)
            code=UsbV2::TxResultCode::UNAUTHORIZED;
        else if (validation==UsbV2::TxRequestValidation::NOT_WHITELISTED)
            code=UsbV2::TxResultCode::NOT_WHITELISTED;
        else if (validation==UsbV2::TxRequestValidation::UNSUPPORTED_BUS)
            code=UsbV2::TxResultCode::UNSUPPORTED_BUS;
        (void)sendTxResult(0U,static_cast<TxResultCode>(code),0xFFU,
            correlationId,canId,static_cast<std::uint64_t>(esp_timer_get_time()));
        return;
    }
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.txAccepted;
    portEXIT_CRITICAL(&statsMux_);
    if (txHandler_!=nullptr)txHandler_(request,txContext_);
    else (void)sendTxResult(0U,TxResultCode::CONTROLLER_REJECTED,0xFFU,
        correlationId,canId,static_cast<std::uint64_t>(esp_timer_get_time()));
}

void Usb::Transport::update()
{
    const std::uint32_t now=millis();
    if (helloDue(now,lastHelloAttemptMs_))
    {
        // A repeat identifies an already-running receiver to a newly opened
        // host.  It reuses the boot epoch and session token made in begin().
        // TX_RESULT remains on the dedicated writer-priority queue.
        lastHelloAttemptMs_=now;
        (void)makeHello();
    }
    drainDeferredControl();
    UsbV2::ControlRecord record;
    (void)controlParser_.expire(millis());
    reportParserDiagnostics();
    while (Serial.available()>0)
    {
        if (txResponseCreditsFull())
        {
            portENTER_CRITICAL(&statsMux_);
            ++statistics_.txAdmissionBackpressure;
            portEXIT_CRITICAL(&statsMux_);
            break;
        }
        const int value=Serial.read();
        if (value<0)break;
        if (controlParser_.feed(
                static_cast<std::uint8_t>(value),record,millis()))
            handleControl(record);
        reportParserDiagnostics();
    }
    portENTER_CRITICAL(&statsMux_);
    statistics_.parser=controlParser_.statistics();
    portEXIT_CRITICAL(&statsMux_);
}

Usb::Statistics Usb::Transport::statistics() const
{
    portENTER_CRITICAL(&statsMux_);
    const Statistics copy=statistics_;
    portEXIT_CRITICAL(&statsMux_);
    return copy;
}
