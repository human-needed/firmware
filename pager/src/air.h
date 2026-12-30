// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// The computer's Bluetooth broadcast ("hn-air/1", docs/pager-protocol.md): finding our 16 bytes in
// an advertising packet and opening them. No hardware here, so test/pager_test.cpp runs it on a PC.
#include <stddef.h>
#include <stdint.h>

#define AIR_VERSION       1
#define AIR_PAYLOAD_LEN   16
#define AIR_PDU_MAX       39      // 2-byte header + 6-byte address + 31 bytes of advertising data
#define AIR_COMPANY_ID    0xFFFF  // manufacturer data used on Windows (test id, not for sale: see docs)

struct AirFrame {
  bool needs;         // an agent needs the user right now
  bool done;          // a task finished in the last seconds
  uint32_t counter;   // goes up with every change; an older one is a replay
  uint8_t needsSeq;   // changes with every new "needs you"
  uint8_t doneSeq;    // changes with every "done"
};

// Looks for a 16-byte payload in a received advertising packet (header, length, address, data).
// Returns it, or nullptr. Checks sizes only: airOpen() tells whether it is ours.
const uint8_t *airFindPayload(const uint8_t *pdu, size_t len);

// Opens a payload with a computer's key. False: not from that computer (or damaged).
bool airOpen(const uint8_t key[16], const uint8_t payload[AIR_PAYLOAD_LEN], AirFrame &out);

extern const uint8_t AES_SBOX[256];
void aes128Expand(const uint8_t key[16], uint8_t roundKeys[176]);
void aes128Decrypt(const uint8_t roundKeys[176], const uint8_t in[16], uint8_t out[16]);
