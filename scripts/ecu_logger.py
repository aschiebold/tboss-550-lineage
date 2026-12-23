#!/usr/bin/env python3
"""
Massimo T-Boss 550 (Delphi MT05 / LH500) Live OBD2 ECU Data Logger
------------------------------------------------------------------
Zero-dependency Python 3 logger for STN2230 / OBDLink / ELM327 USB adapters
over ISO 14230-4 (KWP2000 Fast Init).

Logs all live ECU sensors to a timestamped CSV file while displaying a real-time
terminal readout and flagging anomalies (fuel trims, voltage, coolant temp,
O2 sensor, DTCs).

Usage:
    python3 scripts/ecu_logger.py                        # full log until Ctrl-C
    python3 scripts/ecu_logger.py --blip                 # high-speed RPM/TPS/MAP/Timing blip log
    python3 scripts/ecu_logger.py --duration 60          # log for 60 seconds
    python3 scripts/ecu_logger.py --port /dev/cu.usbserial-... --out my_run.csv
"""

from __future__ import annotations

import argparse
import csv
import datetime
import glob
import os
import select
import signal
import sys
import termios
import time


class OBDLink:
    def __init__(self, port: str, baud: int = 115200):
        self.port = port
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        br = getattr(termios, f"B{baud}")
        attrs[4] = br
        attrs[5] = br
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        termios.tcflush(self.fd, termios.TCIOFLUSH)

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass

    def cmd(self, s: str, wait: float = 1.5) -> str:
        os.write(self.fd, (s + "\r").encode())
        buf = b""
        t0 = time.time()
        while time.time() - t0 < wait:
            r, _, _ = select.select([self.fd], [], [], 0.02)
            if r:
                buf += os.read(self.fd, 4096)
                if b">" in buf:
                    break
        return buf.decode(errors="replace").replace("\r", "\n").replace(">", "").strip()

    def init_kwp(self):
        self.cmd("ATZ", 1.5)
        self.cmd("ATE0", 0.4)
        self.cmd("ATL0", 0.4)
        self.cmd("ATH0", 0.4)
        self.cmd("ATS1", 0.4)
        self.cmd("ATST 10", 0.4)
        self.cmd("ATSP5", 0.4)
        r = self.cmd("0100", 4.0)
        if "41 00" not in r:
            raise RuntimeError(f"ECU did not respond to KWP Fast Init (0100 -> {r!r})")

    def query_pid(self, pid_hex: str, fast: bool = False) -> list[int] | None:
        q = f"01{pid_hex} 1" if fast else f"01{pid_hex}"
        r = self.cmd(q, 0.4 if fast else 0.8)
        for line in r.splitlines():
            parts = line.strip().split()
            if len(parts) >= 3 and parts[0] == "41" and parts[1].upper() == pid_hex.upper():
                try:
                    return [int(x, 16) for x in parts[2:]]
                except ValueError:
                    return None
        return None

    def read_voltage(self) -> float | None:
        r = self.cmd("ATRV", 0.4)
        try:
            return float(r.replace("V", "").strip())
        except ValueError:
            return None

    def read_dtcs(self, mode: str = "03") -> list[str]:
        r = self.cmd(mode, 1.0)
        dtcs = []
        expect = "43" if mode == "03" else "47"
        for line in r.splitlines():
            parts = line.strip().split()
            if parts and parts[0] == expect:
                bs = [int(x, 16) for x in parts[1:]]
                for i in range(0, len(bs) - 1, 2):
                    a, b = bs[i], bs[i + 1]
                    if a == 0 and b == 0:
                        continue
                    prefix = ["P", "C", "B", "U"][(a >> 6) & 3]
                    code = f"{prefix}{(a >> 4) & 3}{a & 0xF:X}{b:02X}"
                    dtcs.append(code)
        return dtcs


def auto_detect_port() -> str:
    candidates = sorted(
        glob.glob("/dev/cu.usbserial-*")
        + glob.glob("/dev/cu.usbmodem*")
        + glob.glob("/dev/ttyUSB*")
        + glob.glob("/dev/ttyACM*")
    )
    if not candidates:
        raise FileNotFoundError("No USB serial OBD2 adapter found in /dev/cu.* or /dev/ttyUSB*")
    return candidates[0]


def fuel_status_str(code: int) -> str:
    return {
        0: "OFF",
        1: "OPEN_TEMP",
        2: "CLOSED_LOOP",
        4: "OPEN_LOAD",
        8: "OPEN_FAULT",
        16: "CLOSED_FAULT",
    }.get(code, f"0x{code:02X}")


def check_flags(row: dict) -> list[str]:
    flags = []
    if row["coolant_f"] is not None and row["coolant_f"] >= 215.0:
        flags.append(f"HIGH_TEMP({row['coolant_f']:.0f}F)")
    if row["volts"] is not None and row["rpm"] is not None and row["rpm"] > 500:
        if row["volts"] < 12.4:
            flags.append(f"LOW_CHARGE({row['volts']:.1f}V)")
        elif row["volts"] > 15.0:
            flags.append(f"OVER_VOLT({row['volts']:.1f}V)")
    if row["stft_pct"] is not None and abs(row["stft_pct"]) >= 15.0:
        flags.append(f"STFT({row['stft_pct']:+.1f}%)")
    if row["ltft_pct"] is not None and abs(row["ltft_pct"]) >= 15.0:
        flags.append(f"LTFT({row['ltft_pct']:+.1f}%)")
    if row["dtcs"]:
        flags.append(f"DTC({row['dtcs']})")
    return flags


def main():
    ap = argparse.ArgumentParser(description="Massimo T-Boss 550 Delphi ECU OBD2 Data Logger")
    ap.add_argument("--port", help="Serial port (auto-detected if omitted)")
    ap.add_argument("--baud", type=int, default=115200, help="Adapter baud rate (default 115200)")
    ap.add_argument("--out", help="Output CSV path (default: logs/ecu_log_<timestamp>.csv)")
    ap.add_argument("--duration", type=float, default=0.0, help="Optional duration in seconds (0 = until Ctrl-C)")
    ap.add_argument("--blip", action="store_true", help="High-speed transient mode (RPM/TPS/MAP/Timing only) for throttle-blip bog analysis")
    args = ap.parse_args()

    port = args.port or auto_detect_port()
    ts_str = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    prefix = "ecu_blip" if args.blip else "ecu_log"
    out_path = args.out or os.path.join(repo_root, "logs", f"{prefix}_{ts_str}.csv")
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)

    print(f"Connecting to {port} @ {args.baud} baud...")
    obd = OBDLink(port, args.baud)
    obd.init_kwp()

    if args.blip:
        obd.cmd("ATST 08", 0.3)
        ect_b = obd.query_pid("05", fast=True)
        ect_f = round((ect_b[0] - 40) * 1.8 + 32.0, 1) if ect_b else None
        baro_b = obd.query_pid("33", fast=True)
        baro = baro_b[0] if baro_b else None
        print(f"FAST BLIP MODE active! ECT={ect_f}F | Baro={baro} kPa")
        print(f"Logging RPM/TPS/MAP/Timing at max rate to: {out_path}")
        print("Do 3-5 quick throttle blips in Neutral (or gear tip-in), then press Ctrl-C.\n")

        stop = False
        def handle_blip_sig(sig, frame):
            nonlocal stop
            stop = True
        signal.signal(signal.SIGINT, handle_blip_sig)
        signal.signal(signal.SIGTERM, handle_blip_sig)

        bfields = ["timestamp", "elapsed_s", "rpm", "tps_pct", "map_kpa", "timing_deg", "o2_1_v", "note"]
        t0 = time.time()
        n = 0
        prev_rpm = None
        prev_tps = None
        min_rpm, max_rpm, max_tps, max_map = 99999.0, 0.0, 0.0, 0

        with open(out_path, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=bfields)
            w.writeheader()
            while not stop:
                el = time.time() - t0
                if args.duration > 0 and el >= args.duration:
                    break
                row = {k: None for k in bfields}
                row["timestamp"] = datetime.datetime.now().isoformat(timespec="milliseconds")
                row["elapsed_s"] = round(el, 3)
                try:
                    b = obd.query_pid("0C", fast=True)
                    if b and len(b) >= 2:
                        row["rpm"] = round(((b[0] << 8) | b[1]) / 4.0, 1)
                    b = obd.query_pid("11", fast=True)
                    if b:
                        row["tps_pct"] = round(b[0] * 100.0 / 255.0, 1)
                    b = obd.query_pid("0B", fast=True)
                    if b:
                        row["map_kpa"] = b[0]
                    b = obd.query_pid("0E", fast=True)
                    if b:
                        row["timing_deg"] = round(b[0] / 2.0 - 64.0, 1)
                    if n % 4 == 0:
                        b = obd.query_pid("14", fast=True)
                        if b:
                            row["o2_1_v"] = round(b[0] * 0.005, 3)
                except (OSError, RuntimeError) as exc:
                    row["note"] = "USB_DROP"
                    w.writerow(row); f.flush()
                    print(f"[{el:6.2f}s] !! USB drop ({exc}) — reconnecting...")
                    obd.close()
                    while not stop:
                        time.sleep(0.5)
                        try:
                            port = args.port or auto_detect_port()
                            obd = OBDLink(port, args.baud)
                            obd.init_kwp()
                            obd.cmd("ATST 08", 0.3)
                            break
                        except Exception:
                            pass
                    continue

                note = ""
                if row["tps_pct"] is not None and prev_tps is not None and row["rpm"] is not None and prev_rpm is not None:
                    if (row["tps_pct"] - prev_tps) >= 3.0 and (row["rpm"] - prev_rpm) <= -50.0:
                        note = "BOG_DIP!"
                row["note"] = note
                w.writerow(row)
                f.flush()

                if row["rpm"] is not None:
                    min_rpm = min(min_rpm, row["rpm"])
                    max_rpm = max(max_rpm, row["rpm"])
                    prev_rpm = row["rpm"]
                if row["tps_pct"] is not None:
                    max_tps = max(max_tps, row["tps_pct"])
                    prev_tps = row["tps_pct"]
                if row["map_kpa"] is not None:
                    max_map = max(max_map, row["map_kpa"])

                n += 1
                o2s = f" | O2:{row['o2_1_v']:.3f}V" if row["o2_1_v"] is not None else ""
                print(
                    f"[{el:6.2f}s] RPM:{row['rpm'] or 0:6.1f} | TPS:{row['tps_pct'] or 0:4.1f}% | "
                    f"MAP:{row['map_kpa'] or 0:3d}kPa | TIM:{row['timing_deg'] or 0:+5.1f}°{o2s}"
                    + (f"  << {note}" if note else "")
                )

        obd.close()
        dur = max(0.01, time.time() - t0)
        print(f"\nBLIP SUMMARY: {n} samples in {dur:.1f}s ({n/dur:.1f} Hz) | RPM {min_rpm:.0f}-{max_rpm:.0f} | Max TPS {max_tps:.1f}% | Max MAP {max_map} kPa")
        print(f"Saved -> {out_path}")
        return

    dtcs_stored = obd.read_dtcs("03")
    dtcs_pending = obd.read_dtcs("07")
    print(f"Connected! Delphi KWP2000 active | Stored DTCs: {dtcs_stored or 'None'} | Pending: {dtcs_pending or 'None'}")
    print(f"Logging to: {out_path}")
    print("Press Ctrl-C to stop and print run summary.\n")

    fields = [
        "timestamp", "elapsed_s", "volts", "rpm", "tps_pct", "load_pct",
        "coolant_f", "coolant_c", "iat_f", "iat_c", "map_kpa", "baro_kpa",
        "timing_deg", "stft_pct", "ltft_pct", "o2_1_v", "o2_2_v",
        "fuel_pct", "speed_mph", "fuel_sys", "runtime_s", "eng_hours",
        "dtcs", "flags",
    ]

    stop = False

    def handle_sig(sig, frame):
        nonlocal stop
        stop = True

    signal.signal(signal.SIGINT, handle_sig)
    signal.signal(signal.SIGTERM, handle_sig)

    stats = {k: [] for k in ("volts", "rpm", "tps_pct", "load_pct", "coolant_f", "iat_f", "map_kpa", "timing_deg", "stft_pct", "ltft_pct", "o2_1_v", "speed_mph")}
    all_flags = set()
    t_start = time.time()
    sample = 0

    with open(out_path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()

        # Read slow-changing PIDs once initially, then refresh every 15 samples
        baro_kpa = None
        fuel_pct = None
        eng_hours = None
        dtcs_str = ",".join(sorted(set(dtcs_stored + dtcs_pending)))

        while not stop:
            now = time.time()
            elapsed = now - t_start
            if args.duration > 0 and elapsed >= args.duration:
                break

            row = {k: None for k in fields}
            row["timestamp"] = datetime.datetime.now().isoformat(timespec="milliseconds")
            row["elapsed_s"] = round(elapsed, 2)

            try:
                # Fast live PIDs (every cycle)
                b = obd.query_pid("0C")
                if b and len(b) >= 2:
                    row["rpm"] = round(((b[0] << 8) | b[1]) / 4.0, 1)

                b = obd.query_pid("11")
                if b:
                    row["tps_pct"] = round(b[0] * 100.0 / 255.0, 1)

                b = obd.query_pid("04")
                if b:
                    row["load_pct"] = round(b[0] * 100.0 / 255.0, 1)

                b = obd.query_pid("0B")
                if b:
                    row["map_kpa"] = b[0]

                b = obd.query_pid("0E")
                if b:
                    row["timing_deg"] = round(b[0] / 2.0 - 64.0, 1)

                b = obd.query_pid("06")
                if b:
                    row["stft_pct"] = round((b[0] - 128) * 100.0 / 128.0, 1)

                b = obd.query_pid("07")
                if b:
                    row["ltft_pct"] = round((b[0] - 128) * 100.0 / 128.0, 1)

                b = obd.query_pid("14")
                if b:
                    row["o2_1_v"] = round(b[0] * 0.005, 3)

                b = obd.query_pid("0D")
                if b:
                    row["speed_mph"] = round(b[0] * 0.621371, 1)

                b = obd.query_pid("05")
                if b:
                    c = b[0] - 40
                    row["coolant_c"] = c
                    row["coolant_f"] = round(c * 1.8 + 32.0, 1)

                b = obd.query_pid("0F")
                if b:
                    c = b[0] - 40
                    row["iat_c"] = c
                    row["iat_f"] = round(c * 1.8 + 32.0, 1)

                row["volts"] = obd.read_voltage()

                # Slower PIDs (every 10th sample to keep sample rate snappy)
                if sample % 10 == 0:
                    b = obd.query_pid("03")
                    if b:
                        row["fuel_sys"] = fuel_status_str(b[0])
                    b = obd.query_pid("15")
                    if b:
                        row["o2_2_v"] = round(b[0] * 0.005, 3)
                    b = obd.query_pid("1F")
                    if b and len(b) >= 2:
                        row["runtime_s"] = (b[0] << 8) | b[1]
                    b = obd.query_pid("2F")
                    if b:
                        fuel_pct = round(b[0] * 100.0 / 255.0, 1)
                    b = obd.query_pid("33")
                    if b:
                        baro_kpa = b[0]
                    b = obd.query_pid("7F")
                    if b and len(b) >= 5:
                        secs = (b[1] << 24) | (b[2] << 16) | (b[3] << 8) | b[4]
                        eng_hours = round(secs / 3600.0, 2)
                    if sample > 0 and sample % 30 == 0:
                        dtcs_str = ",".join(sorted(set(obd.read_dtcs("03") + obd.read_dtcs("07"))))
            except (OSError, RuntimeError) as exc:
                row["flags"] = "USB_DISCONNECT_RECONNECT"
                all_flags.add("USB_DISCONNECT_RECONNECT")
                w.writerow(row)
                f.flush()
                print(f"[{elapsed:6.1f}s] !! USB/OBD drop ({exc}) — auto-reconnecting...")
                obd.close()
                while not stop:
                    time.sleep(0.5)
                    try:
                        port = args.port or auto_detect_port()
                        obd = OBDLink(port, args.baud)
                        obd.init_kwp()
                        print(f"[{time.time() - t_start:6.1f}s] ++ Reconnected to {port}!")
                        break
                    except Exception:
                        pass
                continue

            row["baro_kpa"] = baro_kpa
            row["fuel_pct"] = fuel_pct
            row["eng_hours"] = eng_hours
            row["dtcs"] = dtcs_str

            flags = check_flags(row)
            row["flags"] = ";".join(flags)
            for fl in flags:
                all_flags.add(fl)

            w.writerow(row)
            f.flush()

            for k in stats:
                if row[k] is not None:
                    stats[k].append(row[k])

            sample += 1
            flag_txt = f"  !! {row['flags']}" if flags else ""
            print(
                f"[{elapsed:6.1f}s] "
                f"RPM:{row['rpm'] or 0:6.0f} | "
                f"TPS:{row['tps_pct'] or 0:4.1f}% | "
                f"LOAD:{row['load_pct'] or 0:4.1f}% | "
                f"MAP:{row['map_kpa'] or 0:3d}kPa | "
                f"TIM:{row['timing_deg'] or 0:+5.1f}° | "
                f"STFT:{row['stft_pct'] or 0:+5.1f}% | "
                f"LTFT:{row['ltft_pct'] or 0:+5.1f}% | "
                f"O2:{row['o2_1_v'] or 0:.3f}V | "
                f"ECT:{row['coolant_f'] or 0:5.1f}F | "
                f"BAT:{row['volts'] or 0:4.1f}V"
                f"{flag_txt}"
            )

    obd.close()

    print("\n" + "=" * 78)
    print(f"LOG SUMMARY ({sample} samples in {time.time() - t_start:.1f}s) -> {out_path}")
    print("=" * 78)
    for k, vals in stats.items():
        if vals:
            print(f"  {k:12s}: min={min(vals):7.2f}  avg={sum(vals)/len(vals):7.2f}  max={max(vals):7.2f}")
    print(f"  Anomalies   : {', '.join(sorted(all_flags)) if all_flags else 'None detected'}")


if __name__ == "__main__":
    main()
