// SPDX-License-Identifier: FSL-1.1-ALv2
#include <initializer_list>
#include "hw.h"
#include "nrf.h"
extern "C" {
#include "tusb.h"
void tusb_hal_nrf_power_event(uint32_t event);  // TinyUSB: 0 detected, 1 removed, 2 ready
}

// ---- Time and sleep ----

static volatile uint32_t rtcHigh;
static volatile bool work;

struct NoInterrupts {
  uint32_t was;
  NoInterrupts() : was(__get_PRIMASK()) { __disable_irq(); }
  ~NoInterrupts() { __set_PRIMASK(was); }
};

extern "C" void RTC0_IRQHandler() {
  if (NRF_RTC0->EVENTS_OVRFLW) { NRF_RTC0->EVENTS_OVRFLW = 0; rtcHigh = rtcHigh + 1; }
  NRF_RTC0->EVENTS_COMPARE[0] = 0;
  (void)NRF_RTC0->EVENTS_COMPARE[0];  // the clear must land before the interrupt returns
}

uint32_t ms() {
  uint32_t high, count;
  {
    NoInterrupts lock;
    high = rtcHigh;
    count = NRF_RTC0->COUNTER;
    if (NRF_RTC0->EVENTS_OVRFLW) { high++; count = NRF_RTC0->COUNTER; }
  }
  return (uint32_t)((((uint64_t)high << 24) + count) * 1000 >> 15);
}

void hwWake() { work = true; }

static void sleepTicks(uint32_t ticks) {
  NoInterrupts lock;
  NRF_RTC0->EVENTS_COMPARE[0] = 0;
  NRF_RTC0->CC[0] = (NRF_RTC0->COUNTER + ticks) & 0xFFFFFF;
  // Interrupts are held back, but a pending one still ends the wait: nothing can slip in between.
  if (!work) { __DSB(); __WFI(); }
  work = false;
}

void hwSleepUntil(uint32_t when) {
  int32_t left = (int32_t)(when - ms());
  if (left < 1) return;
  if (left > 60000) left = 60000;
  uint32_t ticks = (uint32_t)left * 32768u / 1000u;
  sleepTicks(ticks < 3 ? 3 : ticks);  // the RTC can miss a compare that is closer than 2 ticks
}

// ---- 32 MHz crystal: the radio and USB both need it ----

static volatile bool radioWantsCrystal;

static bool crystalOn() {
  uint32_t want = CLOCK_HFCLKSTAT_SRC_Msk | CLOCK_HFCLKSTAT_STATE_Msk;
  return (NRF_CLOCK->HFCLKSTAT & want) == want;
}

static bool crystalStart() {
  if (crystalOn()) return true;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
  uint32_t from = NRF_RTC0->COUNTER;
  while (!crystalOn()) {  // ~0.4 ms
    if (((NRF_RTC0->COUNTER - from) & 0xFFFFFF) > 330) return false;  // 10 ms: it doesn't work
  }
  return true;
}

static void crystalStop() {
  NoInterrupts lock;
  radioWantsCrystal = false;
  if (!NRF_USBD->ENABLE) NRF_CLOCK->TASKS_HFCLKSTOP = 1;
}

// ---- USB power ----
// TinyUSB switches its controller on and off with these events. Several can be pending at once (a
// loose plug, or a flash erase in between), so only "removed" is taken from the event; the rest
// comes from the level now. TinyUSB ignores what it has already done.

static void usbPower() {
  bool removed = NRF_POWER->EVENTS_USBREMOVED;
  NRF_POWER->EVENTS_USBDETECTED = NRF_POWER->EVENTS_USBPWRRDY = NRF_POWER->EVENTS_USBREMOVED = 0;
  uint32_t usb = NRF_POWER->USBREGSTATUS;
  bool plugged = usb & POWER_USBREGSTATUS_VBUSDETECT_Msk;
  if (removed || !plugged) tusb_hal_nrf_power_event(1);
  if (plugged) {
    tusb_hal_nrf_power_event(0);
    // TinyUSB accepts any running 32 MHz clock, but USB only works from the crystal.
    if (usb & POWER_USBREGSTATUS_OUTPUTRDY_Msk && crystalStart()) tusb_hal_nrf_power_event(2);
  }
  // "Removed" stops the crystal, also when the radio is using it.
  if (radioWantsCrystal && !crystalOn()) NRF_CLOCK->TASKS_HFCLKSTART = 1;
}

extern "C" void POWER_CLOCK_IRQHandler() {
  usbPower();
  hwWake();
}

// ---- Start-up ----

static bool inJig;
static uint32_t resetReason;
static char serial[19];

static void nvmcWait() { while (!NRF_NVMC->READY) {} }

static void uicrWrite(volatile uint32_t *reg, uint32_t value) {
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen;
  nvmcWait();
  *reg = value;
  nvmcWait();
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
  nvmcWait();
}

// The image sets these too (build.py). This is for a chip that got the program without them:
// VDD at its default 1.8 V barely opens the FETs, and an erased APPROTECT locks the debug port.
static void checkUicr() {
  bool reset = false;
  if ((NRF_UICR->REGOUT0 & UICR_REGOUT0_VOUT_Msk) == UICR_REGOUT0_VOUT_DEFAULT) {
    uicrWrite(&NRF_UICR->REGOUT0, ~UICR_REGOUT0_VOUT_Msk | UICR_REGOUT0_VOUT_3V0);
    reset = true;
  }
  if ((NRF_UICR->APPROTECT & UICR_APPROTECT_PALL_Msk) == UICR_APPROTECT_PALL_Msk) {
    uicrWrite(&NRF_UICR->APPROTECT, ~UICR_APPROTECT_PALL_Msk | UICR_APPROTECT_PALL_HwDisabled);
    reset = true;
  }
  if (reset) NVIC_SystemReset();
}

static void pinOutputLow(int pin) {
  NRF_P0->OUTCLR = 1u << pin;
  NRF_P0->PIN_CNF[pin] = GPIO_PIN_CNF_DIR_Output << GPIO_PIN_CNF_DIR_Pos |
                         GPIO_PIN_CNF_INPUT_Disconnect << GPIO_PIN_CNF_INPUT_Pos;
}

void hwInit() {
  for (int pin : {PIN_LED_R, PIN_LED_G, PIN_LED_B, PIN_MOTOR, PIN_BUZZER}) pinOutputLow(pin);
  // Erratum 246: without this, sleep sometimes costs ~350 uA more. Nordic's SystemInit leaves it out.
  *(volatile uint32_t *)0x4007AC84 = 2;
  checkUicr();
  resetReason = NRF_POWER->RESETREAS;
  NRF_POWER->RESETREAS = resetReason;  // write 1 to clear

  // The jig feeds 3.3 V into VDD and, through the buzzer's coil, into VBAT. Turning the buzzer on
  // there would short the programmer's 3.3 V. On a battery the chip runs in high voltage mode.
  inJig = NRF_POWER->MAINREGSTATUS == POWER_MAINREGSTATUS_MAINREGSTATUS_Normal;

  NRF_POWER->DCDCEN = 1;
  NRF_P0->PIN_CNF[PIN_MUTE] = GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos;

  // 32 kHz clock from the chip's RC: a few percent off is fine here.
  NRF_CLOCK->LFCLKSRC = CLOCK_LFCLKSRC_SRC_RC;
  NRF_CLOCK->EVENTS_LFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_LFCLKSTART = 1;
  while (!NRF_CLOCK->EVENTS_LFCLKSTARTED) {}
  NRF_RTC0->PRESCALER = 0;
  NRF_RTC0->INTENSET = RTC_INTENSET_OVRFLW_Msk | RTC_INTENSET_COMPARE0_Msk;
  NRF_RTC0->TASKS_START = 1;
  NVIC_SetPriority(RTC0_IRQn, 4);
  NVIC_EnableIRQ(RTC0_IRQn);

  if (!inJig && hwUsbPower()) {
    // Without a battery the charger only gives ~7 mA until the supply is above 2.9 V: sleep until then.
    // After that it needs a load within a millisecond, or it stops again: the light.
    for (int i = 0; i < 5000 && hwSupplyMv() < 3100; i++) sleepTicks(8);  // about 2 s at most
    uint16_t steps[3] = {0, 0, 0};
    ledForUsb(steps);
    ledSet(steps);
  }

  // Watchdog, 8 s. Longer than anything the main loop waits for, and long enough for a full erase
  // over the debug port (the watchdog keeps running while that happens).
  NRF_WDT->CONFIG = WDT_CONFIG_SLEEP_Run << WDT_CONFIG_SLEEP_Pos | WDT_CONFIG_HALT_Pause << WDT_CONFIG_HALT_Pos;
  NRF_WDT->CRV = 8 * 32768;
  NRF_WDT->RREN = 1;
  NRF_WDT->TASKS_START = 1;

  static const char digits[] = "0123456789abcdef";
  serial[0] = 'H';
  serial[1] = 'P';
  for (int i = 0; i < 16; i++) serial[2 + i] = digits[NRF_FICR->DEVICEID[i < 8] >> (28 - 4 * (i % 8)) & 15];

  NVIC_SetPriority(USBD_IRQn, 3);
  const tusb_rhport_init_t device = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
  tusb_init(0, &device);
  NRF_POWER->INTENSET = POWER_INTENSET_USBDETECTED_Msk | POWER_INTENSET_USBPWRRDY_Msk | POWER_INTENSET_USBREMOVED_Msk;
  usbPower();  // it may be plugged in already
  NVIC_SetPriority(POWER_CLOCK_IRQn, 5);
  NVIC_EnableIRQ(POWER_CLOCK_IRQn);
}

bool hwInJig() { return inJig; }
uint32_t hwResetReason() { return resetReason; }
const char *hwSerial() { return serial; }
extern "C" const char *usbSerial() { return serial; }
void hwFeedWatchdog() { NRF_WDT->RR[0] = WDT_RR_RR_Reload; }

extern "C" void USBD_IRQHandler() {
  tusb_int_handler(0, true);
  hwWake();
}

// PWM keeps running without the processor, so a crash must reset at once, not wait for the watchdog.
extern "C" void HardFault_Handler() { NVIC_SystemReset(); }

// ---- Power ----

bool hwUsbPower() { return NRF_POWER->USBREGSTATUS & POWER_USBREGSTATUS_VBUSDETECT_Msk; }
bool hwMutePin() { return NRF_P0->IN >> PIN_MUTE & 1; }

bool hwCharging() {
  // Only with USB power is the pin in use. On the battery it is disconnected, so it costs nothing.
  bool usb = hwUsbPower();
  uint32_t cnf = usb ? GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos | GPIO_PIN_CNF_PULL_Pullup << GPIO_PIN_CNF_PULL_Pos
                     : GPIO_PIN_CNF_INPUT_Disconnect << GPIO_PIN_CNF_INPUT_Pos;
  if (NRF_P0->PIN_CNF[PIN_CHARGING] != cnf) {
    NRF_P0->PIN_CNF[PIN_CHARGING] = cnf;
    NRF_P0->OUTCLR = 1u << PIN_CHARGING;
    for (volatile int i = 0; i < 200; i++) {}  // let the pull-up lift the line
  }
  return usb && !(NRF_P0->IN >> PIN_CHARGING & 1);
}

// ---- Battery ----
// The chip has no ADC. Its power-fail comparator says "VDDH is below X" for X = 2.7 to 4.2 V in
// 0.1 V steps (+-5 %), so the battery is read by stepping down until it stops saying so. It only
// works while the 32 MHz clock runs, and flash can't be written while it is on: off again at once.

uint16_t hwBatteryMv() {
  uint16_t mv = 0;
  for (int step = 15; step >= 0 && !mv; step--) {
    NRF_POWER->POFCON = 0;  // the comparator reports once per switch-on
    NRF_POWER->EVENTS_POFWARN = 0;
    NRF_POWER->POFCON = POWER_POFCON_POF_Enabled << POWER_POFCON_POF_Pos |
                        POWER_POFCON_THRESHOLD_V17 << POWER_POFCON_THRESHOLD_Pos |
                        (uint32_t)step << POWER_POFCON_THRESHOLDVDDH_Pos;
    (void)NRF_POWER->POFCON;
    for (volatile int i = 0; i < 640; i++) {}  // ~50-100 us; Nordic gives no settling time
    if (!NRF_POWER->EVENTS_POFWARN) mv = 2700 + 100 * step;
  }
  NRF_POWER->POFCON = 0;
  NRF_POWER->EVENTS_POFWARN = 0;
  return mv;
}

// The comparator can look at VDDH/5 against 1/64 steps of its 1.2 V reference: 94 mV of supply a step.

static void compStart(int step, int up) {
  NRF_COMP->TASKS_STOP = 1;
  NRF_COMP->ENABLE = COMP_ENABLE_ENABLE_Enabled;
  NRF_COMP->PSEL = COMP_PSEL_PSEL_VddhDiv5;
  NRF_COMP->REFSEL = COMP_REFSEL_REFSEL_Int1V2;
  NRF_COMP->MODE = COMP_MODE_MAIN_SE << COMP_MODE_MAIN_Pos | COMP_MODE_SP_Normal << COMP_MODE_SP_Pos;
  NRF_COMP->HYST = 0;
  NRF_COMP->TH = (uint32_t)up << COMP_TH_THUP_Pos | (uint32_t)step << COMP_TH_THDOWN_Pos;
  NRF_COMP->EVENTS_READY = 0;
  NRF_COMP->TASKS_START = 1;
  for (volatile int i = 0; i < 1000 && !NRF_COMP->EVENTS_READY; i++) {}
  for (volatile int i = 0; i < 100; i++) {}  // ~10 us for VDDH/5 to settle
  NRF_COMP->EVENTS_DOWN = NRF_COMP->EVENTS_UP = 0;
}

static bool compAbove() {
  NRF_COMP->TASKS_SAMPLE = 1;
  for (volatile int i = 0; i < 10; i++) {}
  return NRF_COMP->RESULT;
}

static void compStop() {
  NRF_COMP->TASKS_STOP = 1;
  NRF_COMP->ENABLE = 0;
}

uint16_t hwSupplyMv() {
  int low = 0;  // the highest step the supply is above
  for (int bit = 32; bit; bit >>= 1) {
    int step = low + bit;
    if (step > 62) continue;
    compStart(step, step + 1);
    if (compAbove()) low = step;
  }
  compStop();
  return (low + 1) * 6000 / 64;
}

#define GUARD_DOWN 34  // 3.28 V: well above the 2.9 V where the charger falls back to ~7 mA
#define GUARD_UP   37  // 3.56 V

static bool guarded;

void hwGuard(bool on) {
  guarded = false;
  // Another part may have stopped just now: the supply recovers in less than a millisecond.
  for (int i = 0; on && !guarded && i < 3; i++) {
    if (i) sleepTicks(33);
    guarded = hwSupplyMv() >= 3600;
  }
  if (guarded) compStart(GUARD_DOWN, GUARD_UP);
  else compStop();
}

bool hwSupplyDipped() {
  bool dipped = guarded && NRF_COMP->EVENTS_DOWN;
  NRF_COMP->EVENTS_DOWN = 0;
  return dipped;
}

// ---- Light, buzzer, motor ----
// The nRF52820 has no PWM block: a timer switches the pins through PPI and GPIOTE, without the
// processor. GPIOTE channels: 0-2 red, green, blue; 3 buzzer; 4 motor.
// PPI channels: 0-3 light, 4-9 buzzer or motor, whichever is on.

static void link(int ppi, volatile uint32_t *event, volatile uint32_t *task, volatile uint32_t *task2 = nullptr) {
  NRF_PPI->CH[ppi].EEP = (uint32_t)event;
  NRF_PPI->CH[ppi].TEP = (uint32_t)task;
  NRF_PPI->FORK[ppi].TEP = (uint32_t)task2;
  NRF_PPI->CHENSET = 1u << ppi;
}

static void pinToTimer(int channel, int pin) {
  NRF_GPIOTE->CONFIG[channel] = GPIOTE_CONFIG_MODE_Task << GPIOTE_CONFIG_MODE_Pos |
                                (uint32_t)pin << GPIOTE_CONFIG_PSEL_Pos |
                                GPIOTE_CONFIG_POLARITY_None << GPIOTE_CONFIG_POLARITY_Pos |
                                GPIOTE_CONFIG_OUTINIT_Low << GPIOTE_CONFIG_OUTINIT_Pos;
}

static void timerSetup(NRF_TIMER_Type *t, uint32_t prescaler, uint32_t shorts) {
  t->MODE = TIMER_MODE_MODE_Timer;
  t->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  t->PRESCALER = prescaler;
  t->SHORTS = shorts;
}

static void timerOff(NRF_TIMER_Type *t) {
  t->TASKS_STOP = 1;
  t->TASKS_SHUTDOWN = 1;  // erratum 78: a stopped timer still draws current
}

// The three colours take turns inside one 0.5 ms period: red, then green, then blue, then dark.
// So only one LED ever draws current. New values are written in the dark part.
static uint16_t ledNow[3];
static uint8_t ledMask;

static void ledWrite() {
  uint32_t t = 0;
  for (int i = 0; i < 3; i++) {
    t += ledNow[i] ? ledNow[i] : 1;
    NRF_TIMER3->CC[i] = t;
  }
}

extern "C" void TIMER3_IRQHandler() {
  NRF_TIMER3->EVENTS_COMPARE[3] = 0;
  NRF_TIMER3->INTENCLR = TIMER_INTENCLR_COMPARE3_Msk;
  ledWrite();
}

void ledSet(const uint16_t steps[3]) {
  static const uint8_t pins[3] = {PIN_LED_R, PIN_LED_G, PIN_LED_B};
  uint8_t mask = 0;
  if (!inJig) for (int i = 0; i < 3; i++) if (steps[i]) mask |= 1 << i;
  if (mask == ledMask) {
    if (!mask) return;
    NoInterrupts lock;
    memcpy(ledNow, steps, sizeof(ledNow));
    NRF_TIMER3->EVENTS_COMPARE[3] = 0;
    NRF_TIMER3->INTENSET = TIMER_INTENSET_COMPARE3_Msk;
    return;
  }
  // Other colours than before: start over.
  NRF_TIMER3->INTENCLR = TIMER_INTENCLR_COMPARE3_Msk;
  timerOff(NRF_TIMER3);
  for (int i = 0; i < 3; i++) NRF_GPIOTE->CONFIG[i] = 0;  // the pin goes back to its GPIO level: low
  ledMask = mask;
  if (!mask) return;
  memcpy(ledNow, steps, sizeof(ledNow));
  for (int i = 0; i < 3; i++) if (mask >> i & 1) pinToTimer(i, pins[i]);
  timerSetup(NRF_TIMER3, 0, TIMER_SHORTS_COMPARE5_CLEAR_Msk);  // 16 MHz
  ledWrite();
  NRF_TIMER3->CC[3] = LED_ON_MAX + 100;
  NRF_TIMER3->CC[5] = LED_TOP;
  link(0, &NRF_TIMER3->EVENTS_COMPARE[5], &NRF_GPIOTE->TASKS_SET[0]);
  link(1, &NRF_TIMER3->EVENTS_COMPARE[0], &NRF_GPIOTE->TASKS_CLR[0], &NRF_GPIOTE->TASKS_SET[1]);
  link(2, &NRF_TIMER3->EVENTS_COMPARE[1], &NRF_GPIOTE->TASKS_CLR[1], &NRF_GPIOTE->TASKS_SET[2]);
  link(3, &NRF_TIMER3->EVENTS_COMPARE[2], &NRF_GPIOTE->TASKS_CLR[2]);
  NVIC_SetPriority(TIMER3_IRQn, 1);
  NVIC_EnableIRQ(TIMER3_IRQn);
  NRF_TIMER3->TASKS_CLEAR = 1;
  NRF_TIMER3->TASKS_START = 1;
}

// One pin, on for `on` of every `period` ticks of 16 MHz. 0 = off.
//
// With the guard, the comparator also has a say. Both coils have a diode across them, so their current
// runs on while the pin is off, and the pin can go off and on many times inside one `on`:
//   supply below 3.28 V: pin off, and no new start (group 0) until it is back
//   supply above 3.56 V: starts allowed again, and pin on at once if this is inside `on` (group 1)
enum { PPI_START = 4, PPI_END, PPI_INSIDE, PPI_LOW, PPI_HIGH, PPI_RESUME };

static void pwm(NRF_TIMER_Type *t, int channel, int pin, uint32_t period, uint32_t on) {
  timerOff(t);
  for (int i = PPI_START; i <= PPI_RESUME; i++) NRF_PPI->CHENCLR = 1u << i;
  NRF_GPIOTE->CONFIG[channel] = 0;
  if (!on || inJig) return;
  pinToTimer(channel, pin);
  timerSetup(t, 0, TIMER_SHORTS_COMPARE1_CLEAR_Msk);
  t->CC[0] = on;
  t->CC[1] = period;
  volatile uint32_t *set = &NRF_GPIOTE->TASKS_SET[channel], *clear = &NRF_GPIOTE->TASKS_CLR[channel];
  link(PPI_START, &t->EVENTS_COMPARE[1], set);
  link(PPI_END, &t->EVENTS_COMPARE[0], clear, guarded ? &NRF_PPI->TASKS_CHG[1].DIS : nullptr);
  if (guarded) {
    NRF_PPI->CHG[0] = 1u << PPI_START;
    NRF_PPI->CHG[1] = 1u << PPI_RESUME;
    NRF_PPI->CH[PPI_RESUME].EEP = (uint32_t)&NRF_COMP->EVENTS_UP;  // only group 1 switches this one on
    NRF_PPI->CH[PPI_RESUME].TEP = (uint32_t)set;
    link(PPI_INSIDE, &t->EVENTS_COMPARE[1], &NRF_PPI->TASKS_CHG[1].EN);
    link(PPI_LOW, &NRF_COMP->EVENTS_DOWN, clear, &NRF_PPI->TASKS_CHG[0].DIS);
    link(PPI_HIGH, &NRF_COMP->EVENTS_UP, &NRF_PPI->TASKS_CHG[0].EN);
    if (!compAbove()) NRF_PPI->CHENCLR = 1u << PPI_START;  // it went low before PPI_LOW was there
  }
  t->TASKS_CLEAR = 1;
  t->TASKS_START = 1;
}

uint16_t hwLoadTest(int pin) {
  if (inJig) return 0;
  hwGuard(true);
  if (!guarded) return 0;
  timerOff(NRF_TIMER1);
  timerSetup(NRF_TIMER1, 4, 0);  // 1 MHz
  NRF_TIMER1->TASKS_CLEAR = 1;
  uint32_t us = 0;
  {
    NoInterrupts lock;
    NRF_TIMER1->TASKS_START = 1;
    NRF_P0->OUTSET = 1u << pin;
    // The second limit only matters if the timer stands still.
    for (int i = 0; i < 20000 && us < LOAD_NONE && !NRF_COMP->EVENTS_DOWN; i++) {
      NRF_TIMER1->TASKS_CAPTURE[2] = 1;
      us = NRF_TIMER1->CC[2];
    }
    NRF_P0->OUTCLR = 1u << pin;
  }
  timerOff(NRF_TIMER1);
  hwGuard(false);
  return us < 1 ? 1 : us > LOAD_NONE ? LOAD_NONE : us;
}

int hwOnShare(bool motor) {
  NRF_TIMER_Type *t = motor ? NRF_TIMER2 : NRF_TIMER1;
  int on = 0;
  for (int i = 0; i < SHARE_LOOKS; i++) {
    // The pin is on inside the timer's `on` part, unless the comparator has cut it off.
    bool above = !guarded || compAbove();
    t->TASKS_CAPTURE[2] = 1;
    on += above && t->CC[2] < t->CC[0];
  }
  return on;
}

void buzzerSet(uint16_t hz, uint16_t permille) {
  static uint32_t now = 0;
  uint32_t want = hz && permille ? (uint32_t)hz << 16 | permille : 0;
  if (want == now) return;
  now = want;
  uint32_t period = want ? 16000000u / hz : 0;
  pwm(NRF_TIMER1, 3, PIN_BUZZER, period, period * permille / 1000);
}

void motorSet(uint16_t permille) {
  static uint16_t now = 0;
  if (permille > 990) permille = 990;  // the pin must still switch, or the timer would never clear it
  if (permille == now) return;
  now = permille;
  pwm(NRF_TIMER2, 4, PIN_MOTOR, 800, 800u * permille / 1000);  // 20 kHz: above hearing
}

// ---- Radio: listens to Bluetooth advertising, never sends ----

static uint8_t radioBuf[AIR_PDU_MAX + 1] __attribute__((aligned(4)));
static Heard heard[8];
static volatile uint8_t heardIn, heardOut;
static volatile uint32_t packets;

extern "C" void RADIO_IRQHandler() {
  if (!NRF_RADIO->EVENTS_END) return;
  NRF_RADIO->EVENTS_END = 0;
  (void)NRF_RADIO->EVENTS_END;
  if (NRF_RADIO->CRCSTATUS == RADIO_CRCSTATUS_CRCSTATUS_CRCOk) {
    packets = packets + 1;
    const uint8_t *p = airFindPayload(radioBuf, AIR_PDU_MAX);
    uint8_t next = (heardIn + 1) % 8;
    if (p && next != heardOut) {
      memcpy(heard[heardIn].payload, p, AIR_PAYLOAD_LEN);
      heard[heardIn].rssi = -(int8_t)NRF_RADIO->RSSISAMPLE;
      heardIn = next;
      hwWake();
    }
  }
  NRF_RADIO->TASKS_START = 1;  // the next packet
}

bool radioStart(int channel) {
  static const uint8_t mhz[3] = {2, 26, 80};  // 2402, 2426, 2480 MHz
  radioWantsCrystal = true;
  if (!crystalStart()) { crystalStop(); return false; }
  NRF_RADIO->MODE = RADIO_MODE_MODE_Ble_1Mbit;
  NRF_RADIO->MODECNF0 = RADIO_MODECNF0_RU_Fast << RADIO_MODECNF0_RU_Pos | RADIO_MODECNF0_DTX_Center << RADIO_MODECNF0_DTX_Pos;
  NRF_RADIO->FREQUENCY = mhz[channel - 37];
  NRF_RADIO->DATAWHITEIV = channel | 0x40;
  NRF_RADIO->BASE0 = 0x89BED600;               // the advertising access address, 0x8E89BED6
  NRF_RADIO->PREFIX0 = 0x8E;
  NRF_RADIO->RXADDRESSES = 1;
  NRF_RADIO->PCNF0 = 8 << RADIO_PCNF0_LFLEN_Pos | 1 << RADIO_PCNF0_S0LEN_Pos;
  NRF_RADIO->PCNF1 = (AIR_PDU_MAX - 2) << RADIO_PCNF1_MAXLEN_Pos | 3 << RADIO_PCNF1_BALEN_Pos |
                     RADIO_PCNF1_WHITEEN_Enabled << RADIO_PCNF1_WHITEEN_Pos;
  NRF_RADIO->CRCCNF = RADIO_CRCCNF_LEN_Three << RADIO_CRCCNF_LEN_Pos | RADIO_CRCCNF_SKIPADDR_Skip << RADIO_CRCCNF_SKIPADDR_Pos;
  NRF_RADIO->CRCPOLY = 0x00065B;
  NRF_RADIO->CRCINIT = 0x555555;
  NRF_RADIO->PACKETPTR = (uint32_t)radioBuf;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_ADDRESS_RSSISTART_Msk | RADIO_SHORTS_DISABLED_RSSISTOP_Msk;
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->INTENSET = RADIO_INTENSET_END_Msk;
  NVIC_SetPriority(RADIO_IRQn, 2);
  NVIC_ClearPendingIRQ(RADIO_IRQn);
  NVIC_EnableIRQ(RADIO_IRQn);
  NRF_RADIO->TASKS_RXEN = 1;
  return true;
}

void radioStop() {
  NVIC_DisableIRQ(RADIO_IRQn);
  NRF_RADIO->INTENCLR = RADIO_INTENCLR_END_Msk;
  NRF_RADIO->SHORTS = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  NRF_RADIO->TASKS_DISABLE = 1;
  while (!NRF_RADIO->EVENTS_DISABLED) {}
  crystalStop();
}

bool radioNext(Heard &h) {
  if (heardOut == heardIn) return false;
  h = heard[heardOut];
  heardOut = (heardOut + 1) % 8;
  return true;
}

uint32_t radioPackets() { return packets; }

// ---- Settings store: the last two flash pages (kept free by hnp01.ld) ----

const uint32_t *storePage(int page) { return (const uint32_t *)(0x3E000 + page * 0x1000); }

void storeWrite(int page, const uint32_t *words, size_t count) {
  uint32_t *at = (uint32_t *)storePage(page);
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Een;
  nvmcWait();
  NRF_NVMC->ERASEPAGE = (uint32_t)at;  // stops the processor for ~85 ms
  nvmcWait();
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen;
  nvmcWait();
  for (size_t i = 0; i < count; i++) {
    ((volatile uint32_t *)at)[i] = words[i];
    nvmcWait();
  }
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
  nvmcWait();
}
