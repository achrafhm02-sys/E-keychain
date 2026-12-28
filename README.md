# E-Keychain

![Board](https://img.shields.io/badge/board-ESP32--C3%20SuperMini-e7352c)
![Framework](https://img.shields.io/badge/framework-Arduino-00979d)
![Display](https://img.shields.io/badge/display-SSD1306%20128x64-1f5fa8)
[![Simulation](https://img.shields.io/badge/simulation-Velxio-0a6b3d)](https://velxio.dev/eng_auto/testbadge-copy/)

A pocket-sized companion with an animated face. Build two: they show heart eyes when they get close to each other and turn sad when they are separated.

![Boy and girly faces reacting to another keychain](docs/images/demo.gif)

**[Try it in the browser on Velxio](https://velxio.dev/eng_auto/testbadge-copy/)** · [Hardware](docs/HARDWARE.md) · [User guide](docs/USER_GUIDE.md) · [Schematic](docs/schematic.svg)

## Features

- **Expressive face:** blinking, eyebrows, a mouth and several moods, in a boy or girly style
- **Keychain-to-keychain detection:** ESP-NOW, or Bluetooth LE as an option
- **Battery-aware:** sleepy when low, glitching when nearly empty, asleep while charging
- **Two-button menu and five games:** Dino, Flappy, Pong, Breakout and Snake
- **Web dashboard:** battery graph, face selection, custom text, brightness and calibration, served from the keychain's own Wi-Fi hotspot
- **Deep sleep:** after 2 minutes without activity; either button wakes it

## Screenshots

| Boy face | Girly face |
|---|---|
| ![Boy face moods](docs/images/faces-boy.png) | ![Girly face moods](docs/images/faces-girly.png) |

![Menu screens](docs/images/menu.png)

![The five games](docs/images/games.png)

<details>
<summary>Web dashboard (sample data)</summary>

<img src="docs/images/dashboard.png" alt="Web dashboard with battery graph and face selection" width="360">

</details>

The display images were made by running the firmware's drawing code on a computer. They are not photos of the device.

## Schematic

![Schematic](docs/schematic.png)

The parts list, pinout and power notes are in [docs/HARDWARE.md](docs/HARDWARE.md).

## Getting started

### In the simulator

Open the [Velxio project](https://velxio.dev/eng_auto/testbadge-copy/) and start it. Type `love` or `nolove` in the serial monitor to test the reactions.

![The circuit in Velxio](docs/images/simulation.png)

In this layout the button drawn on the left is on GPIO0, so it acts as the **right** button (it opens the menu).

### On a real board

1. In the Arduino IDE, install the **esp32** board package by Espressif (3.x).
2. Install the libraries **Adafruit SSD1306**, **Adafruit GFX** and **Adafruit BusIO**.
3. Open `firmware/e_keychain/e_keychain.ino`.
4. **Set `SIM_MODE` to `0`.** The repo ships with `1`, which turns off Wi-Fi, the hotspot, keychain detection, battery reading and deep sleep.
5. Change `AP_PASS`, the hotspot password, to your own (at least 8 characters).
6. Select **ESP32C3 Dev Module** with **USB CDC On Boot: Enabled**, then upload.

### Configuration

| Setting | Values |
|---|---|
| `SIM_MODE` | `1` = simulator, `0` = real board |
| `FACE_GIRLY` | `0` = boy face, `1` = girly face |
| `LINK_MODE` | `LINK_WIFI` (faster) or `LINK_BLE` (slower, saves battery). Both keychains must use the same one |
| `CHG_FROM_USB` | `1` = GPIO4 reads the USB divider, `0` = GPIO4 reads the TP4056 red LED pad |

## Repository structure

```
e-keychain/
├── firmware/e_keychain/     Arduino sketch
├── simulation/              Velxio / Wokwi project files
└── docs/
    ├── HARDWARE.md          Parts, pinout, power and battery sensing
    ├── USER_GUIDE.md        Buttons, menu, games, dashboard, serial commands
    ├── schematic.svg/.png   Circuit schematic
    └── images/              Screenshots and demo animation
```
