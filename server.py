import argparse
import json
import queue
import socket
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

GATEWAY_PORT = 3636
MGMT_PORT = 9009
MAX_PAYLOAD = 98
MGMT_MAX_LENGTH = 256
HTML_PATH = Path(__file__).with_name("index.html")

CLUSTERS = {
    0x0000: "Basic",
    0x0001: "Power Config",
    0x0003: "Identify",
    0x0004: "Groups",
    0x0005: "Scenes",
    0x0006: "On/Off",
    0x0008: "Level Control",
    0x0020: "Poll Control",
    0x0300: "Color Control",
    0x0402: "Temperature",
    0x0405: "Humidity",
    0x0702: "Metering",
    0x0B04: "Elec. Measurement",
    0xEF00: "Tuya Private",
}

GLOBAL_CMDS = {
    0x00: "Read Attr",
    0x01: "Read Attr Rsp",
    0x02: "Write Attr",
    0x04: "Write Attr Rsp",
    0x06: "Config Reporting",
    0x07: "Config Report Rsp",
    0x08: "Read Report Cfg",
    0x09: "Read Report Cfg Rsp",
    0x0A: "Report Attr",
    0x0B: "Default Rsp",
    0x0C: "Discover Attr",
}

ZCL_STATUS = {
    0x00: "SUCCESS",
    0x01: "FAILURE",
    0x81: "UNSUP_CLUSTER_CMD",
    0x82: "UNSUP_GENERAL_CMD",
    0x86: "UNSUPPORTED_ATTR",
    0x8C: "UNREPORTABLE_ATTR",
    0x8D: "INVALID_DATA_TYPE",
}

ZCL_TYPE_SIZE = {
    0x10: (1, "B"), 0x18: (1, "B"), 0x20: (1, "B"), 0x28: (1, "b"),
    0x21: (2, "H"), 0x29: (2, "h"), 0x23: (4, "I"), 0x2B: (4, "i"),
    0x30: (1, "B"), 0x31: (2, "H"),
}

MGMT_CMDS = {
    0x00: "MGMT_CMD_ACK",
    0x01: "MGMT_CMD_SET_WIFI",
    0x02: "MGMT_CMD_SET_SERVER",
    0x03: "MGMT_CMD_START_PAIRING",
    0x04: "MGMT_CMD_REPORT_ED",
}

sse_clients: list[queue.Queue] = []
sse_lock = threading.Lock()
devices_lock = threading.Lock()
reported_devices: dict[str, dict] = {}
counters = {"aps": 1, "tsn": 1, "mgmt_tsn": 1}
default_cfg = {"scope": "", "zigbee_port": GATEWAY_PORT, "mgmt_port": MGMT_PORT}


def broadcast_event(event: dict) -> None:
    payload = f"data: {json.dumps(event)}\n\n".encode("utf-8")
    with sse_lock:
        for q in list(sse_clients):
            try:
                q.put_nowait(payload)
            except queue.Full:
                pass


def validate_ipv6(addr_raw: str) -> str:
    addr = addr_raw.strip()
    clean = addr.split("%")[0]
    try:
        socket.inet_pton(socket.AF_INET6, clean)
    except OSError:
        raise ValueError(f"Nieprawidłowy adres IPv6: '{addr}'")
    return addr


def _eui64_u64_to_ipv6(val: int) -> str:
    """Mapowanie 8-bajtowego identyfikatora z ramki REPORT_ED na adres fe80::<EUI-64>."""
    hi = ((val >> 32) ^ 0x02000000) & 0xFFFFFFFF
    lo = val & 0xFFFFFFFF
    return socket.inet_ntop(socket.AF_INET6, struct.pack(">IIII", 0xFE800000, 0, hi, lo))


# --- ZIGBEE APSDE ---
def decode_zcl_value(dtype: int, buf: bytes, pos: int):
    if dtype == 0x22 and pos + 3 <= len(buf):
        return int.from_bytes(buf[pos:pos + 3], "little", signed=False), pos + 3
    if dtype == 0x2A and pos + 3 <= len(buf):
        return int.from_bytes(buf[pos:pos + 3], "little", signed=True), pos + 3
    if dtype == 0x25 and pos + 6 <= len(buf):
        return int.from_bytes(buf[pos:pos + 6], "little", signed=False), pos + 6
    if dtype == 0x42 and pos < len(buf):
        slen = buf[pos]
        s = buf[pos + 1:pos + 1 + slen].decode("utf-8", errors="replace")
        return f'"{s}"', pos + 1 + slen
    if dtype in ZCL_TYPE_SIZE:
        size, fmt = ZCL_TYPE_SIZE[dtype]
        if pos + size <= len(buf):
            return struct.unpack_from("<" + fmt, buf, pos)[0], pos + size
    return None, len(buf)


def format_attr_human(cluster: int, attr_id: int, val) -> str:
    if isinstance(val, int):
        if cluster == 0x0402 and attr_id == 0x0000:
            return f"Temp={val / 100:.2f} °C"
        if cluster == 0x0405 and attr_id == 0x0000:
            return f"RH={val / 100:.2f} %"
        if cluster == 0x0001 and attr_id == 0x0021:
            return f"Bat={val / 2:.1f} %"
        if cluster == 0x0001 and attr_id == 0x0020:
            return f"Vbat={val / 10:.1f} V"
        if cluster == 0x0006 and attr_id == 0x0000:
            return f"OnOff={'ON' if val else 'OFF'}"
        if cluster == 0x0008 and attr_id == 0x0000:
            return f"Level={val} ({round(val * 100 / 254)}%)"
        if cluster == 0x0B04 and attr_id == 0x0505:
            return f"Vrms={val} V"
        if cluster == 0x0B04 and attr_id == 0x0508:
            return f"Irms={val} mA"
        if cluster == 0x0B04 and attr_id == 0x050B:
            return f"Power={val} W"
        if cluster == 0x0702 and attr_id == 0x0000:
            return f"Energy={val}"
    return f"0x{attr_id:04X}={val}"


def decode_zcl_summary(cluster: int, frame_type: int, cmd_id: int, payload: bytes) -> str:
    if frame_type == 0:
        if cmd_id == 0x0B and len(payload) >= 2:
            st = ZCL_STATUS.get(payload[1], f"0x{payload[1]:02X}")
            return f"DefaultRsp(cmd=0x{payload[0]:02X}, {st})"
        if cmd_id == 0x07:
            if len(payload) == 1 and payload[0] == 0:
                return "ConfigReportRsp(ALL SUCCESS)"
            parts, p = [], 0
            while p + 4 <= len(payload):
                st, _, aid = struct.unpack_from("<BBH", payload, p)
                parts.append(f"0x{aid:04X}:{ZCL_STATUS.get(st, f'0x{st:02X}')}")
                p += 4
            return "ConfigReportRsp(" + ", ".join(parts) + ")"
        if cmd_id in (0x0A, 0x01):
            parts, p = [], 0
            while p + 3 <= len(payload):
                aid = struct.unpack_from("<H", payload, p)[0]
                p += 2
                if cmd_id == 0x01:
                    st = payload[p]
                    p += 1
                    if st != 0:
                        parts.append(f"0x{aid:04X}:{ZCL_STATUS.get(st, f'0x{st:02X}')}")
                        continue
                if p >= len(payload):
                    break
                dtype = payload[p]
                p += 1
                val, p = decode_zcl_value(dtype, payload, p)
                if val is None:
                    break
                parts.append(format_attr_human(cluster, aid, val))
            prefix = "Report" if cmd_id == 0x0A else "ReadRsp"
            return f"{prefix}({', '.join(parts)})" if parts else prefix
        return GLOBAL_CMDS.get(cmd_id, f"Global 0x{cmd_id:02X}")

    if cluster == 0x0006:
        return {0x00: "OFF", 0x01: "ON", 0x02: "TOGGLE"}.get(cmd_id, f"OnOff Cmd 0x{cmd_id:02X}")
    if cluster == 0x0008:
        if cmd_id == 0x04 and len(payload) >= 3:
            lvl, tr = struct.unpack_from("<BH", payload)
            return f"MoveToLevel(lvl={lvl}, t={tr/10:.1f}s)"
        if cmd_id in (0x01, 0x05) and len(payload) >= 2:
            mode = "UP" if payload[0] == 0 else "DOWN"
            return f"Move{'WithOnOff' if cmd_id == 0x05 else ''}({mode}, rate={payload[1]})"
        if cmd_id in (0x03, 0x07):
            return "Level STOP"
    if cluster == 0x0300:
        if cmd_id == 0x06 and len(payload) >= 4:
            h, s, tr = struct.unpack_from("<BBH", payload)
            return f"HueSat(H={h}, S={s}, t={tr/10:.1f}s)"
        if cmd_id == 0x0A and len(payload) >= 4:
            mireds, tr = struct.unpack_from("<HH", payload)
            k = round(1_000_000 / mireds) if mireds else 0
            return f"ColorTemp({k}K / {mireds}mired, t={tr/10:.1f}s)"
    return f"ClusterCmd 0x{cmd_id:02X}"


def parse_apsde_packet(data: bytes) -> dict | None:
    if len(data) < 11:
        return None
    aps_fc, dst_ep, cluster_id, profile_id, src_ep, aps_cnt = struct.unpack_from("<BBHHBB", data, 0)
    zcl_fc = data[8]
    zcl_ft = zcl_fc & 0x03
    manuf_spec = (zcl_fc >> 2) & 0x01
    direction = (zcl_fc >> 3) & 0x01
    dis_def_rsp = (zcl_fc >> 4) & 0x01

    if manuf_spec:
        if len(data) < 13:
            return None
        manuf_code, tsn, cmd_id = struct.unpack_from("<HBB", data, 9)
        zcl_hdr_len = 5
    else:
        manuf_code = 0
        tsn, cmd_id = struct.unpack_from("<BB", data, 9)
        zcl_hdr_len = 3

    payload = data[8 + zcl_hdr_len:]
    return {
        "aps": {
            "frame_type": aps_fc & 0x03,
            "delivery_mode": (aps_fc >> 2) & 0x03,
            "ack_format": (aps_fc >> 4) & 0x01,
            "security": (aps_fc >> 5) & 0x01,
            "ack_request": (aps_fc >> 6) & 0x01,
            "ext_header": (aps_fc >> 7) & 0x01,
            "dst_ep": dst_ep,
            "src_ep": src_ep,
            "cluster_id": cluster_id,
            "cluster_name": CLUSTERS.get(cluster_id, f"0x{cluster_id:04X}"),
            "profile_id": profile_id,
            "aps_counter": aps_cnt,
        },
        "zcl": {
            "frame_type": zcl_ft,
            "manuf_spec": manuf_spec,
            "manuf_code": manuf_code,
            "direction": direction,
            "dis_def_rsp": dis_def_rsp,
            "tsn": tsn,
            "cmd_id": cmd_id,
            "payload_hex": payload.hex(" "),
        },
        "summary": decode_zcl_summary(cluster_id, zcl_ft, cmd_id, payload),
        "raw_hex": data.hex(" "),
        "length": len(data),
    }


def build_apsde_packet(req: dict) -> tuple[bytes, dict]:
    aps = req["aps"]
    zcl = req["zcl"]
    payload = bytes.fromhex(zcl.get("payload_hex", "").replace(" ", ""))
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"Payload {len(payload)} B > {MAX_PAYLOAD} B")

    aps_cnt = aps.get("aps_counter")
    if aps_cnt is None or aps_cnt == "":
        aps_cnt = counters["aps"]
        counters["aps"] = (counters["aps"] + 1) & 0xFF
    else:
        aps_cnt = int(aps_cnt) & 0xFF

    tsn = zcl.get("tsn")
    if tsn is None or tsn == "":
        tsn = counters["tsn"]
        counters["tsn"] = (counters["tsn"] + 1) & 0xFF
    else:
        tsn = int(tsn) & 0xFF

    aps_fc = (
        (int(aps.get("frame_type", 0)) & 0x03)
        | ((int(aps.get("delivery_mode", 0)) & 0x03) << 2)
        | ((int(aps.get("ack_format", 0)) & 0x01) << 4)
        | ((int(aps.get("security", 0)) & 0x01) << 5)
        | ((int(aps.get("ack_request", 0)) & 0x01) << 6)
        | ((int(aps.get("ext_header", 0)) & 0x01) << 7)
    )
    aps_hdr = struct.pack(
        "<BBHHBB",
        aps_fc,
        int(aps.get("dst_ep", 1)) & 0xFF,
        int(aps.get("cluster_id", 0x0006)) & 0xFFFF,
        int(aps.get("profile_id", 0x0104)) & 0xFFFF,
        int(aps.get("src_ep", 1)) & 0xFF,
        aps_cnt,
    )

    manuf_spec = int(zcl.get("manuf_spec", 0)) & 0x01
    zcl_fc = (
        (int(zcl.get("frame_type", 1)) & 0x03)
        | (manuf_spec << 2)
        | ((int(zcl.get("direction", 0)) & 0x01) << 3)
        | ((int(zcl.get("dis_def_rsp", 0)) & 0x01) << 4)
    )
    if manuf_spec:
        zcl_hdr = struct.pack("<BHBB", zcl_fc, int(zcl.get("manuf_code", 0)) & 0xFFFF, tsn, int(zcl.get("cmd_id", 0)) & 0xFF)
    else:
        zcl_hdr = struct.pack("<BBB", zcl_fc, tsn, int(zcl.get("cmd_id", 0)) & 0xFF)

    raw = aps_hdr + zcl_hdr + payload
    return raw, parse_apsde_packet(raw)


# --- MANAGEMENT (mgmt.h) ---
def register_reported_device(report: dict) -> list[dict]:
    ip6 = report["ip6"]
    ep_id = str(report["ep_id"])
    role_key = "server" if report["is_server"] else "client"

    with devices_lock:
        dev = reported_devices.setdefault(ip6, {
            "ip6": ip6,
            "last_seen": time.strftime("%H:%M:%S"),
            "endpoints": {},
        })
        dev["last_seen"] = time.strftime("%H:%M:%S")
        ep = dev["endpoints"].setdefault(ep_id, {"server": [], "client": []})
        ep[role_key] = sorted(set(ep[role_key]) | set(report["clusters"]))
        return list(reported_devices.values())


def parse_mgmt_packet(data: bytes) -> dict | None:
    if len(data) < 3:
        return None
    cmd, tsn, length = struct.unpack_from("<BBB", data, 0)
    payload = data[3:3 + length]
    cmd_name = MGMT_CMDS.get(cmd, f"UNKNOWN_0x{cmd:02X}")
    summary = cmd_name
    report = None

    if cmd == 0x00:
        if len(payload) >= 1:
            st = "OK" if payload[0] == 0 else ("FAIL" if payload[0] == 1 else f"0x{payload[0]:02X}")
            summary = f"ACK(TSN={tsn}, status={st})"
        else:
            summary = f"ACK(TSN={tsn})"
    elif cmd == 0x01:
        ssid = payload[:32].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        pwd = payload[32:96].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
        summary = f"SET_WIFI(SSID='{ssid}', PASS={'*' * len(pwd)})"
    elif cmd == 0x02 and len(payload) == 16:
        ip6_txt = socket.inet_ntop(socket.AF_INET6, payload)
        summary = f"SET_SERVER({ip6_txt})"
    elif cmd == 0x03 and len(payload) >= 1:
        summary = f"START_PAIRING({payload[0]} s)"
    elif cmd == 0x04 and len(payload) >= 10:
        dev_id_u64 = struct.unpack_from("<Q", payload, 0)[0]
        ip6_addr = _eui64_u64_to_ipv6(dev_id_u64)
        ep_id = payload[8]
        type_cnt = payload[9]
        is_server = bool(type_cnt & 0x80)
        count = type_cnt & 0x7F
        clusters = []
        for i in range(count):
            off = 10 + 2 * i
            if off + 2 <= len(payload):
                clusters.append(struct.unpack_from("<H", payload, off)[0])
        role = "SERVER" if is_server else "CLIENT"
        cl_txt = ", ".join(f"0x{c:04X}" for c in clusters)
        summary = f"REPORT_ED({ip6_addr}, EP={ep_id}, {role}[{count}]: {cl_txt})"
        report = {
            "ip6": ip6_addr,
            "ep_id": ep_id,
            "is_server": is_server,
            "count": count,
            "clusters": clusters,
        }

    return {
        "cmd": cmd,
        "cmd_name": cmd_name,
        "tsn": tsn,
        "length": length,
        "payload_hex": payload.hex(" "),
        "summary": summary,
        "report": report,
        "raw_hex": data.hex(" "),
    }


def build_mgmt_packet(req: dict) -> tuple[bytes, dict]:
    cmd = int(req.get("cmd", 0)) & 0xFF
    tsn = req.get("tsn")
    if tsn is None or tsn == "":
        tsn = counters["mgmt_tsn"]
        counters["mgmt_tsn"] = (counters["mgmt_tsn"] + 1) & 0xFF
    else:
        tsn = int(tsn) & 0xFF

    payload = bytes.fromhex(req.get("payload_hex", "").replace(" ", ""))
    if len(payload) > MGMT_MAX_LENGTH:
        raise ValueError(f"Payload {len(payload)} B > {MGMT_MAX_LENGTH} B")

    raw = struct.pack("<BBB", cmd, tsn, len(payload)) + payload
    return raw, parse_mgmt_packet(raw)


def send_udp_ipv6(ip6: str, scope: str, port: int, data: bytes) -> str:
    target = f"{ip6}%{scope}" if scope and "%" not in ip6 else ip6
    addrinfo = socket.getaddrinfo(target, port, socket.AF_INET6, socket.SOCK_DGRAM)[0]
    with socket.socket(addrinfo[0], addrinfo[1], addrinfo[2]) as sock:
        sock.sendto(data, addrinfo[4])
    return target


def udp_listener(stop_event: threading.Event, port: int, channel: str) -> None:
    with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.settimeout(0.5)
        sock.bind(("::", port))
        print(f"[*] UDP IPv6 RX [{channel.upper()}] nasłuchuje na [::]:{port}")
        while not stop_event.is_set():
            try:
                data, addr = sock.recvfrom(1024)
            except TimeoutError:
                continue
            ip6 = addr[0].split("%")[0]
            if channel == "zigbee":
                parsed = parse_apsde_packet(data)
                broadcast_event({
                    "type": "packet",
                    "channel": "zigbee",
                    "dir": "RX",
                    "ts": time.strftime("%H:%M:%S"),
                    "ip6": ip6,
                    "frame": parsed,
                    "raw_hex": data.hex(" "),
                    "length": len(data),
                })
            else:
                parsed = parse_mgmt_packet(data)
                broadcast_event({
                    "type": "packet",
                    "channel": "mgmt",
                    "dir": "RX",
                    "ts": time.strftime("%H:%M:%S"),
                    "ip6": ip6,
                    "frame": parsed,
                    "raw_hex": data.hex(" "),
                    "length": len(data),
                })
                if parsed and parsed.get("report"):
                    devs = register_reported_device(parsed["report"])
                    broadcast_event({"type": "devices", "devices": devs})


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def _send_json(self, code: int, obj: dict | list):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            content = HTML_PATH.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(content)))
            self.end_headers()
            self.wfile.write(content)
        elif self.path == "/api/config":
            self._send_json(200, default_cfg)
        elif self.path == "/api/devices":
            with devices_lock:
                self._send_json(200, list(reported_devices.values()))
        elif self.path == "/api/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.end_headers()
            q: queue.Queue = queue.Queue(maxsize=200)
            with sse_lock:
                sse_clients.append(q)
            try:
                self.wfile.write(b": connected\n\n")
                self.wfile.flush()
                while True:
                    try:
                        msg = q.get(timeout=15)
                        self.wfile.write(msg)
                        self.wfile.flush()
                    except queue.Empty:
                        self.wfile.write(b": keepalive\n\n")
                        self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            finally:
                with sse_lock:
                    if q in sse_clients:
                        sse_clients.remove(q)
        else:
            self.send_error(404)

    def do_DELETE(self):
        if self.path == "/api/devices":
            with devices_lock:
                reported_devices.clear()
            broadcast_event({"type": "devices", "devices": []})
            self._send_json(200, {"ok": True})
        else:
            self.send_error(404)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        body = json.loads(self.rfile.read(length)) if length else {}

        if self.path == "/api/send":
            try:
                ip6 = validate_ipv6(body["target"])
                scope = body.get("scope", "").strip()
                port = int(body.get("port", GATEWAY_PORT))
                raw, parsed = build_apsde_packet(body)
                target = send_udp_ipv6(ip6, scope, port, raw)
                event = {
                    "type": "packet",
                    "channel": "zigbee",
                    "dir": "TX",
                    "ts": time.strftime("%H:%M:%S"),
                    "ip6": ip6.split("%")[0],
                    "target": target,
                    "frame": parsed,
                    "raw_hex": raw.hex(" "),
                    "length": len(raw),
                }
                broadcast_event(event)
                self._send_json(200, {"ok": True, "event": event})
            except Exception as exc:
                self._send_json(400, {"ok": False, "error": str(exc)})

        elif self.path == "/api/mgmt/send":
            try:
                ip6 = validate_ipv6(body["target"])
                scope = body.get("scope", "").strip()
                port = int(body.get("port", MGMT_PORT))
                raw, parsed = build_mgmt_packet(body)
                target = send_udp_ipv6(ip6, scope, port, raw)
                event = {
                    "type": "packet",
                    "channel": "mgmt",
                    "dir": "TX",
                    "ts": time.strftime("%H:%M:%S"),
                    "ip6": ip6.split("%")[0],
                    "target": target,
                    "frame": parsed,
                    "raw_hex": raw.hex(" "),
                    "length": len(raw),
                }
                broadcast_event(event)
                self._send_json(200, {"ok": True, "event": event})
            except Exception as exc:
                self._send_json(400, {"ok": False, "error": str(exc)})
        else:
            self.send_error(404)


def main():
    p = argparse.ArgumentParser(description="Zigbee-IPv6 Gateway Web Bridge")
    p.add_argument("--http-port", type=int, default=8080)
    p.add_argument("--udp-port", type=int, default=GATEWAY_PORT)
    p.add_argument("--mgmt-port", type=int, default=MGMT_PORT)
    p.add_argument("--scope", default="", help="Domyślny Scope ID (np. 12 na Windows lub wlan0 na Linux)")
    args = p.parse_args()

    default_cfg["scope"] = args.scope
    default_cfg["zigbee_port"] = args.udp_port
    default_cfg["mgmt_port"] = args.mgmt_port

    stop_event = threading.Event()
    threading.Thread(target=udp_listener, args=(stop_event, args.udp_port, "zigbee"), daemon=True).start()
    threading.Thread(target=udp_listener, args=(stop_event, args.mgmt_port, "mgmt"), daemon=True).start()

    server = ThreadingHTTPServer(("127.0.0.1", args.http_port), Handler)
    server.daemon_threads = True
    print(f"[*] Panel webowy: http://127.0.0.1:{args.http_port}  [Ctrl+C aby zamknąć]")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[*] Zamykanie serwera...")
    finally:
        stop_event.set()
        server.server_close()


if __name__ == "__main__":
    main()