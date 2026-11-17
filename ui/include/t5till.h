// Market-stall till screens.
#pragma once
#include "t5/nwc.h"
#include "t5/till.h"

namespace t5 {

void till_open(Till& till, NwcClient& nwc);
void till_unlocked(Till& till, NwcClient& nwc);  // load data, connect the wallet
void till_locked(Till& till, NwcClient& nwc);    // forget secrets

}  // namespace t5
