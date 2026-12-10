# Hardware

Everything needed to build path **B** — the touchscreen that reads the scale over
BLE — and the printed stand it sits in.

## Bill of materials

| # | Part | Qty | Notes |
|---|---|---|---|
| 1 | **Hatch Baby Grow** smart changing pad + scale, model HBG1600 | 1 | The scale itself, unmodified. The firmware reads its load cell directly over BLE; no phone app needed. |
| 2 | **Guition JC3248W535** 3.5" display board | 1 | ESP32-S3 (16 MB flash, 8 MB PSRAM), 320×480 AXS15231B QSPI LCD, capacitive touch. The only electronics to buy. |
| 3 | USB-C cable | 1 | Must carry **data** for the first flash. After that it only powers the board — updates go over Wi-Fi. |
| 4 | 5 V USB power supply | 1 | The board runs permanently on USB power (see [`POWER_AND_STABILITY.md`](../docs/POWER_AND_STABILITY.md)). |
| 5 | [`display-stand.stl`](enclosure/display-stand.stl) | 1 | Printed. Holds the panel at 45°. No screws. |

Software side, not parts: a Home Assistant install with an MQTT broker (the
Mosquitto add-on) for the touchscreen path, or a Hatch account for the cloud path.

## Enclosure

![The display stand, front and back](enclosure/enclosure.png)

| | display-stand |
|---|---|
| Size as printed (X × Y × Z) | 66.1 × 98.0 × 75.4 mm |
| Solid volume | 44.0 cm³ |
| Filament, upper bound (PLA at 100% infill) | 55 g |
| Overhang steeper than 45°, off the bed | 6.2 cm², of which 4.7 cm² flat ceilings |
| Screw holes | none |

The file is in millimetres and already sits on its base, oriented for printing.
Whether its short flat ceilings bridge cleanly or want supports depends on the
printer — check the slicer's support preview.

It is the stand from the `ScaleDisplayV5` design, moved onto the bed. Only a
rigid move was applied: triangle count and volume are identical to the
original, and every edge length is preserved.

Licensed under the repository's [MIT license](../LICENSE), like the code.
