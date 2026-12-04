# Native ESP32 configuration tool

The native binary contains the settings UI, WPA2 configuration, the generic
libfdt editor, both SoC overlay managers, and S31 USB role setup. It does not
spawn a second configuration program. System operations such as bringing an
interface up or restarting NTP still use their normal BusyBox utility or init
service.

`esp32-config menu` opens libdialog in place on MMU targets with terminfo.
It uses ASCII borders. An unavailable terminal definition, `TERM=dumb`, or a
NOMMU build uses the native text menu. `--help` lists the noninteractive
entry points.

The Buildroot option `BR2_PACKAGE_ESP32_CONFIG` enables this build-only
prototype; it does not install it or replace the existing production entry
points. The build artifact is `build/esp32-config-1.0/build/esp32-config`
under the Buildroot output. S31 uses its normal userspace ABI; native P4 MMU
uses an XIP static PIE with 64 KiB load alignment.

When checking a new build, use an isolated root or emulator:

- Host serial: VT100, xterm and text menu, hostname write, device-tree node and
  type selection, and discarding a draft overlay when exiting.
- Linux: stage, read, and discard on a freshly mounted persistence directory;
  list, inspect, apply and remove a harmless volatile overlay.
- Startup: verify P4 overlay replay and S31 host USB state. For any data-bearing
  storage, use a disposable filesystem and verify a mounted device blocks a
  USB role change.
