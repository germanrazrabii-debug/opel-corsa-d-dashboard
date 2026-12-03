#include <unity.h>
#include "can/mcp2515_driver.h"
#include <array>
#include <cassert>
#include <cstdio>

class Spi : public Can::Mcp2515Transport {
public:
    std::array<unsigned char,256> r{};
    unsigned command=0,phase=0,addr=0,mask=0,beginWhileLow=0;
    bool low=false, successOnIntf=false, successOnAbort=false;
    bool holdAbort=false, corruptOsm=false, aborted=false;
    unsigned abortWrites=0;
    Spi(){reset();}
    void reset(){r.fill(0);r[0x0e]=0x80;r[0x0f]=0x87;}
    void beginTransaction() override {
        if(low){++beginWhileLow;return;}
        low=true;command=phase=addr=0;
    }
    void endTransaction() override {
        if(command==0x90)r[0x2c]&=~1;
        if(command==0x94)r[0x2c]&=~2;
        low=false;
    }
    void delayMilliseconds(std::uint32_t) override {}
    std::uint8_t transfer(std::uint8_t v) override {
        if(!low)return 0xff;
        if(phase++==0){
            command=v;
            if(v==0xc0)reset();
            if(v==0x90)addr=0x61;
            if(v==0x94)addr=0x71;
            if(v==0x81)r[0x30]|=8;
            return 0;
        }
        if(command==0x03){
            if(phase==2){addr=v;return 0;}
            if(addr==0x2c && successOnIntf){successOnIntf=false;r[0x30]=0;r[0x2c]|=4;}
            if(addr==0x0f && corruptOsm)return r[addr++]&~8;
            return r[addr++];
        }
        if(command==0x90||command==0x94)return r[addr++];
        if(command==0x02){if(phase==2)addr=v;else r[addr++]=v;return 0;}
        if(command==0x05){
            if(phase==2)addr=v;
            else if(phase==3)mask=v;
            else {
                if(addr==0x30 && mask==8 && v==0){
                    ++abortWrites;aborted=true;
                    if(successOnAbort){r[0x30]=0;r[0x2c]|=4;return 0;}
                    if(holdAbort)return 0;
                }
                r[addr]=(r[addr]&~mask)|(v&mask);
                if(addr==0x0f)r[0x0e]=(r[0x0e]&31)|(r[0x0f]&224);
            }
            return 0;
        }
        if(command==0xa0)return ((r[0x30]&8)?4:0)|((r[0x40]&8)?16:0)|((r[0x50]&8)?64:0);
        if(command==0xb0)return ((r[0x2c]&1)?64:0)|((r[0x2c]&2)?128:0);
        return 0;
    }
    void fillRx(unsigned bits){
        r[0x2c]=(r[0x2c]&~3)|bits;
        r[0x61]=0x20;r[0x65]=8;r[0x71]=0x21;r[0x75]=8;
    }
};

Can::Frame frame(){Can::Frame f;f.id=0x7df;f.dlc=8;return f;}
void begin(Can::Mcp2515Driver& d,Can::TxOperation& op,Can::TxOutcome& out){
    assert(d.beginSendFrame(frame(),op,out,20));
    assert(out.delivery==Can::TxDelivery::UNKNOWN);
}
void testMcpAuditRegressions(){
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        assert(s.r[0x0f]&8);
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        Can::Frame rx;
        for(unsigned i=0;i<31;++i){s.fillRx(1);assert(d.readFrame(rx)==Can::ReadResult::FRAME_READY);assert(!s.low);}
        s.fillRx(3);assert(d.readFrame(rx)==Can::ReadResult::FRAME_READY);assert(!s.low);
        assert((s.r[0x2c]&3)==2);
        assert(!d.pollSendFrame(op,1,out));assert(s.beginWhileLow==0);
        assert(d.readFrame(rx)==Can::ReadResult::FRAME_READY);
        assert(rx.mcpRxBuffer==1);assert((s.r[0x2c]&3)==0);assert(!s.low);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);s.corruptOsm=true;
        assert(!d.configure(500000,false));assert(!d.enabled());
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.r[0x30]=0x28;s.successOnIntf=true;
        assert(d.pollSendFrame(op,1,out));
        assert(out.delivery==Can::TxDelivery::SENT);
        assert(out.status==CorsaCanProtocol::TxStatus::SENT);assert(s.abortWrites==0);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.r[0x30]=0x20;
        assert(d.pollSendFrame(op,1,out));assert(out.delivery==Can::TxDelivery::NOT_SENT);
        assert(out.status==CorsaCanProtocol::TxStatus::ARBITRATION_LOST);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.successOnAbort=true;
        assert(d.pollSendFrame(op,20,out));assert(s.aborted);
        assert(out.delivery==Can::TxDelivery::SENT);
        assert(s.r[0x2c]&4); // completion evidence survives reporting
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        assert(d.pollSendFrame(op,20,out));assert(s.aborted);
        assert(out.delivery==Can::TxDelivery::UNKNOWN);
        // Even a later success cannot change the already returned UNKNOWN
        // or cause automatic replay.
        s.r[0x2c]|=4;
        assert(!op.active);assert(out.delivery==Can::TxDelivery::UNKNOWN);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.holdAbort=true;s.r[0x30]|=0x20;
        assert(d.pollSendFrame(op,20,out));assert(out.delivery==Can::TxDelivery::UNKNOWN);
        const auto writes=s.abortWrites;
        s.r[0x40]=8;s.r[0x50]=8;Can::TxOperation next;Can::TxOutcome rejected;
        assert(!d.beginSendFrame(frame(),next,rejected));
        assert(rejected.status==CorsaCanProtocol::TxStatus::NO_FREE_TX_BUFFER);
        assert(s.abortWrites==writes);assert(s.r[0x30]&8);
        // Late completion releases only that buffer; next explicit request
        // clears stale evidence before RTS and returns to UNKNOWN.
        s.r[0x30]=0;s.r[0x2c]|=4;begin(d,next,rejected);
        assert((s.r[0x2c]&4)==0);assert(rejected.delivery==Can::TxDelivery::UNKNOWN);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.r[0x30]=0x10;
        assert(d.pollSendFrame(op,1,out));assert(out.delivery==Can::TxDelivery::UNKNOWN);
    }
    {
        Spi s;Can::Mcp2515Driver d(s);assert(d.configure(500000,false));
        Can::TxOperation op;Can::TxOutcome out;begin(d,op,out);
        s.r[0x30]=0xff;
        assert(d.pollSendFrame(op,20,out));assert(out.delivery==Can::TxDelivery::UNKNOWN);
        assert(s.abortWrites==0);assert(s.r[0x30]==0xff);
    }
    std::puts("PASS: RX boundary/RXIF; verified OSM; MLOA->success; terminal arbitration; abort race; abort unknown; recovery timeout/late completion; TXERR unknown");
}


#include "usb/usb_protocol_v1.h"
void testLegacyNoiseAccounting()
{
    Usb::Packet packet;
    packet.type=Usb::FrameType::CAN_RX;packet.role=Usb::Role::CAN_HIGH;
    packet.canId=0x123;packet.dlc=8;packet.payloadLength=8;
    std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> bytes{};std::size_t n=0;
    TEST_ASSERT_TRUE(Usb::encode(packet,bytes.data(),bytes.size(),n));
    for(unsigned prefix=0;prefix<=3;prefix+=3)
    {
        Usb::StreamParser parser;Usb::Packet out;unsigned emitted=0;
        for(unsigned i=0;i<prefix;++i)emitted+=parser.feed(0x55,out);
        for(std::size_t i=0;i<n;++i)emitted+=parser.feed(bytes[i],out);
        TEST_ASSERT_EQUAL_UINT32(1U,emitted);
        TEST_ASSERT_EQUAL_UINT32(prefix,parser.statistics().noiseBytes);
    }
}

void setUp() {}
void tearDown() {}
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testMcpAuditRegressions);
    RUN_TEST(testLegacyNoiseAccounting);
    return UNITY_END();
}
