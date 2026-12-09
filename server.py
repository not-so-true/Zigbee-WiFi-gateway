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


def ieee_to_ipv6(ieee_str: str) -> str:
    ieee = int(ieee_str.replace(":", "").replace("0x", "").strip(), 16)
    hi = ((ieee >> 32) ^ 0x02000000) & 0xFFFFFFFF
    lo = ieee & 0xFFFFFFFF
    return socket.inet_ntop(socket.AF_INET6, struct.pack(">IIII", 0xFE800000, 0, hi, lo))


def ipv6_to_ieee(ip6_str: str) -> str:
    clean = ip6_str.split("%")[0]
    try:
        raw = socket.inet_pton(socket.AF_INET6, clean)
        _, _, hi, lo = struct.unpack(">IIII", raw)
        ieee = (((hi ^ 0x02000000) & 0xFFFFFFFF) << 32) | lo
        return ":".join(f"{(ieee >> (8 * i)) & 0xFF:02x}" for i in range(7, -1,