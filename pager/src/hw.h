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

// The supply (VDDH) in mV, in steps of 94. Quick, for the limits on USB power.
uint16_t hwSupplyMv();
void hwSupplyWatch(bool on);
bool hwSupplyDipped();      // below ~3.3 V now, or at any moment since the last call

// Survives a restart, and usually a short power dip too. If the supply gave way during an alert, the
// next start knows how loud that was and stays below it, or it would restart for ever.
struct Kept { uint32_t magic; uint16_t buzzer, motor; };  // 1/1000 on-time now, 0 = off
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
