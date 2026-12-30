# Wifi Logger (ESP32-C6)

An ESP-IDF project for the Seeed XIAO ESP32-C6 that hosts a secure Wi-Fi scanning logger over HTTPS. The firmware creates a self-hosted access point, serves a responsive web UI, logs detected access points with optional GPS coordinates (via the client browser), and reports battery status from the on-board LiPo input.

## Features
- Access point + station mode so the device can both serve clients and scan nearby Wi-Fi networks.
- HTTPS web interface with a locally generated certificate and private key.
- Single-scan and continuous tracking modes with CSV export.
- SPIFFS-backed logging with `/spiffs/logs.csv` for persistence.
- Battery monitoring via ADC (voltage, percentage, status) with live updates on the dashboard.
- Leaflet-based heat map generation for visualizing logged RSSI data.
![WhatsApp Image 2025-12-15 at 16 59 24_59a05277](https://github.com/user-attachments/assets/1d464522-82ae-449e-9b8a-df10f251d026)
![WhatsApp Image 2025-12-15 at 14 23 11_aeeb26e7](https://github.com/user-attachments/assets/6b16a65f-5fa4-4a78-9314-345b0b6792fe)
![WhatsApp Image 2025-12-15 at 14 23 10_a40a5661](https://github.com/user-attachments/assets/5d8fb51d-fdf2-41db-adb0-075208546acd)


## Hardware
- Board: Seeed Studio XIAO ESP32-C6 (or compatible ESP32-C6 module).
- Battery input connected to ADC1 channel 0 (GPIO0) through a voltage divider matching `VOLTAGE_DIVIDER_RATIO` in `main.c` (default 2:1).
- Optional external antenna control on GPIO14 (configured in `init_wifi_ap`).

![WhatsApp Image 2025-12-15 at 14 23 08_3ca2399e](https://github.com/user-attachments/assets/5e656233-02fe-4d2b-8357-e17b2cf65492)
![WhatsApp Image 2025-12-15 at 14 23 07_0dc82ab6](https://github.com/user-attachments/assets/f9ada872-bd1d-4acb-9302-9625e19419d5)
![WhatsApp Image 2025-12-15 at 14 08 31_482caac7](https://github.com/user-attachments/assets/ed63a62e-8d78-4e55-b122-66e95a59aa6f)



## Prerequisites
1. Install ESP-IDF v5.5 (or matching version listed in `idf_component.yml`).
2. Run the ESP-IDF PowerShell environment script before building:
   - `Set-ExecutionPolicy -Scope CurrentUser RemoteSigned` (first time if needed).
   - `C:\Users\<user>\esp\v5.5.1\esp-idf\export.ps1`.
3. Connect the XIAO ESP32-C6 via USB (note the COM port, e.g., `COM6`).

## Building
```powershell
cd "ESP32-C6-WifiGPS-HeatMap"
idf.py set-target esp32c6
idf.py build
```
The first build configures CMake and generates a self-signed HTTPS certificate for `192.168.4.1` using the ESP-IDF Python environment. The build keeps the certificate and private key in `build/tls/` and embeds them in the firmware. Incremental builds reuse that pair.

Use a separate build directory for each device. A fresh build directory generates a new identity. To replace an exposed key, rebuild in a new directory and flash the device. Keep build files and firmware binaries private because they contain the key. Never reuse an identity from an older published build.

To check local certificate generation without hardware, run `python tests/test_local_tls.py` from the project root.

## Flashing Firmware
```powershell
idf.py -p COM6 flash
```
Replace `COM6` with the serial port detected on your system. After flashing, you can monitor logs with:
```powershell
idf.py -p COM6 monitor
```
Use `Ctrl+]` to exit the monitor.

## Using The Web UI
1. Power the device and connect to the Wi-Fi network `XIAO-Logger` (default password `ChangeMe123`).
2. Browse to `https://192.168.4.1/` (accept the self-signed certificate warning).
3. Grant location permissions in the browser so GPS data can be attached to scans.
4. Use **Single Scan** for one-time scans or **Start Tracking** to continuously log access points.
5. The **Battery** card shows live voltage, percentage, and status pulled from the `/battery` endpoint every 30 seconds.
6. Download logged data with **Download CSV**, or generate a heat map once you have internet access (the map libraries load from a CDN).

### Heat Map Workflow
1. While connected to `XIAO-Logger`, run scans to populate the log with GPS-tagged rows.
2. Press **Stop Tracking** (if active) and leave the logger Wi-Fi network.
3. Connect your phone or laptop to the internet (cellular or another Wi-Fi).
4. Revisit `https://192.168.4.1/` (you do not need to stay connected; the device can remain powered). The heat-map request will attempt to fetch Leaflet from the internet; once loaded, reconnect to the logger if you need a LAN link.
5. Press **Generate Heat Map**. If the CDN request fails, the UI prompts you to reconnect to the internet before trying again.

### Changing Wi-Fi Credentials
Edit `main/main.c` to update `WIFI_SSID` and `WIFI_PASSWORD` from their default values. Rebuild and flash to apply the new credentials.

## Data Storage
- Logs append to `/spiffs/logs.csv` on the device's SPIFFS partition.
- The `/download` endpoint streams the current log file.
- `/clear` removes the log file contents.

## Customization
- Update Wi-Fi credentials in `main/main.c` (`WIFI_SSID`, `WIFI_PASSWORD`).
- Adjust `VOLTAGE_DIVIDER_RATIO` and ADC channel definitions for alternate battery sensing hardware.
- To supply your own HTTPS identity, place a matching `cert.pem` and unencrypted `key.pem` in the local build directory under `tls/` before configuration. A partial or mismatched pair stops configuration.

## License
This project inherits component licenses from ESP-IDF and third-party dependencies under `managed_components`. Review their respective `LICENSE` files as needed.
