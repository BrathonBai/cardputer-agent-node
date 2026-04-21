# Cardputer ADV Flash Guide

This board may require a manual `RST` press after flashing.

## 1. Connect the device

```bash
pio device list
```

Look for a `cu.usbmodem*` device.

## 2. Build and flash

```bash
cd /path/to/cardputer-agent-adv-fix/cardputer_firmware
pio run -t upload
```

## 3. Reboot if needed

If the board does not restart from flash automatically, press the hardware `RST` button once.

## 4. Check serial output

Expected boot log is similar to:

```text
Cardputer Agent Node v0.3 starting...
GUI: screen=240x135
[WiFi] GOT_IP: <ip>
Connecting to bridge: bridge.local:8766
Agent node ready
```

## 5. Configure Wi-Fi and bridge over serial

```text
wifi,<ssid>,<password>
bridge,<host>,8766
status
reset
```

Example:

```text
wifi,MyWiFi,example-password
bridge,192.168.1.50,8766
```

## Startup flow

1. `BOOT`
2. `CONNECTING_WIFI`
3. `CONNECTING_SERVER`
4. `IDLE`

## Demo use

1. Hold any key to record
2. Release the key to send audio
3. Wait for the host reply
4. Read the text reply on screen
