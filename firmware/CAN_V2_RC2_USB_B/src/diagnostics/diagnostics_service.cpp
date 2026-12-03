#include "diagnostics_service.h"
#include "elm_obd_codec.h"
#include "gvret_codec.h"

#include <can_protocol.h>
#include <esp_timer.h>
#include <lwip/sockets.h>

#include <array>
#include <cerrno>
#include <cctype>
#include <cstring>

#include "usb/binary_log_silencer.h"

namespace
{
    constexpr std::uint16_t ELM_PORT = 35000;
    constexpr std::uint16_t GVRET_PORT = 9091;
    constexpr std::uint8_t ELM_BUS = Diagnostics::Elm::BUS;
    constexpr std::uint32_t ELM_DEFAULT_REQUEST_ID =
        Diagnostics::Elm::DEFAULT_REQUEST_ID;
    constexpr std::uint32_t ELM_FUNCTIONAL_REQUEST_ID =
        Diagnostics::Elm::FUNCTIONAL_REQUEST_ID;
    constexpr std::uint32_t ELM_DEFAULT_FILTER_ID =
        Diagnostics::Elm::DEFAULT_FILTER_ID;
    constexpr std::uint32_t ELM_MIN_TIMEOUT_MS = 8;
    constexpr std::uint32_t ELM_MAX_TIMEOUT_MS = 300;
    constexpr std::size_t ELM_RESPONSE_CAPACITY = 96;
    // ELM захватывает только короткое окно ответа, а GVRET ограничен тем же
    // 250-ms freshness contract. Умеренные очереди оставляют запас для lwIP/OTA.
    constexpr std::size_t ELM_QUEUE_LENGTH = 64;
    constexpr std::size_t GVRET_QUEUE_LENGTH = 256;
    constexpr std::uint64_t GVRET_MAX_AGE_US = 250000;

    constexpr std::uint8_t GVRET_SEND_FRAME = Diagnostics::Gvret::SEND_FRAME;
    constexpr std::uint8_t GVRET_TIME_SYNC = 0x01;
    constexpr std::uint8_t GVRET_SET_CAN_CONFIG = 0x05;
    constexpr std::uint8_t GVRET_GET_CAN_CONFIG = 0x06;
    constexpr std::uint8_t GVRET_GET_DEVICE_INFO = 0x07;
    constexpr std::uint8_t GVRET_SET_SINGLEWIRE = 0x08;
    constexpr std::uint8_t GVRET_KEEP_ALIVE = 0x09;
    constexpr std::uint8_t GVRET_SET_SYSTEM_TYPE = 0x0A;
    constexpr std::uint8_t GVRET_ECHO_CAN_FRAME = Diagnostics::Gvret::ECHO_FRAME;
    constexpr std::uint8_t GVRET_GET_NUM_BUSES = 0x0C;
    constexpr std::uint8_t GVRET_GET_EXT_BUSES = 0x0D;

    int hexNibble(char value)
    {
        if (value >= '0' && value <= '9')return value - '0';
        if (value >= 'A' && value <= 'F')return value - 'A' + 10;
        if (value >= 'a' && value <= 'f')return value - 'a' + 10;
        return -1;
    }

    bool parseHexU32(
        const char* text,std::size_t length,std::uint32_t& output)
    {
        if (text == nullptr || length == 0 || length > 8)return false;
        std::uint32_t value = 0;
        for (std::size_t index = 0; index < length; ++index)
        {
            const int nibble = hexNibble(text[index]);
            if (nibble < 0)return false;
            value = (value << 4) | static_cast<std::uint32_t>(nibble);
        }
        output = value;
        return true;
    }

    bool parseHexBytes(
        const char* text,std::uint8_t* output,
        std::size_t& outputLength,std::size_t capacity)
    {
        if (text == nullptr || output == nullptr)return false;
        const std::size_t length = strlen(text);
        if (length == 0 || (length & 1U) != 0U || length / 2 > capacity)
            return false;
        outputLength = length / 2;
        for (std::size_t index = 0; index < outputLength; ++index)
        {
            const int high = hexNibble(text[index * 2]);
            const int low = hexNibble(text[index * 2 + 1]);
            if (high < 0 || low < 0)return false;
            output[index] = static_cast<std::uint8_t>((high << 4) | low);
        }
        return true;
    }

    void normalizeCommand(
        const char* source,char* destination,std::size_t capacity)
    {
        if (source == nullptr || destination == nullptr || capacity == 0)return;
        std::size_t output = 0;
        for (std::size_t index = 0; source[index] != '\0'; ++index)
        {
            if (source[index] == ' ' || source[index] == '\t')continue;
            if (output + 1 >= capacity)break;
            destination[output++] = static_cast<char>(
                toupper(static_cast<unsigned char>(source[index])));
        }
        destination[output] = '\0';
    }

    void writeU32(std::uint8_t* output,std::uint32_t value)
    {
        output[0] = static_cast<std::uint8_t>(value);
        output[1] = static_cast<std::uint8_t>(value >> 8);
        output[2] = static_cast<std::uint8_t>(value >> 16);
        output[3] = static_cast<std::uint8_t>(value >> 24);
    }

    std::uint32_t readU32(const std::uint8_t* input)
    {
        return static_cast<std::uint32_t>(input[0]) |
               (static_cast<std::uint32_t>(input[1]) << 8) |
               (static_cast<std::uint32_t>(input[2]) << 16) |
               (static_cast<std::uint32_t>(input[3]) << 24);
    }
}

Diagnostics::Service* Diagnostics::Service::instance_ = nullptr;

void Diagnostics::Service::update()
{
    updateFuelPoller();
}

std::uint8_t Diagnostics::Service::fuelLevelPercent() const
{
    return fuelLevelPercent_.load(std::memory_order_acquire);
}

void Diagnostics::Service::updateFuelPoller()
{
    if (!canService_.started())return;

    const std::uint32_t nowMs = millis();
    bool submitRequest = false;
    portENTER_CRITICAL(&fuelPollerMux_);
    fuelPoller_.update(nowMs);
    fuelLevelPercent_.store(
        fuelPoller_.fuelPercent(),std::memory_order_release);
    if (!elmCaptureActive_.load(std::memory_order_acquire) &&
        fuelPoller_.requestDue(nowMs))
    {
        // State changes before submitInternalTx() so a quick TX callback can
        // never race a still-idle request.
        fuelPoller_.markRequestSubmitted(nowMs);
        submitRequest = true;
    }
    portEXIT_CRITICAL(&fuelPollerMux_);

    if (!submitRequest)return;

    const std::uint8_t request[] = {0x01U,0x2FU};
    Can::Frame frame;
    if (!Elm::buildSingleFrameRequest(
            request,sizeof(request),ELM_FUNCTIONAL_REQUEST_ID,frame) ||
        !canService_.submitInternalTx(frame,&Service::fuelTransmitCompleted))
    {
        portENTER_CRITICAL(&fuelPollerMux_);
        fuelPoller_.markRequestNotSubmitted(nowMs);
        fuelLevelPercent_.store(
            fuelPoller_.fuelPercent(),std::memory_order_release);
        portEXIT_CRITICAL(&fuelPollerMux_);
    }
}

void Diagnostics::Service::fuelTransmitCompleted(
    const Can::TxOutcome& outcome)
{
    if (instance_ != nullptr)instance_->completeFuelTransmit(outcome);
}

void Diagnostics::Service::completeFuelTransmit(const Can::TxOutcome& outcome)
{
    std::uint8_t attempts = 0;
    portENTER_CRITICAL(&fuelPollerMux_);
    fuelPoller_.completeTransmit(outcome.status,millis());
    attempts = fuelPoller_.attempts();
    fuelLevelPercent_.store(
        fuelPoller_.fuelPercent(),std::memory_order_release);
    portEXIT_CRITICAL(&fuelPollerMux_);

    if (outcome.status == CorsaCanProtocol::TxStatus::SENT)
    {
        Serial.printf(
            "[OBD FUEL] PID 2F request #%u sent\n",
            static_cast<unsigned>(attempts));
    }
    else
    {
        Serial.printf(
            "[OBD FUEL] PID 2F TX status=%u\n",
            static_cast<unsigned>(outcome.status));
    }
}

void Diagnostics::Service::acceptFuelResponse(const Can::Frame& frame)
{
    bool accepted = false;
    std::uint8_t value = 0;
    portENTER_CRITICAL(&fuelPollerMux_);
    accepted = fuelPoller_.acceptResponse(frame,millis());
    value = fuelPoller_.fuelPercent();
    fuelLevelPercent_.store(value,std::memory_order_release);
    portEXIT_CRITICAL(&fuelPollerMux_);

    if (accepted)
        Serial.printf("[OBD FUEL] PID 2F response=%u%%\n",
                      static_cast<unsigned>(value));
}

Diagnostics::Service::Service(Can::Service& canService)
    : canService_(canService),
      elmServer_(ELM_PORT),
      gvretServer_(GVRET_PORT)
{
    instance_ = this;
}

bool Diagnostics::Service::begin()
{
    elmQueue_ = xQueueCreate(ELM_QUEUE_LENGTH,sizeof(Can::Frame));
    gvretQueue_ = xQueueCreate(GVRET_QUEUE_LENGTH,sizeof(Can::Frame));
    elmQueueMutex_ = xSemaphoreCreateMutex();
    gvretQueueMutex_ = xSemaphoreCreateMutex();
    if (elmQueue_ == nullptr || gvretQueue_ == nullptr ||
        elmQueueMutex_ == nullptr || gvretQueueMutex_ == nullptr)
    {
        Serial.println("[DIAG] Не удалось создать очереди/mutex ELM/GVRET");
        if (elmQueue_ != nullptr)vQueueDelete(elmQueue_);
        if (gvretQueue_ != nullptr)vQueueDelete(gvretQueue_);
        if (elmQueueMutex_ != nullptr)vSemaphoreDelete(elmQueueMutex_);
        if (gvretQueueMutex_ != nullptr)vSemaphoreDelete(gvretQueueMutex_);
        elmQueue_ = nullptr;
        gvretQueue_ = nullptr;
        elmQueueMutex_ = nullptr;
        gvretQueueMutex_ = nullptr;
        return false;
    }

    elmServer_.begin();
    elmServer_.setNoDelay(true);
    gvretServer_.begin();
    gvretServer_.setNoDelay(true);

    const BaseType_t elmResult = xTaskCreatePinnedToCore(
        elmTaskEntry,"elm327-tcp",8192,this,2,&elmTask_,0);
    const BaseType_t gvretResult = xTaskCreatePinnedToCore(
        gvretTaskEntry,"gvret-tcp",8192,this,3,&gvretTask_,0);
    if (elmResult != pdPASS || gvretResult != pdPASS)
    {
        if (elmTask_ != nullptr)vTaskDelete(elmTask_);
        if (gvretTask_ != nullptr)vTaskDelete(gvretTask_);
        elmTask_ = nullptr;
        gvretTask_ = nullptr;
        elmServer_.end();
        gvretServer_.end();
        vQueueDelete(elmQueue_);
        vQueueDelete(gvretQueue_);
        vSemaphoreDelete(elmQueueMutex_);
        vSemaphoreDelete(gvretQueueMutex_);
        elmQueue_ = nullptr;
        gvretQueue_ = nullptr;
        elmQueueMutex_ = nullptr;
        gvretQueueMutex_ = nullptr;
        return false;
    }

    Serial.printf(
        "[DIAG] ELM327 TCP :%u, GVRET/SavvyCAN TCP :%u, только MAD_DOG STA\n",
        ELM_PORT,GVRET_PORT);
    return true;
}

void Diagnostics::Service::observeCanFrame(const Can::Frame& frame)
{
    if (instance_ != nullptr)instance_->enqueueFrame(frame);
}

void Diagnostics::Service::enqueueFrame(const Can::Frame& frame)
{
    acceptFuelResponse(frame);

    // Без активного запроса ELM не копируем весь поток BUS0.
    if (elmCaptureActive_.load() && frame.bus == ELM_BUS &&
        elmQueue_ != nullptr && elmQueueMutex_ != nullptr &&
        xSemaphoreTake(elmQueueMutex_,0) == pdTRUE)
    {
        if (xQueueSend(elmQueue_,&frame,0) != pdTRUE)
        {
            Can::Frame discarded;
            xQueueReceive(elmQueue_,&discarded,0);
            elmDroppedOldest_.fetch_add(1);
            xQueueSend(elmQueue_,&frame,0);
        }
        xSemaphoreGive(elmQueueMutex_);
    }

    // SavvyCAN получает кадры только после binary handshake/keepalive.
    if (gvretStreamAllowed_.load() && gvretQueue_ != nullptr &&
        gvretQueueMutex_ != nullptr &&
        xSemaphoreTake(gvretQueueMutex_,0) == pdTRUE)
    {
        if (xQueueSend(gvretQueue_,&frame,0) != pdTRUE)
        {
            Can::Frame discarded;
            xQueueReceive(gvretQueue_,&discarded,0);
            gvretDroppedOldest_.fetch_add(1);
            xQueueSend(gvretQueue_,&frame,0);
        }
        xSemaphoreGive(gvretQueueMutex_);
    }
}

void Diagnostics::Service::acceptElmClient()
{
    if (elmClient_ && elmClient_.connected())
    {
        WiFiClient extra = elmServer_.available();
        if (extra)extra.stop();
        return;
    }

    if (elmClient_)elmClient_.stop();
    elmClient_ = elmServer_.available();
    elmCommandLength_ = 0;
    elmConnected_.store(static_cast<bool>(elmClient_));
    if (elmClient_)
    {
        elmClient_.setNoDelay(true);
        elmWritePrompt();
        Serial.println("[ELM] TCP-клиент подключён");
    }
}

void Diagnostics::Service::processElmInput()
{
    std::size_t processed = 0;
    while (elmClient_.available() > 0 && processed++ < 256)
    {
        const int input = elmClient_.read();
        if (input < 0)return;
        const char value = static_cast<char>(input);
        if (value == '\r' || value == '\n')
        {
            if (elmCommandLength_ == 0)continue;
            elmCommand_[elmCommandLength_] = '\0';
            if (elmEcho_)elmWriteLine(elmCommand_);
            handleElmCommand(elmCommand_);
            elmCommandLength_ = 0;
            continue;
        }
        if (value == '\b' || value == 0x7F)
        {
            if (elmCommandLength_ > 0)--elmCommandLength_;
            continue;
        }
        if (elmCommandLength_ + 1 < sizeof(elmCommand_))
            elmCommand_[elmCommandLength_++] = value;
    }
}

void Diagnostics::Service::elmLoop()
{
    std::uint32_t lastLogMs = 0;
    for (;;)
    {
        acceptElmClient();
        if (elmClient_ && elmClient_.connected())processElmInput();
        else elmConnected_.store(false);
        if (static_cast<std::uint32_t>(millis() - lastLogMs) >= 5000)
        {
            lastLogMs = millis();
            if (elmDroppedOldest_.load() != 0 ||
                gvretDroppedOldest_.load() != 0)
                Serial.printf(
                    "[DIAG] drop-oldest ELM=%lu GVRET=%lu\n",
                    static_cast<unsigned long>(elmDroppedOldest_.load()),
                    static_cast<unsigned long>(gvretDroppedOldest_.load()));
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void Diagnostics::Service::resetElmSettings()
{
    elmEcho_ = false;
    elmLinefeeds_ = false;
    elmSpaces_ = true;
    elmHeaders_ = false;
    elmRequestId_ = ELM_DEFAULT_REQUEST_ID;
    elmFilterEnabled_ = true;
    elmFilterExplicit_ = false;
    elmFilterId_ = ELM_DEFAULT_FILTER_ID;
    elmTimeoutMs_ = 80;
}

void Diagnostics::Service::handleElmCommand(const char* rawCommand)
{
    char command[80];
    normalizeCommand(rawCommand,command,sizeof(command));
    if (command[0] == '\0')
    {
        elmWritePrompt();
        return;
    }
    if (strncmp(command,"AT",2) == 0)
    {
        if (!handleElmAtCommand(command))elmWriteLine("?");
        elmWritePrompt();
        return;
    }
    handleElmObdCommand(command);
}

bool Diagnostics::Service::handleElmAtCommand(const char* command)
{
    if (strcmp(command,"ATZ") == 0)
    {
        resetElmSettings();
        elmWriteLine("ELM327 v1.5");
        elmWriteLine("OK");
        return true;
    }
    if (strcmp(command,"ATI") == 0 || strcmp(command,"AT@1") == 0)
    {
        elmWriteLine("ELM327 v1.5");
        return true;
    }
    if (strcmp(command,"ATE0") == 0 || strcmp(command,"ATE1") == 0)
    {
        elmEcho_ = command[3] == '1'; elmWriteLine("OK"); return true;
    }
    if (strcmp(command,"ATL0") == 0 || strcmp(command,"ATL1") == 0)
    {
        elmLinefeeds_ = command[3] == '1'; elmWriteLine("OK"); return true;
    }
    if (strcmp(command,"ATS0") == 0 || strcmp(command,"ATS1") == 0)
    {
        elmSpaces_ = command[3] == '1'; elmWriteLine("OK"); return true;
    }
    if (strcmp(command,"ATH0") == 0 || strcmp(command,"ATH1") == 0)
    {
        elmHeaders_ = command[3] == '1'; elmWriteLine("OK"); return true;
    }
    if (strcmp(command,"ATSP0") == 0 || strcmp(command,"ATSP6") == 0)
    {
        elmWriteLine("OK"); return true;
    }
    if (strncmp(command,"ATST",4) == 0)
    {
        std::uint32_t value = 0;
        if (strlen(command + 4) != 2 || !parseHexU32(command + 4,2,value))
        {
            elmWriteLine("?"); return true;
        }
        value *= 4;
        if (value == 0)value = 80;
        if (value < ELM_MIN_TIMEOUT_MS)value = ELM_MIN_TIMEOUT_MS;
        if (value > ELM_MAX_TIMEOUT_MS)value = ELM_MAX_TIMEOUT_MS;
        elmTimeoutMs_ = value;
        elmWriteLine("OK"); return true;
    }
    if (strncmp(command,"ATCRA",5) == 0)
    {
        const char* text = command + 5;
        if (*text == '\0')
        {
            elmFilterEnabled_ = false;
            elmFilterExplicit_ = false;
            elmFilterId_ = 0;
            elmWriteLine("OK"); return true;
        }
        std::uint32_t value = 0;
        if (strlen(text) == 3 && parseHexU32(text,3,value) && value <= 0x7FF)
        {
            elmFilterEnabled_ = true;
            elmFilterExplicit_ = true;
            elmFilterId_ = value;
            elmWriteLine("OK"); return true;
        }
        elmWriteLine("?"); return true;
    }
    if (strcmp(command,"ATDP") == 0)
    {
        elmWriteLine("AUTO, ISO 15765-4 (CAN 11/500)"); return true;
    }
    if (strcmp(command,"ATDPN") == 0)
    {
        elmWriteLine("A6"); return true;
    }
    if (strcmp(command,"ATRV") == 0)
    {
        elmWriteLine("12.6V"); return true;
    }
    if (strncmp(command,"ATSH",4) == 0)
    {
        std::uint32_t value = 0;
        if (strlen(command + 4) == 3 &&
            parseHexU32(command + 4,3,value) && value <= 0x7FF)
        {
            elmRequestId_ = value;
            if (value == ELM_FUNCTIONAL_REQUEST_ID)
            {
                elmFilterEnabled_ = false;
                elmFilterExplicit_ = false;
                elmFilterId_ = 0;
            }
            else if (value <= 0x7E7)
            {
                elmFilterEnabled_ = true;
                elmFilterExplicit_ = false;
                elmFilterId_ = value + 8;
            }
            elmWriteLine("OK"); return true;
        }
        elmWriteLine("?"); return true;
    }
    if (strcmp(command,"ATD") == 0 || strcmp(command,"ATWS") == 0)
    {
        resetElmSettings(); elmWriteLine("OK"); return true;
    }
    if (strncmp(command,"ATAT",4) == 0 ||
        strncmp(command,"ATCAF",5) == 0 ||
        strncmp(command,"ATCFC",5) == 0 ||
        strncmp(command,"ATCM",4) == 0 ||
        strncmp(command,"ATCF",4) == 0 ||
        strncmp(command,"ATFC",4) == 0 ||
        strcmp(command,"ATAL") == 0 || strcmp(command,"ATIB10") == 0)
    {
        elmWriteLine("OK"); return true;
    }
    // Полевой донор отвечал OK на прочие AT-команды: это сохраняет
    // совместимость с приложениями, которые посылают необязательную настройку.
    if (strncmp(command,"AT",2) == 0)
    {
        elmWriteLine("OK"); return true;
    }
    return false;
}

void Diagnostics::Service::handleElmObdCommand(const char* command)
{
    std::uint8_t request[7]{};
    std::size_t requestLength = 0;
    if (!parseHexBytes(command,request,requestLength,sizeof(request)))
    {
        elmWriteLine("?"); elmWritePrompt(); return;
    }
    elmCaptureActive_.store(true);
    if (!sendElmRequest(request,requestLength))
    {
        elmCaptureActive_.store(false);
        elmWriteLine("CAN ERROR"); elmWritePrompt(); return;
    }

    std::uint8_t payload[ELM_RESPONSE_CAPACITY]{};
    std::size_t payloadLength = 0;
    std::uint32_t responseId = 0;
    const bool received = waitElmResponse(
        request,requestLength,payload,payloadLength,responseId);
    elmCaptureActive_.store(false);
    if (!received)
    {
        elmWriteLine("NO DATA"); elmWritePrompt(); return;
    }
    elmWritePayload(responseId,payload,payloadLength);
    elmWritePrompt();
}

bool Diagnostics::Service::sendElmRequest(
    const std::uint8_t* request,
    std::size_t length)
{
    if (request == nullptr || length == 0 || length > 7)return false;
    if (elmQueueMutex_ == nullptr ||
        xSemaphoreTake(elmQueueMutex_,pdMS_TO_TICKS(20)) != pdTRUE)
        return false;
    xQueueReset(elmQueue_);
    xSemaphoreGive(elmQueueMutex_);
    Can::Frame frame;
    if (!Elm::buildSingleFrameRequest(
            request,length,elmRequestId_.load(),frame))
        return false;
    const Can::TxOutcome outcome = canService_.transmit(frame);
    if (outcome.status != CorsaCanProtocol::TxStatus::SENT)
        Serial.printf("[ELM TX] id=%03lX status=%u\n",
                      static_cast<unsigned long>(frame.id),
                      static_cast<unsigned>(outcome.status));
    return outcome.status == CorsaCanProtocol::TxStatus::SENT;
}

bool Diagnostics::Service::elmResponseIdAccepted(std::uint32_t id) const
{
    return Elm::responseIdAccepted(
        elmRequestId_.load(),
        elmFilterEnabled_.load(),
        elmFilterExplicit_.load(),
        elmFilterId_.load(),
        id);
}

bool Diagnostics::Service::waitElmResponse(
    const std::uint8_t* request,std::size_t requestLength,
    std::uint8_t* payload,std::size_t& payloadLength,
    std::uint32_t& responseId)
{
    const std::uint32_t started = millis();
    Elm::IsoTpAssembler assembler;

    while (static_cast<std::uint32_t>(millis() - started) < elmTimeoutMs_)
    {
        Can::Frame frame;
        bool received = false;
        if (elmQueueMutex_ != nullptr &&
            xSemaphoreTake(elmQueueMutex_,pdMS_TO_TICKS(1)) == pdTRUE)
        {
            received = xQueueReceive(elmQueue_,&frame,0) == pdTRUE;
            xSemaphoreGive(elmQueueMutex_);
        }
        if (!received)
        {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        if (frame.bus != ELM_BUS ||
            (frame.flags & (CorsaCanProtocol::FLAG_EXTENDED |
                            CorsaCanProtocol::FLAG_RTR)) != 0U ||
            !elmResponseIdAccepted(frame.id))continue;

        const Elm::IsoTpAssembler::Result result =
            assembler.consume(frame,request,requestLength);
        if (result == Elm::IsoTpAssembler::Result::NEED_FLOW_CONTROL)
        {
            if (!sendElmFlowControl(assembler.responseId()))
                assembler.reset();
            continue;
        }
        if (result == Elm::IsoTpAssembler::Result::COMPLETE)
        {
            payloadLength = assembler.payloadLength();
            if (payloadLength > ELM_RESPONSE_CAPACITY)return false;
            memcpy(payload,assembler.payload(),payloadLength);
            responseId = assembler.responseId();
            return true;
        }
    }
    return false;
}

bool Diagnostics::Service::sendElmFlowControl(std::uint32_t responseId)
{
    std::uint32_t id = 0;
    if (elmRequestId_ <= 0x7E7 && responseId == elmRequestId_ + 8)
        id = elmRequestId_;
    else if (responseId >= 0x7E8 && responseId <= 0x7EF)
        id = responseId - 8;
    else
        return false;
    Can::Frame frame;
    frame.bus = ELM_BUS;
    frame.id = id;
    frame.dlc = 8;
    frame.data[0] = 0x30;
    return canService_.transmit(frame).status ==
           CorsaCanProtocol::TxStatus::SENT;
}

bool Diagnostics::Service::writeSocketFully(
    WiFiClient& client,
    const std::uint8_t* bytes,
    std::size_t length,
    std::uint32_t timeoutMs)
{
    if (!client.connected() || bytes == nullptr || length == 0 ||
        client.fd() < 0)return false;
    Network::Detail::ProductionWriter writer(2,timeoutMs,timeoutMs);
    const std::uint32_t started = millis();
    if (!writer.begin(length,client.fd(),1,started))return false;
    for (;;)
    {
        const std::uint32_t now = millis();
        const Network::Detail::WriterDecision preparation =
            writer.prepare(now,client.fd(),1,client.connected());
        if (preparation.action == Network::Detail::WriterAction::CLOSE)
            return false;
        if (preparation.action == Network::Detail::WriterAction::WAIT)
        {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        errno = 0;
        const int sent = ::send(
            writer.socketFd(),
            bytes + writer.offset(),
            writer.length() - writer.offset(),
            MSG_DONTWAIT);
        const int sendErrno = sent < 0 ? errno : 0;
        const Network::Detail::WriterDecision result =
            writer.recordSendResult(sent,sendErrno,now);
        if (result.action == Network::Detail::WriterAction::COMPLETE)
            return true;
        if (result.action == Network::Detail::WriterAction::CLOSE)
            return false;
        if (static_cast<std::uint32_t>(now - started) >= timeoutMs)
            return false;
        if (result.action == Network::Detail::WriterAction::RETRY)
            vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void Diagnostics::Service::elmWriteLine(const char* text)
{
    std::array<std::uint8_t,128> output{};
    std::size_t length = 0;
    if (text != nullptr)
    {
        const std::size_t textLength = strlen(text);
        if (textLength + 2 > output.size())return;
        memcpy(output.data(),text,textLength);
        length = textLength;
    }
    output[length++] = '\r';
    if (elmLinefeeds_)output[length++] = '\n';
    if (!writeSocketFully(elmClient_,output.data(),length,500))
        elmClient_.stop();
}

void Diagnostics::Service::elmWritePrompt()
{
    const std::uint8_t promptCrLf[] = {'\r','\n','>'};
    const std::uint8_t promptCr[] = {'\r','>'};
    const std::uint8_t* bytes =
        elmLinefeeds_ ? promptCrLf : promptCr;
    const std::size_t length =
        elmLinefeeds_ ? sizeof(promptCrLf) : sizeof(promptCr);
    if (!writeSocketFully(elmClient_,bytes,length,500))
        elmClient_.stop();
}

void Diagnostics::Service::elmWritePayload(
    std::uint32_t responseId,
    const std::uint8_t* payload,
    std::size_t length)
{
    static const char HEX_DIGITS[] = "0123456789ABCDEF";
    std::array<std::uint8_t,384> output{};
    std::size_t outputLength = 0;
    const auto append = [&output,&outputLength](std::uint8_t value)
    {
        if (outputLength >= output.size())return false;
        output[outputLength++] = value;
        return true;
    };
    bool wrote = false;
    if (elmHeaders_)
    {
        char header[9]{};
        if (responseId <= 0x7FF)
            snprintf(header,sizeof(header),"%03lX",
                     static_cast<unsigned long>(responseId));
        else
            snprintf(header,sizeof(header),"%08lX",
                     static_cast<unsigned long>(responseId));
        for (std::size_t index = 0; header[index] != '\0'; ++index)
            if (!append(static_cast<std::uint8_t>(header[index])))return;
        wrote = true;
        if (length <= 7)
        {
            if (elmSpaces_ && !append(' '))return;
            if (!append(HEX_DIGITS[(length >> 4) & 0x0F]) ||
                !append(HEX_DIGITS[length & 0x0F]))return;
        }
    }
    for (std::size_t index = 0; index < length; ++index)
    {
        if (elmSpaces_ && wrote && !append(' '))return;
        if (!append(HEX_DIGITS[(payload[index] >> 4) & 0x0F]) ||
            !append(HEX_DIGITS[payload[index] & 0x0F]))return;
        wrote = true;
    }
    if (elmHeaders_ && length <= 7)
    {
        for (std::size_t index = length; index < 7; ++index)
        {
            if (elmSpaces_ && !append(' '))return;
            if (!append('0') || !append('0'))return;
        }
    }
    if (!append('\r') || (elmLinefeeds_ && !append('\n')))return;
    if (!writeSocketFully(
            elmClient_,output.data(),outputLength,500))
        elmClient_.stop();
}

void Diagnostics::Service::acceptGvretClient()
{
    if (gvretClient_ && gvretClient_.connected())
    {
        WiFiClient extra = gvretServer_.available();
        if (extra)extra.stop();
        return;
    }
    WiFiClient nextClient = gvretServer_.available();
    if (!nextClient && !gvretClient_ &&
        !gvretParser_.binaryMode &&
        !gvretStreamAllowed_.load() &&
        !gvretPending_.active)
    {
        // The task polls every millisecond. Do not reset a FreeRTOS queue and
        // take its mutex continuously while no GVRET session exists.
        return;
    }
    if (gvretClient_)gvretClient_.stop();
    gvretClient_ = nextClient;
    resetGvretParser();
    gvretParser_.binaryMode = false;
    gvretBinaryModeMirror_.store(false);
    gvretStreamAllowed_.store(false);
    gvretPending_ = PendingSocketWrite();
    if (++gvretGeneration_ == 0)++gvretGeneration_;
    if (gvretQueueMutex_ != nullptr &&
        xSemaphoreTake(gvretQueueMutex_,pdMS_TO_TICKS(20)) == pdTRUE)
    {
        xQueueReset(gvretQueue_);
        xSemaphoreGive(gvretQueueMutex_);
    }
    if (gvretClient_)
    {
        gvretClient_.setNoDelay(true);
        Serial.println("[GVRET] SavvyCAN TCP-клиент подключён");
    }
}

void Diagnostics::Service::gvretLoop()
{
    for (;;)
    {
        acceptGvretClient();
        if (gvretClient_ && gvretClient_.connected())
        {
            flushGvretWrite();
            if (gvretPending_.active)
            {
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }
            processGvretInput();
            drainGvretFrames();
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void Diagnostics::Service::resetGvretParser()
{
    gvretParser_.waitingForCommand = false;
    gvretParser_.commandValid = false;
    gvretParser_.command = 0;
    gvretParser_.offset = 0;
    gvretParser_.expectedLength = 0;
    gvretParser_.expectedKnown = false;
}

void Diagnostics::Service::processGvretInput()
{
    std::size_t processed = 0;
    while (gvretClient_.available() > 0 && processed++ < 256)
    {
        const int raw = gvretClient_.read();
        if (raw < 0)return;
        const std::uint8_t value = static_cast<std::uint8_t>(raw);
        if (!gvretParser_.waitingForCommand)
        {
            if (value == 0xE7)
            {
                gvretParser_.binaryMode = true;
                gvretBinaryModeMirror_.store(true);
                gvretStreamAllowed_.store(false);
                resetGvretParser();
                if (gvretQueueMutex_ != nullptr &&
                    xSemaphoreTake(
                        gvretQueueMutex_,pdMS_TO_TICKS(20)) == pdTRUE)
                {
                    xQueueReset(gvretQueue_);
                    xSemaphoreGive(gvretQueueMutex_);
                }
            }
            else if (gvretParser_.binaryMode && value == 0xF1)
            {
                gvretParser_.waitingForCommand = true;
            }
            continue;
        }
        if (!gvretParser_.commandValid)
        {
            gvretParser_.commandValid = true;
            beginGvretCommand(value);
            continue;
        }
        processGvretPayloadByte(value);
    }
}

void Diagnostics::Service::beginGvretCommand(std::uint8_t command)
{
    gvretParser_.command = command;
    gvretParser_.offset = 0;
    gvretParser_.expectedKnown = false;
    if (command == GVRET_TIME_SYNC || command == GVRET_GET_CAN_CONFIG ||
        command == GVRET_GET_DEVICE_INFO || command == GVRET_KEEP_ALIVE ||
        command == GVRET_GET_NUM_BUSES || command == GVRET_GET_EXT_BUSES)
    {
        handleGvretCommand(command,nullptr,0);
        resetGvretParser();
    }
    else if (command == GVRET_SET_CAN_CONFIG)
    {
        gvretParser_.expectedLength = 10;
        gvretParser_.expectedKnown = true;
    }
    else if (command == GVRET_SET_SINGLEWIRE || command == GVRET_SET_SYSTEM_TYPE)
    {
        gvretParser_.expectedLength = 1;
        gvretParser_.expectedKnown = true;
    }
    else if (command != GVRET_SEND_FRAME && command != GVRET_ECHO_CAN_FRAME)
    {
        resetGvretParser();
    }
}

void Diagnostics::Service::processGvretPayloadByte(std::uint8_t value)
{
    if (gvretParser_.offset >= sizeof(gvretParser_.buffer))
    {
        resetGvretParser(); return;
    }
    gvretParser_.buffer[gvretParser_.offset++] = value;
    if ((gvretParser_.command == GVRET_SEND_FRAME ||
         gvretParser_.command == GVRET_ECHO_CAN_FRAME) &&
        !gvretParser_.expectedKnown && gvretParser_.offset >= 6)
    {
        std::size_t expectedLength = 0;
        if (!Gvret::hostFramePayloadLength(
                gvretParser_.buffer,
                gvretParser_.offset,
                expectedLength))
        {
            resetGvretParser(); return;
        }
        gvretParser_.expectedLength = expectedLength;
        gvretParser_.expectedKnown = true;
    }
    if (gvretParser_.expectedKnown &&
        gvretParser_.offset >= gvretParser_.expectedLength)
    {
        handleGvretCommand(
            gvretParser_.command,gvretParser_.buffer,gvretParser_.offset);
        resetGvretParser();
    }
}

void Diagnostics::Service::handleGvretCommand(
    std::uint8_t command,
    const std::uint8_t* payload,
    std::size_t length)
{
    if (command == GVRET_TIME_SYNC)
    {
        std::uint8_t reply[4];
        writeU32(reply,static_cast<std::uint32_t>(esp_timer_get_time()));
        sendGvretReply(command,reply,sizeof(reply));
    }
    else if (command == GVRET_GET_CAN_CONFIG)
    {
        std::uint8_t reply[10]{};
        for (std::uint8_t bus = 0; bus < 2; ++bus)
        {
            reply[bus * 5] =
                (canService_.busEnabled(bus) ? 0x01 : 0x00) |
                (canService_.busListenOnly(bus) ? 0x10 : 0x00);
            writeU32(&reply[bus * 5 + 1],canService_.busSpeed(bus));
        }
        sendGvretReply(command,reply,sizeof(reply));
    }
    else if (command == GVRET_GET_DEVICE_INFO)
    {
        const std::uint8_t reply[6] = {0x34,0x12,0,0,0,0};
        sendGvretReply(command,reply,sizeof(reply));
    }
    else if (command == GVRET_KEEP_ALIVE)
    {
        const std::uint8_t reply[2] = {0xDE,0xAD};
        sendGvretReply(command,reply,sizeof(reply));
        if (!gvretStreamAllowed_.load() &&
            gvretQueueMutex_ != nullptr &&
            xSemaphoreTake(
                gvretQueueMutex_,pdMS_TO_TICKS(20)) == pdTRUE)
        {
            xQueueReset(gvretQueue_);
            xSemaphoreGive(gvretQueueMutex_);
        }
        gvretStreamAllowed_.store(true);
        gvretEnableAtMs_ = millis() + 200;
    }
    else if (command == GVRET_GET_NUM_BUSES)
    {
        const std::uint8_t reply = 2;
        sendGvretReply(command,&reply,1);
    }
    else if (command == GVRET_GET_EXT_BUSES)
    {
        const std::uint8_t reply[15]{};
        sendGvretReply(command,reply,sizeof(reply));
    }
    else if (command == GVRET_SET_CAN_CONFIG && payload != nullptr && length == 10)
    {
        for (std::uint8_t bus = 0; bus < 2; ++bus)
        {
            const std::uint8_t flags = payload[bus * 5];
            canService_.configureBus(
                bus,(flags & 0x01U) != 0U,
                readU32(&payload[bus * 5 + 1]),
                (flags & 0x10U) != 0U);
        }
        handleGvretCommand(GVRET_GET_CAN_CONFIG,nullptr,0);
    }
    else if ((command == GVRET_SEND_FRAME || command == GVRET_ECHO_CAN_FRAME) &&
             payload != nullptr)
    {
        Can::Frame frame;
        if (!Gvret::decodeHostFrame(payload,length,frame))return;
        if (command == GVRET_ECHO_CAN_FRAME)
        {
            frame.timestampUs =
                static_cast<std::uint64_t>(esp_timer_get_time());
            sendGvretFrame(frame);
            return;
        }

        const Can::TxOutcome outcome = canService_.transmit(frame);
        Serial.printf(
            "[GVRET TX] bus=%u id=%08lX dlc=%u status=%u\n",
            frame.bus,static_cast<unsigned long>(frame.id),frame.dlc,
            static_cast<unsigned>(outcome.status));
    }
}

void Diagnostics::Service::sendGvretReply(
    std::uint8_t command,
    const std::uint8_t* payload,
    std::size_t length)
{
    if (length + 2 > 80)return;
    std::array<std::uint8_t,80> packet{};
    packet[0] = 0xF1;
    packet[1] = command;
    if (payload != nullptr && length > 0)
        memcpy(packet.data() + 2,payload,length);
    if (!writeSocketFully(
            gvretClient_,packet.data(),length + 2,500))
        gvretClient_.stop();
}

void Diagnostics::Service::drainGvretFrames()
{
    if (!gvretParser_.binaryMode || !gvretStreamAllowed_.load() ||
        static_cast<std::int32_t>(millis() - gvretEnableAtMs_) < 0)return;
    if (gvretPending_.active)
    {
        flushGvretWrite();
        if (gvretPending_.active)return;
    }
    for (std::size_t index = 0; index < 128; ++index)
    {
        Can::Frame frame;
        bool received = false;
        if (gvretQueueMutex_ != nullptr &&
            xSemaphoreTake(gvretQueueMutex_,pdMS_TO_TICKS(2)) == pdTRUE)
        {
            received = xQueueReceive(gvretQueue_,&frame,0) == pdTRUE;
            xSemaphoreGive(gvretQueueMutex_);
        }
        if (!received)return;
        const std::uint64_t now = static_cast<std::uint64_t>(esp_timer_get_time());
        if (now - frame.timestampUs > GVRET_MAX_AGE_US)continue;
        sendGvretFrame(frame);
        flushGvretWrite();
        if (gvretPending_.active)return;
    }
}

void Diagnostics::Service::sendGvretFrame(const Can::Frame& frame)
{
    if (gvretPending_.active || !gvretClient_.connected())return;
    if ((frame.flags & CorsaCanProtocol::FLAG_RTR) != 0U)
    {
        const std::uint32_t count =
            gvretUnsupportedRtrFrames_.fetch_add(1) + 1;
        if (count == 1 || (count % 64U) == 0U)
            Serial.printf(
                "[GVRET] RTR cannot be represented by legacy GVRET; "
                "dropped=%lu\n",
                static_cast<unsigned long>(count));
        return;
    }
    gvretPending_ = PendingSocketWrite();
    gvretPending_.length = Gvret::encodeDeviceFrame(
        frame,
        static_cast<std::uint32_t>(frame.timestampUs),
        gvretPending_.bytes,
        sizeof(gvretPending_.bytes));
    if (gvretPending_.length == 0)return;
    gvretPending_.active = true;
    gvretPending_.rawFrame = true;
    gvretPending_.capturedAtMs =
        static_cast<std::uint32_t>(frame.timestampUs / 1000ULL);
    if (!gvretPending_.writer.begin(
            gvretPending_.length,
            gvretClient_.fd(),
            gvretGeneration_,
            millis()))
        gvretPending_ = PendingSocketWrite();
}

bool Diagnostics::Service::flushGvretWrite()
{
    if (!gvretPending_.active)return true;
    const std::uint32_t now = millis();
    if (gvretPending_.rawFrame &&
        gvretPending_.writer.offset() == 0 &&
        static_cast<std::uint32_t>(
            now - gvretPending_.capturedAtMs) >
            static_cast<std::uint32_t>(GVRET_MAX_AGE_US / 1000ULL))
    {
        gvretPending_ = PendingSocketWrite();
        return true;
    }

    const Network::Detail::WriterDecision preparation =
        gvretPending_.writer.prepare(
            now,
            gvretClient_.fd(),
            gvretGeneration_,
            gvretClient_.connected());
    if (preparation.action == Network::Detail::WriterAction::CLOSE)
    {
        gvretClient_.stop();
        gvretPending_ = PendingSocketWrite();
        return false;
    }
    if (preparation.action == Network::Detail::WriterAction::WAIT)
        return true;

    errno = 0;
    const int sent = ::send(
        gvretPending_.writer.socketFd(),
        gvretPending_.bytes + gvretPending_.writer.offset(),
        gvretPending_.writer.length() - gvretPending_.writer.offset(),
        MSG_DONTWAIT);
    const int sendErrno = sent < 0 ? errno : 0;
    const Network::Detail::WriterDecision result =
        gvretPending_.writer.recordSendResult(sent,sendErrno,now);
    if (result.action == Network::Detail::WriterAction::COMPLETE)
    {
        gvretPending_ = PendingSocketWrite();
        return true;
    }
    if (result.action == Network::Detail::WriterAction::CLOSE)
    {
        gvretClient_.stop();
        gvretPending_ = PendingSocketWrite();
        return false;
    }
    return true;
}

void Diagnostics::Service::elmTaskEntry(void* parameter)
{
    static_cast<Service*>(parameter)->elmLoop();
}

void Diagnostics::Service::gvretTaskEntry(void* parameter)
{
    static_cast<Service*>(parameter)->gvretLoop();
}

bool Diagnostics::Service::elmConnected() const
{
    return elmConnected_.load();
}
bool Diagnostics::Service::elmEchoEnabled() const
{
    return elmEcho_.load();
}
bool Diagnostics::Service::elmLinefeedsEnabled() const
{
    return elmLinefeeds_.load();
}
bool Diagnostics::Service::elmSpacesEnabled() const
{
    return elmSpaces_.load();
}
bool Diagnostics::Service::elmHeadersEnabled() const
{
    return elmHeaders_.load();
}
std::uint32_t Diagnostics::Service::elmRequestId() const
{
    return elmRequestId_.load();
}
bool Diagnostics::Service::elmFilterEnabled() const
{
    return elmFilterEnabled_.load();
}
bool Diagnostics::Service::elmFilterExplicit() const
{
    return elmFilterExplicit_.load();
}
std::uint32_t Diagnostics::Service::elmFilterId() const
{
    return elmFilterId_.load();
}
std::uint32_t Diagnostics::Service::elmTimeoutMs() const
{
    return elmTimeoutMs_.load();
}
bool Diagnostics::Service::gvretStreamAllowed() const
{
    return gvretStreamAllowed_.load();
}
bool Diagnostics::Service::gvretBinaryMode() const
{
    return gvretBinaryModeMirror_.load();
}
std::uint32_t Diagnostics::Service::gvretUnsupportedRtrFrames() const
{
    return gvretUnsupportedRtrFrames_.load();
}

std::uint32_t Diagnostics::Service::elmTaskStackHighWaterBytes() const
{
    return elmTask_ == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(elmTask_));
}

std::uint32_t Diagnostics::Service::gvretTaskStackHighWaterBytes() const
{
    return gvretTask_ == nullptr ? 0U : static_cast<std::uint32_t>(
        uxTaskGetStackHighWaterMark(gvretTask_));
}
