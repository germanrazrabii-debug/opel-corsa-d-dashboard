#pragma once
#include "../usb_v2/usb_v2_protocol.h"
#include <QDateTime>
#include <QHash>
#include <chrono>
#include <deque>
#include <mutex>
#include <vector>
#include <algorithm>
#include <memory>

// Thread-safe view of the manager's bounded physical credits. Serial callbacks
// may filter replies before posting, including HELLO+RESULT in one readyRead.
class UsbTxCredits {
public:
    struct Credit { quint64 hardware,boot,token;quint8 bus;quint32 can_id; };
    void insert(quint32 id,Credit value){std::lock_guard<std::mutex> lock(mutex_);credits_.insert(id,value);}
    void remove(quint32 id){std::lock_guard<std::mutex> lock(mutex_);credits_.remove(id);}
    bool matches(const usbv2::Hello& hello,const usbv2::TxResult& result)const{
        std::lock_guard<std::mutex> lock(mutex_);auto it=credits_.constFind(result.correlation);
        return it!=credits_.cend()&&it->hardware==hello.hardwareId&&it->boot==hello.bootEpoch
            &&it->token==hello.sessionToken&&it->bus==result.bus&&it->can_id==result.canId&&hello.role==result.role;
    }
private:
    mutable std::mutex mutex_;
    QHash<quint32,Credit> credits_;
};

// App-only RX metadata. Neither USB bytes nor shared protocol headers change.
class UsbRxMailbox {
public:
    static constexpr std::size_t CAPACITY=2048;
    static constexpr std::size_t DRAIN_LIMIT=128;
    enum class Kind { Hello, Frame, Closed, TxResult, WriteFailure, Health, Error };
    struct Record {
        Kind kind=Kind::Frame;
        usbv2::Hello hello;
        usbv2::CanRx frame;
        std::chrono::steady_clock::time_point received_at{};
        qint64 received_pc_ms=0;
        std::uint64_t capture_us=0;
        usbv2::TxResult tx_result;
        usbv2::Health health;
        usbv2::ErrorRecord error;
        quint32 correlation=0;
        quint8 bus=0;
        bool may_have_written=false;
        QString reason;
    };
    struct Stats { quint64 frames=0,dropped_frames=0,dropped_controls=0,wakeups=0;std::size_t size=0,high_water=0; };
    std::shared_ptr<UsbTxCredits> tx_credits;
    static bool sameHello(const usbv2::Hello& a,const usbv2::Hello& b) {
        if(a.role!=b.role || a.capabilities!=b.capabilities || a.bootEpoch!=b.bootEpoch
            || a.sessionToken!=b.sessionToken || a.hardwareId!=b.hardwareId
            || a.availableBusMask!=b.availableBusMask || a.busCount!=b.busCount)return false;
        for(std::size_t i=0;i<a.busCount;++i)
            if(a.buses[i].bus!=b.buses[i].bus || a.buses[i].bitrate!=b.buses[i].bitrate)return false;
        return true;
    }
    bool push(Record record) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(record.kind==Kind::TxResult&&tx_credits){
            if(!has_hello_||!tx_credits->matches(hello_,record.tx_result))return false;
            for(auto it=records_.rbegin();it!=records_.rend();++it){
                if(it->kind==Kind::Hello||it->kind==Kind::Closed)break;
                if(it->kind==Kind::TxResult&&it->tx_result.correlation==record.tx_result.correlation)return false;
            }
        }
        if(record.kind==Kind::Hello) {
            if(!has_hello_ || !sameHello(hello_,record.hello))clocks_.fill(0);
            hello_=record.hello;has_hello_=true;
        } else if(record.kind==Kind::Closed) {has_hello_=false;clocks_.fill(0);}
        else if(record.kind==Kind::Frame) {
            ++stats_.frames;
            // Reconstruct the ESP delta timeline BEFORE dropping any RX record.
            // This capture clock is independent of monotonic presentation age.
            if(record.frame.bus<clocks_.size()) {
                auto& clock=clocks_[record.frame.bus];
                if(!clock)clock=static_cast<std::uint64_t>(QDateTime::currentMSecsSinceEpoch())*1000ULL;
                else clock+=static_cast<std::uint64_t>(record.frame.deltaTimeMs)*1000ULL;
                record.capture_us=clock;
            }
        }
        if(record.kind==Kind::Health)for(auto it=records_.rbegin();it!=records_.rend();++it){
            if(it->kind==Kind::Hello||it->kind==Kind::Closed)break;
            if(it->kind==Kind::Health&&it->bus==record.bus){*it=record;return false;}
        }
        if(records_.size()==CAPACITY) {
            const auto oldest=std::find_if(records_.begin(),records_.end(),[](const auto& r){return r.kind==Kind::Frame;});
            if(oldest!=records_.end()){records_.erase(oldest);++stats_.dropped_frames;}
            else {
                // An exclusively control-filled queue fails closed. Never
                // silently discard a close/reset then authorize later frames.
                stats_.dropped_controls+=records_.size();records_.clear();
                Record closed;closed.kind=Kind::Closed;records_.push_back(closed);
                has_hello_=false;clocks_.fill(0);
                if(record.kind==Kind::Hello)record.kind=Kind::Closed;
            }
        }
        records_.push_back(record);stats_.high_water=std::max(stats_.high_water,records_.size());
        if(notification_pending_)return false;
        notification_pending_=true;++stats_.wakeups;return true;
    }
    std::vector<Record> take() {
        std::lock_guard<std::mutex> lock(mutex_);std::vector<Record> batch;
        const auto count=std::min(DRAIN_LIMIT,records_.size());batch.reserve(count);
        for(std::size_t i=0;i<count;++i){batch.push_back(records_.front());records_.pop_front();}
        return batch;
    }
    bool completeDrain() {
        std::lock_guard<std::mutex> lock(mutex_);
        if(records_.empty()){notification_pending_=false;return false;}
        ++stats_.wakeups;return true;
    }
    Stats stats() const {std::lock_guard<std::mutex> lock(mutex_);auto s=stats_;s.size=records_.size();return s;}
private:
    mutable std::mutex mutex_;
    std::deque<Record> records_;
    Stats stats_;
    bool notification_pending_=false,has_hello_=false;
    usbv2::Hello hello_;
    std::array<std::uint64_t,3> clocks_{};
};
