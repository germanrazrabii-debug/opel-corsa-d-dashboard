#include <cassert>
#include <iostream>
// Standalone HAL regression; compiled with test/swcan_fake SDK headers.
#include "can/twai_no_retry.cpp"
static unsigned recoveries=0,replays=0;
extern "C" void __real_twai_hal_recover_from_reset(twai_hal_context_t* ctx){
 ++recoveries;
 if(ctx->state_flags&TWAI_HAL_STATE_FLAG_TX_NEED_RETRY)++replays;
}
int main(){
 twai_hal_context_t ctx{};ctx.state_flags=TWAI_HAL_STATE_FLAG_TX_BUFF_OCCUPIED|TWAI_HAL_STATE_FLAG_TX_NEED_RETRY;
 ctx.tx_frame_save.single_shot=true;
 __wrap_twai_hal_recover_from_reset(&ctx);
 assert(recoveries==1&&replays==0&&Can::SwcanHal::interruptedTransmissions()==1);
 assert(ctx.state_flags==TWAI_HAL_STATE_FLAG_TX_BUFF_OCCUPIED);
 ctx.state_flags|=TWAI_HAL_STATE_FLAG_TX_NEED_RETRY;ctx.tx_frame_save.single_shot=false;
 __wrap_twai_hal_recover_from_reset(&ctx);
 assert(recoveries==2&&replays==1&&Can::SwcanHal::interruptedTransmissions()==1);
 ctx.state_flags=0;ctx.tx_frame_save.single_shot=true;
 __wrap_twai_hal_recover_from_reset(&ctx);
 assert(recoveries==3&&replays==1&&Can::SwcanHal::interruptedTransmissions()==1);
 std::cout<<"Real HAL wrapper: single-shot replay suppressed; normal recovery preserved PASS\n";
}
