# Hardware: the OpenPelletBridge board

[← README](../README.md)

How the controller board works, how to connect it to the stove and how it is powered. The design files, the bill of materials, the PCB and the ordering notes are in [hardware/README.md](../hardware/README.md); the full schematic is [hardware/openpelletbridge/openpelletbridge.pdf](../hardware/openpelletbridge/openpelletbridge.pdf). Open checks before and after ordering: [hardware/TODO.md](../hardware/TODO.md).

<img src="../hardware/img/pcb-3d.png" width="520">

40 × 57 mm, 2 layers, all parts on the top. From top to bottom: the ESP32-S3 module with its antenna at the top edge, the BOOT and RESET buttons, the status LEDs SYS and STOVE, the buzzer, the two optocouplers of the stove link with their TX / RX LEDs, the 5 V step-down, and at the bottom edge the stove connector and USB-C side by side.

## Overview

```
                 ┌──────────────────────── controller side (GND) ──────────────────────────┐
 USB-C ── F1 ──────────────────────────────┐                                                │
 (5 V, data)                              VIN2                                              │
                                       ┌─────────┐   +5V    ┌────────┐  +3V3  ┌──────────┐ │
                                       │ TPS2116 ├──────────┤ AP2112 ├────────┤ ESP32-S3 │ │
 stove 20 V ── F2 ─ D8 ─ JP1 ─ AP63205 ─┤VIN1  ST ├─ IO4    └────────┘        │  -MINI-1 │ │
 (12 – 24 V)                  5 V       └─────────┘                           └─┬──┬──┬──┘ │
                                                          LED1 / LED2 ── IO8 ───┘  │  │    │
                                                          buzzer ─────── IO21 ─────┘  │    │
                                                          U5 / U6 ────── IO17 / IO18 ─┘    │
 stove DATA ──────────────── optocouplers U5 (TX) / U6 (RX) ── isolation strip ────────────┘
 stove 5 V ── U6 LED     └──────────── stove side (GND_S) ──────────┘   JP2: GND_S ─ GND
```

The stove side (GND_S) and the controller side (GND) are separated by a copper-free strip under the optocouplers. Only the solder jumpers JP1 and JP2 cross it.

## Connecting the stove

The stove connector J2 has four pins, from left to right as printed on the board:

| Pin | Silkscreen | Net | What |
|---|---|---|---|
| 1 | GND | GND_S | Ground of the stove's serial port |
| 2 | 5V | +5V_S | The stove's 5 V: only feeds the LED of the RX optocoupler U6 (~2.5 mA while DATA is low) |
| 3 | 20V | +20V_S | The stove's 20 V: powers the board, only with JP1 + JP2 closed (see *Power*) |
| 4 | DATA | DATA_S | The Micronova serial line: one wire, 1200 baud, 8N2, idle high (5 V), TX and RX on the same wire |

Header: Cixi Kefa KF2EDGR-3.5-4P (3.5 mm pitch). Cable plug: **KF2EDGKD-3.5-4P** (LCSC C441073), spring terminals for wires up to 1.5 mm²: push the stripped wires in, no crimping.

**Measure the stove first.** The pin order of the stove's serial port is not standard between stoves (and nobody has written it down for this stove yet: [hardware/TODO.md](../hardware/TODO.md)). With the stove powered and a multimeter against a pin you know is ground:

- **20V** is the only pin at ~20 V (12 – 24 V on other stoves).
- **5V** and **DATA** both read ~5 V at rest. DATA is held high by a pull-up resistor in the stove and drops while the stove or the remote control talks (the meter flickers; a scope shows the 1200 baud frames). The 5 V supply stays at 5 V under a 1 kΩ load; DATA through its pull-up drops a lot (measure the current into 1 kΩ: it also tells the strength of the pull-up, which U5 has to pull down).

Wire the plug to match pins 1 – 4 above, and check it before you plug it in. D8 only protects the board's power input against a reversed 20 V (no current, nothing switches on); the other pins are not protected against a wrong order: with ground and 20 V swapped, for example, the ESD diode D4 between DATA and GND_S would conduct.

**What the board shows once connected** (both LEDs are on the controller side of the isolation, driven by the serial lines themselves, no GPIO):

| TX (red) | RX (green) | Meaning |
|---|---|---|
| flashes | flashes with it | We send, our own bytes come back (echo): the bus is connected |
| – | flashes | The stove or the remote control talks |
| flashes | dark | We send, nothing comes back: the bus is not connected (cable, 5V pin, U6) |

The firmware tells "bus not connected" (no echo of its own bytes) from "stove does not answer" (echo, but no answer) the same way; LED2 shows magenta blinking for both, `/api/state` and the log say which.

## Power

The board runs from **USB-C** (5 V), from **the stove** (20 V through the step-down, only with JP1 + JP2 closed), or from both. With both present it runs from the stove and USB only carries data.

```
 stove 20V ── F2 0.35 A ── D8 B5819W ──┬── JP1 ── VIN_BUCK ── U2 AP63205 ── L1 6.8 µH ── +5V_BUCK ──┐
 (J2 pin 3)   (PTC, 30 V)  (reverse     D3 SMF24CA (TVS 24 V)          step-down 3.8 – 32 V → 5 V   │
                            polarity)   │                                                            │
 stove GND ─────────────────────────────┴── JP2 ── GND                                               │
                                                                                                     │
                                       R14 33k / R15 10k: switch to USB below ~4.3 V ── PR1   VIN1 ◄─┘
 USB-C VBUS ── F1 0.5 A ── VBUS_F ──────────────────────────────────────────────────────────► VIN2
                                                                U8 TPS2116 (priority) ── VOUT ── +5V
                                                                                    ST ── IO4 (R16 pull-up)
 +5V ── U3 AP2112K-3.3 (600 mA) ── +3V3 ── ESP32-S3, LEDs' level shifter, buzzer, optocoupler LEDs
```

### Isolated (JP1 and JP2 open, as delivered)

- The board runs from USB only. The step-down has no input; the stove's 20 V goes nowhere.
- The stove side is **galvanically isolated** from the controller and from whatever is on the USB cable: the only links are the two optocouplers, and the stove's 5 V only lights the LED of U6.
- Use this while the board hangs on a PC, and whenever you are not sure the stove's low voltage is safely separated from mains.

### Powered by the stove (JP1 and JP2 closed)

- Close both solder jumpers (silkscreen **STOVE PWR**, + = JP1, − = JP2): a blob of solder across each pair of pads.
- The stove's 20 V goes through F2 (PTC, 350 mA hold: a short on this board trips it instead of loading the stove's supply), D8 (reverse polarity), the TVS D3 (clamps above 24 V) to the AP63205 step-down (5 V). Input range **12 – 24 V**; the step-down needs ~7 V for 5 V out.
- Worst case (WiFi transmitting, both LEDs full white, buzzer on) the board takes ~2.9 W: 0.24 A at 12 V, ~0.15 A at 20 V.
- **No isolation any more:** GND_S is tied to GND, and with USB plugged in also to the PC's ground. Only close the jumpers once you know how much the stove's 20 V can give and that it is safely isolated from mains ([hardware/TODO.md](../hardware/TODO.md)).

### USB and the stove together: the power mux

U8 (TPS2116) picks the source, in priority mode:

- **Stove first:** while the step-down's 5 V is above ~4.3 V (R14 33k / R15 10k on PR1, the TPS2116's 1.0 V reference ± 8 %: 4.0 – 4.6 V), the board runs from the stove, even with USB plugged in. USB then only carries data (flashing, the serial console).
- **USB as fallback:** when the stove's 5 V drops (stove switched off at the mains, jumpers open), U8 switches to USB, break-before-make in ~8 µs; the 22 µF on +5V keeps the dip small (~0.2 V at 0.5 A), so the ESP32 does not reset.
- No current flows back into either source.
- ST (pin 8) is high while the stove powers the board: R16 pulls it up to 3.3 V, IO4 reads it. The firmware shows it as `power` in `GET /api/state` (`source`: `stove` or `usb`, `since`, `switchovers`), logs every switch-over (debounced 100 ms) and puts it in the event log.

USB itself: 5.1 kΩ on CC1 / CC2 (a USB-C sink asking for 5 V), USBLC6-2SC6 ESD protection on D+ / D-, F1 (PTC, 500 mA hold). D+ / D- go straight to the ESP32-S3's own USB (IO20 / IO19): flashing and the serial console need no USB-serial chip.

## The serial interface

Two optocouplers (LTV-357T, CTR ≥ 100 %) shift between the ESP32's 3.3 V and the stove's 5 V and keep the two sides isolated:

```
 TX:  +3V3 ── R5 220 ── LED of U5 ── STOVE_TX (IO17)        U5 transistor:  DATA_S ── GND_S
      +3V3 ── R12 10k ── STOVE_TX                          (keeps TX high while the ESP boots)

 RX:  +5V_S ── LED of U6 ── R6 1.5k ── DATA_S               U6 transistor:  STOVE_RX (IO18) ── GND
      +3V3 ── R7 10k ── STOVE_RX                           (pull-up on the ESP side)

 DATA_S ── D4 PESD5V0S1BB ── GND_S                          (ESD on the stove's data line)
```

- **Sending:** the UART pulls STOVE_TX low → the LED of U5 lights → its transistor pulls the stove's DATA line low. A high bit leaves DATA to the stove's pull-up.
- **Receiving:** whenever DATA is low (the stove, the remote control, or our own TX), the LED of U6 lights from the stove's 5 V → its transistor pulls STOVE_RX low. So RX follows DATA, with the same polarity: no inversion in the firmware (`BOARD_STOVE_UART_INVERT false`).
- **Echo:** everything we send comes back on RX. The firmware strips its own bytes and uses them as a self-test: no echo = bus not connected.
- **During boot:** IO17 floats; R12 keeps STOVE_TX high, so U5 stays dark and nothing reaches the stove before the UART runs.
- **Speed:** at 1200 baud a bit lasts 833 µs; the optocouplers switch in a few µs.

Currents (optocoupler LED ~1.2 V, D5 / D6 ~2 V):

| Path | Current |
|---|---|
| IO17 low: U5 LED (R5) + D5 (R10) + R12 | 9.5 + 0.9 + 0.3 = **10.7 mA**, sunk by IO17 |
| DATA low: U6 LED from the stove's 5 V (R6) | **2.5 mA**: the extra load on the stove's bus |
| U5 transistor while we send | sinks the stove's pull-up + 2.5 mA; ≥ 9.5 mA at CTR ≥ 100 %, so the stove's pull-up may be down to ~750 Ω |
| U6 transistor | R7 0.33 mA + D6 0.8 mA = 1.1 mA of the ≥ 2.5 mA it can sink |

The firmware side, from [src/board.h](../src/board.h):

```cpp
// Stove UART (UART2), through optocouplers U5 (TX) / U6 (RX)
#define BOARD_STOVE_RX_PIN      18
#define BOARD_STOVE_TX_PIN      17
// Signal polarity through the optocouplers: TX low -> DATA low, DATA low -> RX low by design.
#define BOARD_STOVE_UART_INVERT false
```

```cpp
// lib/stove/Stove.cpp: 1200 baud, 8 data bits, no parity, 2 stop bits
#define SERIAL_MODE SERIAL_8N2
```

## The rest of the board

### ESP32-S3-MINI-1-N8

8 MB flash, no PSRAM, WiFi and Bluetooth LE, native USB. 3.3 V from the AP2112K (600 mA) with 22 µF on its input, 10 µF on its output, and 100 nF + 10 µF right at the module's supply pin for the WiFi current peaks. Keep the antenna area free of metal (the case is plastic there).

### Buttons

```
 RESET:  +3V3 ── R3 10k ── EN ── C9 1 µF ── GND        SW1: EN ── GND
 BOOT:   +3V3 ── R4 10k ── IO0                          SW2: IO0 ── GND
```

- **RESET** restarts the ESP32 (hardware reset). The web app's RESET on the board picture does a software restart instead, after a confirmation.
- **BOOT** held while RESET is released = download mode (only needed for the very first flash of an empty module; later flashes go over USB or the network). Otherwise it is the user button: 1× click / silence an alarm / clear the red error, 2× LEDs on / off, 3× buzzer on / off, 4× Bluetooth for a firmware update, 5× hardware test, hold 3 s for the full reset countdown, 8 s full reset ([src/boardButton.h](../src/boardButton.h)). The web app has the same button on its picture of the board ([`/api/button`](api.md#apibutton)).

### Status LEDs

```
 IO8 ── U7 SN74LV1T34 (3.3 V → 5 V) ── R9 33 ── LED1 DIN   LED1 DOUT ── LED2 DIN
 IO8 ── R8 10k ── GND                     (LEDs stay dark while the ESP boots)
 LED1, LED2: WS2812B-2020 on +5V, 100 nF each
```

Two RGB LEDs in a chain on one GPIO: LED1 (SYS) the controller, LED2 (STOVE) the stove. The WS2812 needs a 5 V data level, hence the level shifter, which still works when +5V sags to ~4.6 V on USB. What each colour means: [`/api/leds`](api.md#apileds) (and the tooltip on the LEDs in the web app).

### Buzzer

```
 +3V3 ──┬── BZ1 MLT-5020 ──┬── Q1 AO3400A drain        Q1 gate ── IO21, R13 10k ── GND
        └── D7 1N4148W ────┘     (flyback)              Q1 source ── GND
 +3V3 ── C13 10 µF ── GND (buffer for the current pulses)
```

A magnetic transducer (5 × 5 mm), loudest near its resonance at ~4 kHz: it needs a PWM signal, not DC. The firmware drives it from the LEDC peripheral; R13 keeps it silent while the ESP boots. ~110 mA while it sounds. Its operating range is −30 – 70 °C: mind where the board sits inside the stove.

### Test pads

Nine 1.5 mm pads on the bottom, for measuring at bring-up without probing the parts: **3V3, 5V, GND, TX, RX** under the module (controller side) and **20V, 5V_S, DATA, GND_S** on the stove side.

### GPIO

| GPIO | Use |
|---|---|
| IO17 / IO18 | STOVE_TX / STOVE_RX (UART2) |
| IO8 | WS2812B data (through U7) |
| IO0 | BOOT / user button |
| IO21 | Buzzer (PWM, through Q1) |
| IO4 | Power source (TPS2116 ST): high = stove, low = USB |
| IO19 / IO20 | USB D- / D+ |
| EN | RESET button |

Free for later: IO1, IO2, IO5 – IO7, IO9 – IO16, IO33 – IO42, IO47, IO48. Not to use: IO3, IO45, IO46 (strapping), IO43 / IO44 (ROM boot log).

## First use

1. **Flash over USB:** `pio run -e opb-s3 -t upload` (an empty module: hold BOOT, press and release RESET, then release BOOT). Later updates go over WiFi or Bluetooth ([development.md](development.md)).
2. **WiFi:** the board opens the access point *Pellet heater controller* (LED1 purple double flash); join it and enter your network.
3. **Hardware test:** press BOOT 5 times (or *Status LEDs* → *Hardware test* in the web app): both LEDs run through all colours, every press plays the next sound. Hold BOOT 1 – 3 s to stop.
4. **Measure the stove's serial port** and wire the plug (see *Connecting the stove*). Connect with JP1 / JP2 open first: the TX / RX LEDs and LED2 tell whether the link works.
5. **Stove power** (optional): only after checking the stove's supply, close JP1 + JP2; `GET /api/state` → `power.source` turns `stove`.
