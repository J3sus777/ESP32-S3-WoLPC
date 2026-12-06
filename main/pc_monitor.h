#pragma once
#include <stdint.h>

void pc_monitor_start(uint16_t endpoint_id);  // викликати після esp_matter::start()
void pc_monitor_note_wake();                  // викликати після відправки Magic Packet
bool pc_monitor_is_self_update();             // true, поки монітор сам міняє атрибут
bool pc_monitor_online();
