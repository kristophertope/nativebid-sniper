#pragma once

#include "platform.h"

namespace sniper {

void wireless_begin(Platform& platform, const char* password);
void wireless_hold(bool bid_close);
bool wireless_updated();

}
