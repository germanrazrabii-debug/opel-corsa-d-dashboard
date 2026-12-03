#if defined(CAN_USB_BINARY_ONLY) && CAN_USB_BINARY_ONLY
#undef Serial
#endif

#include "usb_raw_transport.h"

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
constexpr std::uint32_t CAN_MID_BITRATE = 95238U;
constexpr std::uint32_t SWCAN_BITRATE = 33333U;
static_assert(UsbV2::TX_RESPONSE_CREDIT_WINDOW<=CRITICAL_CONTROL_QUEUE_LENGTH);
static_assert(UsbV2::TX_RESPONSE_CREDIT_WINDOW<=DEFERRED_CONTROL_QUEUE_LENGTH);

std::uint32_t littleU32(
    const std::array<std::uint8_t,UsbV2::CONTROL_MAX_PAYLOAD>& bytes)
{
    return static_cast<std::uint32_t>(bytes[0]) |
        static_cast<std::uint32_t>(bytes[1]) << 8U |
        static_cast<std::uint32_t>(bytes[2]) << 16U |
        static_cast<std::uint32_t>(bytes[3]) << 24U;
}

bool txRequestHasResponseCorrelation(
    const UsbV2::ControlRecord& record,std::uint32_t& correlationId)
{
    if (record.type!=UsbV2::ControlType::TX_REQUEST ||
        record.role!=UsbV2::Role::HOST || record.bus>2U ||
        record.payloadLength!=34U)return false;
    correlationId=littleU32(record.payload);
    return correlationId!=0U;
}
}

bool UsbV2::RawTransport::begin(TxRequestHandler handler,void* context)
{
    txHandler_=handler;
    txContext_=context;
    hardwareId_=ESP.getEfuseMac();
    authorization_.bootEpoch=
        (static_cast<std::uint64_t>(esp_random())<<32U)|esp_random();
    authorization_.sessionToken=
        (static_cast<std::uint64_t>(esp_random())<<32U)|esp_random();
    clock_.reset();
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

bool UsbV2::RawTransport::makeHello()
{
    Hello hello;
    hello.role=Role::CAN_MULTI;
    hello.hardwareId=hardwareId_;
    hello.authorization=authorization_;
    hello.capabilities=CAP_CAN_RX|CAP_HEALTH|CAP_LIFECYCLE|
        CAP_TX_FLOW_CONTROL|CAP_TX_BUS1|CAP_TX_BUS2;
    hello.availableBusMask=0x06U;
    hello.busCount=2U;
    hello.buses[0]={CAN_MID_WIRE_BUS,CAN_MID_BITRATE};
    hello.buses[1]={SWCAN_WIRE_BUS,SWCAN_BITRATE};
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return encodeHello(hello,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(ControlType::HELLO),false);
}

bool UsbV2::RawTransport::sendCanFrame(const Can::Frame& frame)
{
    const std::uint8_t wireBus=usbBWireBusForInternal(frame.bus);
    // The powertrain MCP (internal bus 0) is not part of USB-B's slow-bus
    // contract. Both actual slow receivers preserve their own wire identities.
    if (wireBus==0xFFU)return true;
    CanRxRecord record;
    record.role=Role::CAN_MULTI;
    record.bus=wireBus;
    const std::uint32_t nowMs=static_cast<std::uint32_t>(
        esp_timer_get_time()/1000LL);
    const BusClockSample sample=clock_.next(record.bus,nowMs);
    record.sequence=sample.sequence;
    record.deltaTimeMs=sample.deltaTimeMs;
    record.canId=frame.id;
    record.flags=frame.flags;
    record.dlc=frame.dlc;
    record.data=frame.data;
    std::array<std::uint8_t,CAN_RX_RECORD_SIZE> wire{};
    return encodeCanRx(record,wire) && enqueueRaw(wire.data(),wire.size());
}

bool UsbV2::RawTransport::sendHealth(
    const std::uint32_t* counters,std::size_t counterCount,
    std::uint32_t busOffEvents,std::uint32_t recoveries,
    std::uint8_t stateFlags,std::uint8_t bus)
{
    const auto at=[counters,counterCount](std::size_t index)
    { return counters!=nullptr && index<counterCount?counters[index]:0U; };
    const Statistics stats=statistics();
    Health health;
    health.stateFlags=stateFlags;
    health.mcpOverflow=at(0U);
    health.rawDrops=stats.rawDrops;
    health.transportDrops=at(1U)+stats.rawDrops+stats.controlDrops;
    health.parserErrors=stats.parser.crcErrors+stats.parser.framingErrors;
    health.parserTimeouts=stats.parser.timeoutErrors;
    health.txAccepted=stats.txAccepted;
    health.txRejected=stats.txRejected;
    health.txResults=stats.txResults;
    health.queueHighWatermark=stats.queueHighWatermark;
    health.deadlineLate=at(2U);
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
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return encodeHealth(Role::CAN_MULTI,bus,health,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(ControlType::HEALTH),false);
}

bool UsbV2::RawTransport::sendTxResult(
    TxResultCode code,std::uint8_t txBuffer,std::uint32_t correlationId,
    std::uint32_t canId,std::uint64_t timestampUs,std::uint8_t bus)
{
    if (!markTxResponseQueued(correlationId))
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.unreservedTxResults;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    TxResult result;
    result.correlationId=correlationId;
    result.code=code;
    result.txBuffer=txBuffer;
    result.canId=canId;
    result.timestampUs=timestampUs;
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    if (!encodeTxResult(Role::CAN_MULTI,bus,result,wire,length))
    {
        restoreTxResponsePending(correlationId);
        return false;
    }
    const bool queued=enqueueControl(wire.data(),length,
        static_cast<std::uint8_t>(ControlType::TX_RESULT),true,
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

bool UsbV2::RawTransport::sendLifecycle(
    std::uint8_t event,std::uint8_t stateFlags,std::uint32_t sequence,
    std::uint32_t reason,std::uint64_t timestampUs)
{
    Lifecycle lifecycle;
    lifecycle.event=event;
    lifecycle.stateFlags=stateFlags;
    lifecycle.sequence=sequence;
    lifecycle.reason=reason;
    lifecycle.timestampUs=timestampUs;
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> wire{};
    std::size_t length=0U;
    return encodeLifecycle(Role::CAN_MULTI,CAN_MID_WIRE_BUS,lifecycle,wire,length) &&
        enqueueControl(wire.data(),length,
            static_cast<std::uint8_t>(ControlType::ERROR),false);
}

bool UsbV2::RawTransport::queueOutput(
    const EncodedRecord& record,bool control)
{
    QueueHandle_t target=queue_;
    if (control && record.kind==static_cast<std::uint8_t>(ControlType::TX_RESULT))
        target=criticalQueue_;
    if (target==nullptr || xQueueSend(target,&record,0)!=pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        if (control)++statistics_.controlDrops;else ++statistics_.rawDrops;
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

UsbV2::TxResponseReservation UsbV2::RawTransport::reserveTxResponse(
    std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    const TxResponseReservation result=txResponseCredits_.reserve(correlationId);
    portEXIT_CRITICAL(&statsMux_);
    return result;
}

bool UsbV2::RawTransport::markTxResponseQueued(std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    const bool marked=txResponseCredits_.markQueued(correlationId);
    portEXIT_CRITICAL(&statsMux_);
    return marked;
}

void UsbV2::RawTransport::restoreTxResponsePending(
    std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    (void)txResponseCredits_.restorePending(correlationId);
    portEXIT_CRITICAL(&statsMux_);
}

void UsbV2::RawTransport::releaseTxResponse(std::uint32_t correlationId)
{
    portENTER_CRITICAL(&statsMux_);
    (void)txResponseCredits_.releaseQueued(correlationId);
    portEXIT_CRITICAL(&statsMux_);
}

bool UsbV2::RawTransport::txResponseCreditsFull() const
{
    portENTER_CRITICAL(&statsMux_);
    const bool full=txResponseCredits_.full();
    portEXIT_CRITICAL(&statsMux_);
    return full;
}

bool UsbV2::RawTransport::sendProtocolDiagnostic(
    ProtocolDiagnosticReason reason)
{
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.protocolDiagnostics;
    const std::uint32_t sequence=++diagnosticSequence_;
    portEXIT_CRITICAL(&statsMux_);
    return sendLifecycle(PROTOCOL_DIAGNOSTIC_EVENT,0U,sequence,
        static_cast<std::uint32_t>(reason),
        static_cast<std::uint64_t>(esp_timer_get_time()));
}

void UsbV2::RawTransport::reportParserDiagnostics()
{
    const ParserStatistics current=controlParser_.statistics();
    if (current.crcErrors>parserReported_.crcErrors)
        (void)sendProtocolDiagnostic(ProtocolDiagnosticReason::PARSER_CRC);
    if (current.framingErrors>parserReported_.framingErrors)
        (void)sendProtocolDiagnostic(ProtocolDiagnosticReason::PARSER_FRAMING);
    if (current.timeoutErrors>parserReported_.timeoutErrors)
        (void)sendProtocolDiagnostic(ProtocolDiagnosticReason::PARSER_TIMEOUT);
    parserReported_=current;
}

bool UsbV2::RawTransport::enqueueRaw(
    const std::uint8_t* bytes,std::size_t length)
{
    if (bytes==nullptr || length!=CAN_RX_RECORD_SIZE)return false;
    EncodedRecord record;
    record.length=static_cast<std::uint8_t>(length);
    record.kind=CAN_RX_TYPE;
    std::copy_n(bytes,length,record.bytes.begin());
    return queueOutput(record,false);
}

bool UsbV2::RawTransport::enqueueControl(
    const std::uint8_t* bytes,std::size_t length,std::uint8_t kind,bool critical,
    bool txResultReservation,std::uint32_t resultCorrelationId)
{
    if (bytes==nullptr || length==0U || length>CONTROL_MAX_RECORD_SIZE)
        return false;
    EncodedRecord record;
    record.length=static_cast<std::uint8_t>(length);
    record.kind=kind;
    record.txResultReservation=txResultReservation;
    record.resultCorrelationId=resultCorrelationId;
    std::copy_n(bytes,length,record.bytes.begin());
    bool admitted=false;
    portENTER_CRITICAL(&statsMux_);
    admitted=admitControlOnce(
        serviceBudget_,record.budgetCharged,kind,length,millis());
    portEXIT_CRITICAL(&statsMux_);
    if (admitted)
    {
        if (queueOutput(record,true))return true;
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

void UsbV2::RawTransport::drainDeferredControl()
{
    if (deferredControlQueue_==nullptr || criticalQueue_==nullptr ||
        uxQueueSpacesAvailable(criticalQueue_)==0U)return;
    EncodedRecord record;
    if (xQueuePeek(deferredControlQueue_,&record,0)!=pdTRUE)return;
    if (!record.budgetCharged)
    {
        bool admitted=false;
        portENTER_CRITICAL(&statsMux_);
        admitted=admitControlOnce(serviceBudget_,record.budgetCharged,
            record.kind,record.length,millis());
        portEXIT_CRITICAL(&statsMux_);
        if (!admitted)return;
    }
    if (xQueueReceive(deferredControlQueue_,&record,0)==pdTRUE &&
        !queueOutput(record,true))
    {
        (void)xQueueSendToFront(deferredControlQueue_,&record,0);
        portENTER_CRITICAL(&statsMux_);
        --statistics_.controlDrops;
        portEXIT_CRITICAL(&statsMux_);
    }
}

bool UsbV2::RawTransport::writeRecord(const EncodedRecord& record)
{
    std::size_t offset=0U;
    const std::uint32_t startedAt=millis();
    while (offset<record.length &&
        static_cast<std::uint32_t>(millis()-startedAt)<20U)
    {
        std::size_t available=0U;
        if (uart_get_tx_buffer_free_size(UART_NUM_0,&available)!=ESP_OK)
        { taskYIELD();continue; }
        const std::size_t chunk=std::min<std::size_t>(
            record.length-offset,std::min(available,UART_WRITE_CHUNK));
        if (chunk==0U){taskYIELD();continue;}
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.uartWriteAttempts;
        portEXIT_CRITICAL(&statsMux_);
        const int written=uart_write_bytes(
            UART_NUM_0,reinterpret_cast<const char*>(record.bytes.data()+offset),chunk);
        portENTER_CRITICAL(&statsMux_);
        statistics_.uartBytesWritten+=static_cast<std::uint32_t>(std::max(written,0));
        if (written<=0)++statistics_.uartWriteFailures;
        portEXIT_CRITICAL(&statsMux_);
        if (written<=0){taskYIELD();continue;}
        offset+=static_cast<std::size_t>(written);
    }
    if (offset==record.length)return true;
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.uartDrops;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

bool UsbV2::RawTransport::requeueReservedTxResult(
    const EncodedRecord& record)
{
    if (criticalQueue_!=nullptr &&
        xQueueSendToFront(criticalQueue_,&record,0)==pdTRUE)return true;
    if (deferredControlQueue_!=nullptr &&
        xQueueSendToFront(deferredControlQueue_,&record,0)==pdTRUE)return true;
    // Retain the credit when the UART cannot retain its record. This stops
    // further TX admission instead of silently accepting a CAN TX without an
    // eventual result record.
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.criticalOverruns;
    portEXIT_CRITICAL(&statsMux_);
    return false;
}

void UsbV2::RawTransport::writerTaskEntry(void* parameter)
{
    static_cast<RawTransport*>(parameter)->writerLoop();
}

void UsbV2::RawTransport::writerLoop()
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

void UsbV2::RawTransport::handleControl(const ControlRecord& record)
{
    if (record.type!=ControlType::TX_REQUEST)return;
    std::uint32_t correlationId=0U;
    if (!txRequestHasResponseCorrelation(record,correlationId))
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        portEXIT_CRITICAL(&statsMux_);
        const bool zeroCorrelation=record.role==Role::HOST &&
            record.bus<=2U && record.payloadLength==34U &&
            littleU32(record.payload)==0U;
        (void)sendProtocolDiagnostic(zeroCorrelation
            ? ProtocolDiagnosticReason::ZERO_CORRELATION
            : ProtocolDiagnosticReason::MALFORMED_TX_REQUEST);
        return;
    }
    const TxResponseReservation reservation=reserveTxResponse(correlationId);
    if (reservation==TxResponseReservation::ALREADY_RESERVED)
    {
        (void)sendProtocolDiagnostic(
            ProtocolDiagnosticReason::DUPLICATE_CORRELATION);
        return;
    }
    if (reservation!=TxResponseReservation::RESERVED)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txAdmissionBackpressure;
        portEXIT_CRITICAL(&statsMux_);
        (void)sendProtocolDiagnostic(
            ProtocolDiagnosticReason::TX_CREDITS_EXHAUSTED);
        return;
    }
    bool withinRate=false;
    portENTER_CRITICAL(&statsMux_);
    withinRate=txRequestRateLimiter_.admit(millis());
    portEXIT_CRITICAL(&statsMux_);
    const std::uint32_t canId=static_cast<std::uint32_t>(record.payload[20]) |
        static_cast<std::uint32_t>(record.payload[21])<<8U |
        static_cast<std::uint32_t>(record.payload[22])<<16U |
        static_cast<std::uint32_t>(record.payload[23])<<24U;
    if (!withinRate)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        ++statistics_.txAdmissionBackpressure;
        portEXIT_CRITICAL(&statsMux_);
        (void)sendTxResult(TxResultCode::BACKPRESSURED,0xFFU,correlationId,
            canId,static_cast<std::uint64_t>(esp_timer_get_time()),
            record.bus == SWCAN_WIRE_BUS ? SWCAN_WIRE_BUS : CAN_MID_WIRE_BUS);
        return;
    }
    Can::TxRequest request;
    const TxRequestValidation validation=decodeAuthorizedTxRequest(
        record,authorization_,0x06U,record.bus,request);
    if (validation!=TxRequestValidation::ACCEPTED)
    {
        portENTER_CRITICAL(&statsMux_);
        ++statistics_.txRejected;
        portEXIT_CRITICAL(&statsMux_);
        TxResultCode code=TxResultCode::INVALID_REQUEST;
        if (validation==TxRequestValidation::UNAUTHORIZED)
            code=TxResultCode::UNAUTHORIZED;
        else if (validation==TxRequestValidation::NOT_WHITELISTED)
            code=TxResultCode::NOT_WHITELISTED;
        else if (validation==TxRequestValidation::UNSUPPORTED_BUS)
            code=TxResultCode::UNSUPPORTED_BUS;
        (void)sendTxResult(code,0xFFU,correlationId,canId,
            static_cast<std::uint64_t>(esp_timer_get_time()),
            record.bus == SWCAN_WIRE_BUS ? SWCAN_WIRE_BUS : CAN_MID_WIRE_BUS);
        return;
    }
    portENTER_CRITICAL(&statsMux_);
    ++statistics_.txAccepted;
    portEXIT_CRITICAL(&statsMux_);
    if (txHandler_!=nullptr)txHandler_(request,txContext_);
    else (void)sendTxResult(TxResultCode::CONTROLLER_REJECTED,0xFFU,
        correlationId,canId,static_cast<std::uint64_t>(esp_timer_get_time()),
        request.frame.bus);
}

void UsbV2::RawTransport::update()
{
    const std::uint32_t now=millis();
    if (helloDue(now,lastHelloAttemptMs_))
    {
        // Keep the authorization created in begin(); this is discovery only.
        // TX_RESULT continues to use the dedicated writer-priority queue.
        lastHelloAttemptMs_=now;
        (void)makeHello();
    }
    drainDeferredControl();
    ControlRecord record;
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
        if (controlParser_.feed(static_cast<std::uint8_t>(value),record,millis()))
            handleControl(record);
        reportParserDiagnostics();
    }
    portENTER_CRITICAL(&statsMux_);
    statistics_.parser=controlParser_.statistics();
    portEXIT_CRITICAL(&statsMux_);
}

UsbV2::RawTransport::Statistics UsbV2::RawTransport::statistics() const
{
    portENTER_CRITICAL(&statsMux_);
    const Statistics copy=statistics_;
    portEXIT_CRITICAL(&statsMux_);
    return copy;
}
