# User guide

## Buttons

| Action | Result |
|---|---|
| Right button | Opens the menu, then moves right |
| Left button | Moves left |
| Hold right for 3 s | Selects the highlighted item |
| Hold both for 3 s in a game | Quits the game |
| Either button during deep sleep | Wakes the keychain |

The menu closes after 20 seconds without a press.

## Menu

| Item | What it does |
|---|---|
| Eyes | Picks a fixed face, or Auto |
| Text | Shows your custom text instead of the face |
| Games | Opens the games list |
| Hotspot | Turns the Wi-Fi hotspot on or off |
| Bright | Steps through 25, 50, 75 and 100% brightness |
| Battery | Shows percentage and voltage |
| Sleep | Goes to deep sleep |
| Exit | Closes the menu |

## Games

| Game | Controls |
|---|---|
| Dino | Right: jump. Left: duck |
| Flappy | Either button: flap |
| Pong | Left: up. Right: down |
| Breakout | Left: left. Right: right |
| Snake | Left and right: turn |

The best score of each game is saved.

## Automatic moods

| Situation | Face |
|---|---|
| The other keychain gets close | Heart eyes for 10 to 15 s |
| The other keychain leaves | Sad for about 20 s |
| Battery below 3.7 V | Sleepy |
| Battery below 3.5 V | Glitching |
| USB plugged in | Asleep |

## Web dashboard

<img src="images/dashboard.png" alt="Web dashboard, sample data" width="320">

The hotspot starts about 5 seconds after power-on. It can also be opened from the menu.

1. Join the Wi-Fi network `E-Keychain` with the password set in `AP_PASS`.
2. Open `http://192.168.4.1`.

It turns off after 15 minutes with no device connected, but stays on while charging. It does not start by itself after waking from deep sleep.

## Battery calibration

Measure the battery with a multimeter, then type the voltage in the dashboard, or send `cal 3.83` (with your value) over serial. The percentage is an estimate based on voltage.

## Serial commands

Speed: 115200 baud.

| Command | Effect |
|---|---|
| `love` / `nolove` | Pretend the other keychain is close / away |
| `linkauto` | Back to automatic detection |
| `cal 3.83` | Calibrate the battery reading |
| `ap` / `apoff` | Turn the hotspot on / off |
| `sleep` | Deep sleep now |
| `?` | Help |
