# Photolux Mark II

**Closed-Loop Local WiZ Lighting Console & Embedded Web Controller on Adafruit ESP32 Feather V2**

Photolux Mark II is a dedicated physical lighting controller and self-hosted web appliance engineered for instantaneous, cloud-free local control of WiZ smart bulbs over a 2.4 GHz Wi-Fi network. Built around the **Adafruit ESP32 Feather V2** (`ESP32-PICO-MINI-02`), it pairs 9 high-travel mechanical step switches and a 7-pixel RGB NeoPixel Jewel with an embedded web studio for custom color calibration, device discovery, and multi-slot preset management.

---

## Key Features

- **Zero-Cloud Local UDP Control:** Communicates directly with WiZ bulbs on the local 2.4 GHz subnet (UDP port `38899`), eliminating mobile app latency and external cloud dependencies.
- **Hybrid Broadcast + Unicast Discovery:** Combines `.255` UDP registration probes with a targeted unicast sweep across hosts `1–254`, resolving dynamic DHCP IP changes automatically via hardware MAC address matching.
- **16-Slot Programmable Preset Matrix:** Four top scene buttons (`BTN 1`–`BTN 4`), each storing 4 independent color/white/dimming presets (`16` total) cycled via consecutive presses.
- **Tactile Dimming & Dedicated Power Keys:** Dedicated `DIM+` / `DIM−` rocker switches (`±15%` steps, clamped `10%–100%`) plus dedicated `ON`, `SLEEP` (Night Light), and `OFF` keys.
- **Peripheral Optical Telemetry:** A central 7-pixel RGB NeoPixel Jewel and 4 integrated red switch LEDs communicate boot status, captive portal provisioning, LAN radar sweeps, and active dimming levels without requiring a screen.
- **Embedded Web Dashboard & Themes:** Self-hosted web UI featuring 4 workflow tabs, custom mDNS hostname assignment (`photolux-xx.local`), live bulb identification, JSON profile backup/restore, and 7 visual themes (**Lux**, **80s**, **LCARS**, **C:\>**, **3.1**, **Mac**, and **Black**).
- **Partitioned NVS Persistence:** Isolates Wi-Fi credentials, device catalogs, active paired bulbs, and button presets into dedicated ESP32 Non-Volatile Storage (NVS) namespaces (`wifi-creds`, `device-cfg`, `wiz-devices`, `wiz-active`, `wiz-ctrl`).

---

## Hardware Architecture & Pinout

Photolux Mark II uses a custom **95.0 mm × 83.0 mm** 2-layer FR-4 carrier PCB (`1.6 mm`, `1 oz` copper, ENIG finish) designed for the **Adafruit ESP32 Feather V2**.

| Component | Feather Pin / GPIO | Electrical Logic | Functional Role |
| :--- | :--- | :--- | :--- |
| **NeoPixel Jewel (7-LED)** | `A1` / `GPIO 25` | `NEO_GRB` 800 kHz (`470 Ω` series) | Pixel `0` = center dot; Pixels `1–6` = outer ring status & dimming mirror |
| **Preset Button 1** | `32` / `GPIO 32` | Active-HIGH (`INPUT_PULLDOWN`) | Cycles Button 1 Preset Slots `1 → 2 → 3 → 4` |
| **Preset Button 2** | `14` / `GPIO 14` | Active-HIGH (`INPUT_PULLDOWN`) | Cycles Button 2 Preset Slots `1 → 2 → 3 → 4` |
| **Preset Button 3** | `SCL` / `GPIO 20` | Active-HIGH (`INPUT_PULLDOWN`) | Cycles Button 3 Preset Slots `1 → 2 → 3 → 4` |
| **Preset Button 4** | `SDA` / `GPIO 22` | Active-HIGH (`INPUT_PULLDOWN`) | Cycles Button 4 Preset Slots `1 → 2 → 3 → 4` |
| **Dimmer Up (`DIM+`)** | `TX` / `GPIO 8` | Active-HIGH (`INPUT_PULLDOWN`) | Increases active bulb brightness by `+15%` |
| **Dimmer Down (`DIM−`)** | `RX` / `GPIO 7` | Active-HIGH (`INPUT_PULLDOWN`) | Decreases active bulb brightness by `−15%` |
| **Power On (`ON`)** | `SCK` / `GPIO 5` | Active-HIGH (`INPUT_PULLDOWN`) | Powers ON all paired active WiZ bulbs |
| **Night Light (`SLEEP`)** | `MO` / `GPIO 19` | Active-HIGH (`INPUT_PULLDOWN`) | Sets active bulbs to Night Light (`R:0, G:10, B:180`, `10%` dim) |
| **Power Off (`OFF`)** | `M1` / `GPIO 21` | Active-HIGH (`INPUT_PULLDOWN`) | Powers OFF all paired active WiZ bulbs |
| **Switch Status LEDs 1–4** | `A0 (26)`, `A5 (4)`, `SCK (5)`, `MO (19)` | Active-LOW (`330 Ω` to `3.3 V`) | Integrated red LEDs inside `PB86-A1` switch caps |
| **Bottom Indicator LED** | `27` / `GPIO 27` | Active-LOW (`330 Ω` to `3.3 V`) | Mirrors Jumper `J1` state continuously |
| **Config Jumper `J1`** | `A3` / `GPIO 39` | Input-Only (`10 kΩ` ext. pull-up) | Open = Custom color labels; Shorted to GND = Neutral `Button 1–4` UI mode |
| **Config Jumper `J2`** | `A4` / `GPIO 36` | Input-Only (`10 kΩ` ext. pull-up) | Provisioned on PCB for future expansion |

> **Flashing Note:** Because `DIM−` (`RX / GPIO 7`) and `DIM+` (`TX / GPIO 8`) share the Feather V2 UART lines, ensure neither dimmer switch is pressed during USB-C serial firmware flashing. Pins `12`, `13`, and `37` are intentionally left unconnected to avoid boot-strapping conflicts.

---

## Bill of Materials (BOM) & Enclosure Cutouts

The 3D-printable enclosure (`115.0 mm × 97.0 mm × 28.0 mm`, `2.0 mm` perimeter wall, `2.5 mm` top deck) snaps directly onto the following mechanical components:

| Qty | Designators | Part / Description | Specification | Top-Deck Panel Opening |
| :---: | :--- | :--- | :--- | :--- |
| **1** | `U1` | Adafruit ESP32 Feather V2 | `ESP32-PICO-MINI-02` (8 MB Flash / 2 MB PSRAM) | Internal 2.54 mm headers |
| **1** | `J_NEO` | Adafruit NeoPixel Jewel | 7-LED RGB (`WS2812B` / `SK6812`) | `Ø 23.0 mm` circular diffuser |
| **4** | `B1–B4` | **PB86-A1** Momentary Step Switch | SPST-NO tactile step switch with integrated red LED | `17.5 mm × 17.5 mm` square |
| **2** | `DIM+, DIM-` | **PBS86-B0** Momentary Step Switch | SPST-NO rectangular tactile step switch | `17.5 mm × 12.5 mm` rectangle |
| **3** | `ON, SLEEP, OFF` | **PB13** Momentary Step Switch | SPST-NO compact square tactile step switch | `12.0 mm × 12.0 mm` square |
| **6** | `R1–R6` | Current-Limiting Resistors | `330 Ω` (`±5%`, `1/8 W`, SMD 0805 / Axial TH) | — |
| **1** | `R7` | NeoPixel Data Line Resistor | `470 Ω` (`±5%`, `1/8 W`, SMD 0805 / Axial TH) | — |
| **2** | `R8, R9` | Jumper Pull-Up Resistors | `10 kΩ` (`±5%`, `1/8 W`, SMD 0805 / Axial TH) | — |
| **2** | `R10, R11` | USB-C CC1 / CC2 Sink Resistors | `5.1 kΩ` (`±1%`, `1/8 W`, SMD 0805) | — |
| **2** | `J1, J2` | 2-Pin Configuration Headers | `2.54 mm` pitch header + shunt cap | — |

---

## Getting Started & Wi-Fi Provisioning

> **Network Requirement:** The ESP32 radio supports **2.4 GHz IEEE 802.11 b/g/n** networks only. Both Photolux Mark II and all target WiZ bulbs must reside on the same 2.4 GHz IPv4 subnet.

1. **Power On:** Connect a 5 V USB-C power supply to the controller. On first boot (or if a saved router is unreachable after 12 seconds), the NeoPixel Jewel pulses blue in **Captive Portal Configuration Mode**.
2. **Join the Setup Access Point:** Connect a phone or computer to the open Wi-Fi network named `Photolux_XX` (where `XX` is the last two hex digits of the ESP32 MAC address). The Jewel will turn solid orange and all four top switch LEDs will illuminate.
3. **Configure Wi-Fi:** Open `http://192.168.4.1` if the captive portal does not launch automatically. Select a 2.4 GHz SSID, enter the network passkey, and click **Save & Connect**.
4. **Open the Web Dashboard:** Note the assigned mDNS hostname (`http://photolux-xx.local`) and IPv4 address, reconnect the client device to the primary Wi-Fi network, and open the dashboard in a browser.
5. **Discover & Pair Bulbs:**
   - Open **Tab 1 (Discovery & Import)** and run a LAN scan to locate WiZ bulbs (or import friendly names from a WiZ v2 local integration JSON export).
   - Open **Tab 2 (Device Directory)** and pair the desired bulbs to the active controller list.
   - Use **Tab 3 (Live Status)** to verify bulb states or trigger a non-destructive Red/White/Blue identification flash, and **Tab 4 (Controller Setup)** to customize the 16 preset slots.

---

## Local HTTP REST API

In Station Mode, Photolux Mark II exposes a JSON REST API on TCP port `80`:

| Method | Endpoint | Description |
| :--- | :--- | :--- |
| `GET` | `/api/info` | Returns device ID, mDNS hostname, SSID, IPv4 address, and Jumper `J1` state (`j1Shorted`). |
| `POST` | `/api/rename-host` | Payload: `{"host":"new-name"}` — Updates the mDNS hostname in NVS and restarts the responder. |
| `POST` | `/api/rename-device` | Payload: `{"ip":"192.168.1.50","name":"Desk Lamp"}` — Renames a bulb in active and catalog storage. |
| `GET` | `/api/discover` | Runs a LAN UDP broadcast + unicast sweep (`1–254`) and updates the bulb catalog. |
| `GET / POST` | `/api/active` | Reads or overwrites the list of paired bulbs (`{"devices":[...]}`) controlled by the switches. |
| `GET` | `/api/ping-active` | Polls live power status for all paired bulbs and refreshes the NeoPixel Jewel. |
| `POST` | `/api/identify?ip=...` | Flashes the target bulb Red, White, and Blue before restoring its prior state. |
| `GET / POST` | `/api/ctrl` | Reads or saves the 16-slot `button1`–`button4` preset configuration JSON. |
| `POST` | `/api/test-ctrl?idx=0&slot=0` | Applies a specific button (`0–3`) and preset slot (`0–3`) across all active bulbs. |
| `GET` | `/reset` | Clears saved Wi-Fi credentials from NVS and reboots into `Photolux_XX` setup mode. |

---

## Repository Structure

```text
├── firmware/               # ESP32 Arduino/PlatformIO source & embedded web UI assets
├── hardware/
│   ├── schematic/          # Photolux Rev 2.6 electrical schematic & netlist
│   ├── pcb/                # 2-Layer Gerber files, drill files & BOM
│   └── enclosure/          # Shapr3D STL files & top-deck machining blueprint
└── docs/                   # Comprehensive Hardware, Firmware & Mechanical Technical Manual
```
