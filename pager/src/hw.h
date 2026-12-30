// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// Everything that touches the nRF52820 and the HNP-01 board, except USB (usb.c).
#include "alerts.h"

// Pins (hardware/pager-v1/pcb, rev K). All outputs drive a FET gate: high = on.
#define PIN_LED_R 29
#define PIN_LED_G 30
#define PIN_LED_B 28
#define PIN_MOTOR 5
#define PIN_BUZZER 7
#define PIN_MUTE 14     // SW1's middle contact: VDD at one end, GND at the other
#define PIN_CHARGING 1  // TP4054 CHRG: low while charging, otherwise open
// Level that means "muted". On the layout the GND contact is the one nearer the USB-C socket, and
// "towards USB-C" is mute. To confirm on the first board: STATUS shows the raw level as mute_pin.
#define MUTE_LEVEL 0

void hwInit();
bool hwInJig();             // powered through VDD: outputs must stay off (see hwInit)
uint32_t hwResetReason();   // POWER.RESETREAS, 0 = power-on
uint32_t ms();
void hwSleepUntil(uint32_t when);  // returns early on any interrupt that brings work
void hwWake();                     // from an interrupt: there is work
void hwFeedWatchdog();
const char *hwSerial();

bool hwUsbPower();
bool hwCharging();
bool hwMutePin();
uint16_t hwBatteryMv();     // rounded down to 0.1 V, 2700-4200; 0 = no answer. Needs the radio on

// The supply (VDDH) in mV, in steps of 94.
uint16_t hwSupplyMv();
// While on, hardware switches the motor or buzzer off as soon as the supply is below 3.28 V, and on
// again above 3.56 V. Change it only while both are off. Stays off if the supply is low to begin with.
void hwGuard(bool on);
bool hwSupplyDipped();      // the guard had to act since the last call
// Switches one part fully on until the supply gives way: after how many us? LOAD_NONE = it never did
// within 1 ms, so without a battery the part draws no current. Both must be off.
#define LOAD_NONE 1000
uint16_t hwLoadTest(int pin);
// While the motor or buzzer runs: looks 400 times in ~0.4 ms, returns how often it was really switched on.
#define SHARE_LOOKS 400
int hwOnShare(bool motor);

// Survives a restart, and usually a short power dip too. If the supply gave way during an alert, the
// next start is quieter, or it would restart for ever. Every sound or vibration that ends well adds a bit.
struct Kept { uint32_t magic; uint16_t loud, limit; };  // loud: one is on now; limit: 1/1000 of the wanted level
#define KEPT ((volatile Kept *)0x20007FF0)
#define KEPT_MAGIC 0x504B4550u

void ledSet(const uint16_t steps[3]);
void buzzerSet(uint16_t hz, uint16_t permille);
void motorSet(uint16_t permille);

struct Heard { uint8_t payload[AIR_PAYLOAD_LEN]; int8_t rssi; };
bool radioStart(int channel);  // 37, 38 or 39. false = the 32 MHz crystal doesn't start
void radioStop();
bool radioNext(Heard &h);      // candidates heard since the last call
uint32_t radioPackets();

const uint32_t *storePage(int page);           // page 0 or 1
void storeWrite(int page, const uint32_t *words, size_t count);
