<p align="center">
  <img src="docs/assets/cockpit-logo.png" alt="Alien Cockpit Logo" width="220" />
</p>

<h1 align="center">Alien Cockpit</h1>

<p align="center">
  <strong>Ultra-Lightweight Windows 11 RGB Lighting, Thermal, Fan &amp; Battery Command Center</strong>
</p>

<p align="center">
  <a href="https://irvingngr.github.io/alien-cockpit/"><strong>Official Website</strong></a> &bull;
  <a href="https://github.com/irvingngr/alien-cockpit/releases/latest"><strong>Download Latest Release</strong></a> &bull;
  <a href="https://ko-fi.com/irvingngr"><strong>Support on Ko-fi</strong></a>
</p>

<p align="center">
  <a href="https://ko-fi.com/irvingngr">
    <img src="https://img.shields.io/badge/Support%20on-Ko--fi-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white" alt="Support Alien Cockpit on Ko-fi" />
  </a>
</p>

---

**Alien Cockpit** is an independent, open-source command center for **Windows 11** built as a modern, ultra-lightweight native C++20 fork of [`alien-tools`](https://github.com/T-Troll/alien-tools). Unlike bloated vendor suites, Alien Cockpit consumes **minimal RAM and near-0% idle CPU** with **zero background telemetry or updater services**, compiled into a **single portable `.exe`** with a crisp PerMonitorV2 WebView2 interface.

<p align="center">
  <img src="docs/assets/screenshots/performance.png" alt="Alien Cockpit Performance and System Telemetry" width="860" />
</p>

<p align="center">
  <img src="docs/assets/screenshots/lighting-keyboard.png" alt="Alien Cockpit RGB Lighting Studio" width="860" />
</p>

<p align="center">
  <img src="docs/assets/screenshots/thermals.png" alt="Alien Cockpit Thermals and Cooling Fan Telemetry" width="860" />
</p>

<p align="center">
  <img src="docs/assets/screenshots/battery.png" alt="Alien Cockpit Power and Connected Devices Battery" width="860" />
</p>

---

## Quick Installation (No Building Required)

You do **not** need Visual Studio or any compiler to use Alien Cockpit:

1. Visit the [**Official Website**](https://irvingngr.github.io/alien-cockpit/) or open [**GitHub Releases**](https://github.com/irvingngr/alien-cockpit/releases/latest).
2. Download the latest standalone **`AlienCockpit.exe`** (or `AlienCockpit-v*.zip`).
3. Run **`AlienCockpit.exe`** directly from any folder — all UI assets, icons, and device mappings are compiled inside the single executable (no loose `ui/` or `Mappings/` folders needed).

*(Tip: Enable **Always Run as Administrator** in `System` for automatic elevated access to ACPI BIOS fan curves.)*

---

## Key Features

- **Single-File Portable Executable**: Native C++20 core with embedded WebView2 UI assets and device mappings — zero loose folders, minimal memory footprint, and near-0% idle CPU.
- **1-Click Automatic GitHub Updater**: Built-in WinHTTP updater checks GitHub Releases automatically, downloads and verifies the new standalone `AlienCockpit.exe`, replaces the binary in-place from your current folder, and relaunches seamlessly.
- **Force Remap Copilot (`CP`) Key**: Low-level keyboard hook overrides the hardware `CP` key to launch any `.exe`, shortcut, or Alien Cockpit itself (suppressing Windows' native Copilot/Start Menu behavior).
- **System Tray Connected Device Battery Status**
  - **Mouse Over**: Multi-line hover tooltip showing lighting status and live battery percentage for your laptop and every connected wireless peripheral.
  - **Right-Click Menu**: Live **Battery Status** section listing all connected devices (with charging/AC status); click any entry to jump straight to **Power & Battery**.
- **30 FPS Visual RGB Lighting Studio**
  - Interactive **Full-Size Keyboard** (with Numpad & Power Button), **10-LED RGB Touchpad**, **Wireless Gaming Mouse**, and **45-LED Chassis & Zones** visual maps reflecting live hardware state.
  - Individual **Key / Zone Brightness** alongside global **Master Brightness**, plus customizable **Startup Keyboard Intro Animations**.
  - Smooth continuous 30fps effects: `Static`, `Breathing`, `Pulse`, `Morph`, `Spectrum`, `Wave`, **`Aurora`** multi-color palettes, and keystroke-reactive **`Waves Mode`** ripple overlay.
  - **Interactive Hardware LED Probe Deck**: Toggle hardware probing (`◀` / `▶` or mouse wheel) to identify physical LED IDs and bind zones without losing your profile.
- **Performance, Thermals & Fan Telemetry**
  - Real-time CPU, GPU, DDR5 Memory / XMP, and NVMe Storage gauges paired with one-click hardware BIOS thermal modes (`Battery`, `Quiet`, `Balanced`, `Performance`, `Overdrive`, `Custom`).
  - Live monitoring of 12+ ESIF thermal sensors, multi-fan RPM gauges, and interactive drag-and-drop custom fan curves.
- **Unified Wireless Battery Telemetry**
  - Displays real-time laptop battery percentage and charging status alongside wireless controllers (Xbox, DualSense, DualShock 4), gaming headsets, Bluetooth devices, and HID wireless mice.
- **Profiles & Windows 11 Native Integration**
  - Create, rename, duplicate, and auto-switch custom lighting/thermal profiles per app or power state.
  - **Start with Windows 11** (`--minimized` support), **Always Run as Administrator** (elevated logon task option), low-battery keyboard matrix alert, immersive dark window frame, and **PerMonitorV2** High-DPI sharpness.

---

## Support the Project

Alien Cockpit is free and open-source software maintained independently. If it helps keep your system fast and clutter-free, consider supporting ongoing development:

<p align="left">
  <a href="https://ko-fi.com/irvingngr">
    <img src="https://img.shields.io/badge/Buy%20me%20a%20coffee%20on-Ko--fi-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white" alt="Support on Ko-fi" />
  </a>
</p>

---

## Requirements

- **OS**: Windows 11 (64-bit) — also compatible with Windows 10 v1903+
- **Runtime**: Microsoft Edge WebView2 Runtime (preinstalled on Windows 11)
- **Hardware**: Compatible USB/HID RGB lighting controller or ACPI BIOS thermal/fan interface

---

## Building from Source (Optional)

> Precompiled standalone binaries are already provided in [**Releases**](https://github.com/irvingngr/alien-cockpit/releases). Only follow these steps if you want to modify or compile the source code yourself.

### Prerequisites
- Visual Studio 2022 or 2026 (Desktop development with C++ workload)
- NuGet CLI (`nuget restore AlienCockpit\packages.config -PackagesDirectory packages`)

### Build Steps
1. Clone the repository:
   ```bash
   git clone https://github.com/irvingngr/alien-cockpit.git
   ```
2. Restore NuGet packages:
   ```cmd
   nuget restore AlienCockpit\packages.config -PackagesDirectory packages
   ```
3. Open `AlienCockpit.sln` in Visual Studio and build `Release | x64`, or use MSBuild:
   ```cmd
   msbuild AlienCockpit.sln /t:AlienCockpit /p:Configuration=Release /p:Platform=x64
   ```
4. Automated Windows x64 builds & releases run via [`.github/workflows/build.yml`](.github/workflows/build.yml), and the project website deploys automatically from `docs/` via [`.github/workflows/pages.yml`](.github/workflows/pages.yml).

---

## Disclaimer

**Alien Cockpit** is an independent open-source project provided **"as is"**, without warranty of any kind. Not affiliated with, endorsed by, or sponsored by any PC or peripheral hardware manufacturer. The developer is **not responsible** for any hardware damage, LED wear, thermal issues, or other damage resulting from its use.

---

## Credits & License

Crafted by [**Irving Ngr**](https://ngservers.net) as a lightweight Windows 11 fork of [`alien-tools`](https://github.com/T-Troll/alien-tools) by **Rik Lain (T-Troll)**.

Licensed under the [MIT License](LICENSE).
