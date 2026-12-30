# Massimo T-Boss 550 — MCU & CAN UART Protocol

Reverse-engineered from the stock head unit (`libts59xhw.so`, `libcan59.so`, `CCanJnzqStcTS`, and live captures on a Massimo T-Boss 550 with MCU firmware `STCG5.231024`).

---

## 1. Physical Transport

- **Device:** `/dev/ttyS2`
- **Serial settings:** `38400` baud, `8N1`, raw mode (**important:** disable software flow control `IXON`/`IXOFF`, because byte 2 of every CAN frame is `0x11` = `XON`!)
- The STM/AutoChips MCU sits between the UTV's J1939 CAN bus and the Android SoC. All CAN traffic is tunneled inside MCU frames on `/dev/ttyS2`.

---

## 2. MCU Framing (`0x23` Protocol)

Every packet between Android and the MCU uses:

```text
[0x23] [CMD] [LEN] [DATA_0 ... DATA_{LEN-1}] [XOR_CSUM]
```

Where:
```c
XOR_CSUM = CMD ^ LEN ^ DATA_0 ^ DATA_1 ^ ... ^ DATA_{LEN-1}
```

### Required Boot Handshake (Android → MCU)

At boot, the MCU repeatedly sends `23 41 04 00 00 00 <cnt> <xor>` waiting for Android to wake it up. Send these packets in order:

| Step | CMD | Name | Payload | Purpose |
|---:|---|---|---|---|
| 1 | `0x48` (`'H'`) | `c_SendHold` | `00` (1 byte) | Wake MCU out of wait state (MCU replies with `23 56` version `STCG5.231024` + `23 47`) |
| 2 | `0x53` (`'S'`) | `SendArmState` | `00 00 00 00 00 00 00 32 00 00` (10 bytes) | Report ARM ready state (also sent every ~1s as heartbeat) |
| 3 | `0x50` (`'P'`) | MCU Param Config | 60 bytes (zeros, with `data[56]=0x01`, `data[57]=0x01`) | Enable CAN box forwarding in MCU |
| 4 | `0x4B` (`'K'`) | MCU Key Config | 46 bytes (zeros) | Complete MCU boot config |
| 5 | `0x43` (`'C'`) | `SendCanMsg` (Connect) | `2E 81 01 01 7C` (5 bytes) | CAN Connect (`CCan::Connect()`) |
| 6 | `0x43` (`'C'`) | `SendCanMsg` (Start) | `2E 83 01 01 7A` (5 bytes) | CAN Start for **`Jnzq_Ts_Sub_lh_Massimo`** (`subType=1`!) |

> **Critical:** Sending `2E 83 01 00 7B` (`subType=0`, generic `Jnzq_Ts_Sub_bzdw`) causes the MCU to transmit `2E 09 11` frames with only its internal ADC values (`BatV_AD`, `OilV_AD`) while all ECU CAN fields stay `0xFF`. Sending `2E 83 01 01 7A` (`subType=1`) enables full Massimo ECU decoding!

---

## 3. Massimo CAN Telemetry Frame (`2E 09 11`)

The MCU forwards 21-byte CAN frames wrapped inside `23 43 15 <21-byte frame> <xor>`:

```text
[0x2E] [0x09] [0x11] [d[0] ... d[16]] [CSUM]
```

Checksum:
```c
CSUM = (~(0x09 + 0x11 + d[0] + d[1] + ... + d[16])) & 0xFF
```

### Payload Byte Map (`d[0]..d[16]`)

| Byte | Name | Encoding / Formula | Notes (Observed on T-Boss 550) |
|---:|---|---|---|
| `d[0]` | `Dw` (Gear) | ASCII: `72='H'`, `76='L'`, `78='N'`, `80='P'`, `82='R'`, `0`=none | Shifter order: `R - N - H - L` (separate mechanical Park handle) |
| `d[1]` | `DriveMode` | Low nibble `d[1] & 0x0F` = Front (`F`=off, `0`=open, `5`=locked); High nibble `d[1] >> 4` = Rear (`0`=open, `5`=locked) | `0x0F`=2WD, `0x5F`=2WD Lock, `0x50`=4WD, `0x55`=4WD Lock, `0xFF`=ECU off |
| `d[2]` | `WarnLed` | `64` (`0x40`) = Fault / Check Engine LED ON | `0` when healthy |
| `d[3..5]` | `SPN` / `FMI` | `SPN = d[3] \| (d[4] << 8) \| ((d[5] >> 5) << 16)` (19-bit)<br>`FMI = d[5] & 0x1F` (5-bit) | J1939 diagnostic trouble code |
| `d[6]` | `WaterTemp` | Unsigned °C (`°F = °C * 1.8 + 32`) | Redline warning at `>= 116 °C` (`241 °F`); normal operating ~`82 °C` |
| `d[7]` | `OilVal` (Fuel) | Unsigned `0–100` (%) | Fuel tank level percentage |
| `d[8]` | `Flags` | Bit 0: Low Beam<br>Bit 1: High Beam<br>Bit 2: Turn Left<br>Bit 3: Turn Right<br>Bit 4: Oil Pressure Warning<br>Bit 5: `OilV_AD_VALID` | Normal running with lights off = `0x20` (`32`) |
| `d[9..11]` | `Distance` | 24-bit little-endian km: `d[9] \| (d[10] << 8) \| (d[11] << 16)` | `0xFFFFFF` = invalid/ECU off; `mi = km * 0.62137` |
| `d[12]` | `TPS` | Speed offset byte (always `0` on T-Boss 550) | Subtracted from `Speed` in stock app; unused on Massimo |
| `d[13]` | `Speed` | `KPH = d[13] - d[12]`; `MPH = KPH * 0.62137` | `255` (`0xFF`) = invalid/ECU off |
| `d[14]` | `Rpm` | `RPM = d[14] * 41` | `255` (`0xFF`) = invalid/ECU off; idle ≈ `36` (`1,476 RPM`) |
| `d[15]` | `BatV_AD` | `Volts = d[15] / 10.0` | e.g., `114` = `11.4 V` (engine off), `138–145` = `13.8–14.5 V` (charging) |
| `d[16]` | `OilV_AD` | Raw ADC value | `0` when ECU active; `100` when ECU offline |

### Example Live Frame (Engine Idling in Neutral)

```text
2E 09 11 4E 0F 00 00 00 00 52 64 20 0E 00 00 00 00 24 8C 00 F0
```
- `d[0] = 0x4E` (`'N'`) → Neutral
- `d[6] = 0x52` (`82`) → `82 °C` (`179.6 °F`)
- `d[7] = 0x64` (`100`) → `100%` Fuel
- `d[8] = 0x20` → `OilV_AD_VALID`
- `d[9..11] = 0x00000E` (`14`) → `14 km` (`8.7 mi`)
- `d[14] = 0x24` (`36`) → `1,476 RPM`
- `d[15] = 0x8C` (`140`) → `14.0 V`
