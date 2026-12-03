#pragma once
// Deterministic host HAL, excluded from every ESP32 image.
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>
#include <functional>
using gpio_num_t=int; using esp_err_t=int;
constexpr int ESP_OK=0, pdTRUE=1, pdPASS=1;
constexpr int GPIO_MODE_OUTPUT=1, GPIO_MODE_INPUT=0, GPIO_FLOATING=0;
constexpr int SIG_GPIO_OUT_IDX=256, TWAI_RX_IDX=1, TWAI_TX_IDX=2;
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) (void)(x)
#define portEXIT_CRITICAL(x) (void)(x)
inline unsigned fakeTime=0;
inline unsigned mockHalInterruptions=0;
inline int txRoute=-1, txPin=-1, rxPin=-1, gpioLevels[40]{};
inline bool txInverted=false, rxInverted=true;
inline std::function<void()> tickHook;
inline unsigned long millis(){return fakeTime;}
inline void vTaskDelay(unsigned n){fakeTime+=n;if(tickHook)tickHook();}
inline void vTaskDelete(void*){}
inline void gpio_set_level(int p,int v){gpioLevels[p]=v;}
inline void esp_rom_gpio_pad_select_gpio(int){}
inline void esp_rom_gpio_connect_out_signal(int p,int s,bool i,bool){txPin=p;txRoute=s;txInverted=i;}
inline void esp_rom_gpio_connect_in_signal(int p,int,bool i){rxPin=p;rxInverted=i;}
inline void gpio_set_direction(int,int){}
inline void gpio_set_pull_mode(int,int){}
inline void gpio_reset_pin(int){}
inline long long esp_timer_get_time(){return static_cast<long long>(fakeTime)*1000;}
struct FakeQueue {unsigned capacity,size;std::deque<std::vector<unsigned char>> items;};
using QueueHandle_t=FakeQueue*;
inline QueueHandle_t xQueueCreate(unsigned n,unsigned s){return new FakeQueue{n,s,{}};}
inline void vQueueDelete(QueueHandle_t q){delete q;}
inline int xQueueSend(QueueHandle_t q,const void* p,unsigned){
 if(q->items.size()>=q->capacity)return 0;
 const auto* b=static_cast<const unsigned char*>(p);q->items.emplace_back(b,b+q->size);return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t q,void* p,unsigned){
 if(q->items.empty())return 0;
 std::memcpy(p,q->items.front().data(),q->size);q->items.pop_front();return pdTRUE;
}
inline int xTaskCreatePinnedToCore(void(*)(void*),const char*,unsigned,void*,unsigned,void*,int){return pdPASS;}
enum {TWAI_MODE_NORMAL=0,TWAI_STATE_STOPPED=0,TWAI_STATE_RUNNING=1,TWAI_STATE_BUS_OFF=2};
constexpr unsigned TWAI_ALERT_TX_SUCCESS=1,TWAI_ALERT_TX_FAILED=2,TWAI_ALERT_BUS_ERROR=4,
 TWAI_ALERT_RX_QUEUE_FULL=8,TWAI_ALERT_RX_FIFO_OVERRUN=16,TWAI_ALERT_ERR_PASS=32,
 TWAI_ALERT_BUS_OFF=64,TWAI_ALERT_ARB_LOST=128;
struct twai_message_t {unsigned identifier=0,extd=0,rtr=0,ss=0,dlc_non_comp=0;std::uint8_t data_length_code=0,data[8]{};};
struct twai_status_info_t {int state=0;unsigned tx_error_counter=0,rx_error_counter=0,bus_error_count=0,rx_missed_count=0,rx_overrun_count=0;};
struct twai_general_config_t {int tx,rx,mode;unsigned tx_queue_len=0,rx_queue_len=0,alerts_enabled=0;};
inline twai_general_config_t TWAI_GENERAL_CONFIG_DEFAULT(int t,int r,int m){return {t,r,m};}
struct twai_timing_config_t {unsigned brp,tseg1,tseg2,sjw;bool triple;};
struct twai_filter_config_t {};
inline twai_filter_config_t TWAI_FILTER_CONFIG_ACCEPT_ALL(){return {};}
inline twai_general_config_t mockConfig{};
inline twai_status_info_t mockStatus{};
inline twai_message_t mockLastTx{};
inline bool mockInstalled=false,mockUninstallFail=false;
inline unsigned mockAlerts=0,mockAutoAlert=TWAI_ALERT_TX_SUCCESS,mockTxCalls=0,mockInstalls=0;
inline std::deque<twai_message_t> mockRx;
inline int twai_driver_install(const twai_general_config_t* g,const twai_timing_config_t*,const twai_filter_config_t*){
 if(mockInstalled)return -1;
 mockInstalled=true;++mockInstalls;mockConfig=*g;mockStatus={};mockAlerts=0;return ESP_OK;
}
inline int twai_start(){mockStatus.state=TWAI_STATE_RUNNING;return ESP_OK;}
inline int twai_stop(){mockStatus.state=TWAI_STATE_STOPPED;return ESP_OK;}
inline int twai_driver_uninstall(){if(mockUninstallFail)return -1;mockInstalled=false;mockRx.clear();return ESP_OK;}
inline int twai_get_status_info(twai_status_info_t* s){if(!mockInstalled)return -1;*s=mockStatus;return ESP_OK;}
inline int twai_read_alerts(std::uint32_t* a,unsigned){*a=mockAlerts;mockAlerts=0;return ESP_OK;}
inline int twai_receive(twai_message_t* m,unsigned){if(mockRx.empty())return -1;*m=mockRx.front();mockRx.pop_front();return ESP_OK;}
inline int twai_transmit(const twai_message_t* m,unsigned){++mockTxCalls;mockLastTx=*m;mockAlerts|=mockAutoAlert;return ESP_OK;}
