#pragma once
#include <stdint.h>
#include <stddef.h>

namespace ota {
constexpr size_t maxPacket = 244;
void startBootCheck();
void printStatus();
void service(bool healthy, bool ownerConnected);
bool busy();
bool ownedBy(uint32_t session);
int progress();
void status(uint8_t out[9]);
bool write(uint32_t session, const uint8_t* packet, size_t length);
}
