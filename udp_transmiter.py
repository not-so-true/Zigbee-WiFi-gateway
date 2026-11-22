import argparse
import colorsys
import socket
import struct
from dataclasses import dataclass

WIFI_RAW_PORT = 3636
ZIGBEE_MAX_PAYLOAD = 96

# Frame types
FT_COMMON = 0           # EZB_ZCL_FRAME_TYPE_COMMON
FT_CLUSTER_SPEC = 1     # EZB_ZCL_FRAME_TYPE_CLUSTER_SPECIFIC

# Global Command IDs
CMD_CONFIGURE_REPORTING = 0x06

# Reporting directions
REPORT_SEND = 0x00      # EZB_ZCL_REPORTING_SEND
REPORT_RECV = 0x01      # EZB_ZCL_REPORTING_RECV


def ieee_to_ipv6(ieee_str: str) -> str:
    """Konwersja IEEE (np. 'a4:c1:38:12:34:56:78:9a') -> fe80::<EUI-64> jak w gateway.c."""
    ieee = int(ieee_str.replace(":", "").replace("0x", ""), 16)
    hi = ((ieee >> 32) ^ 0x02000000) & 0xFFFFFFFF
    lo = ieee & 0xFFFFFFFF
    return socket.inet_ntop(socket.AF_INET6, struct.pack(">IIII", 0xFE800000, 0, hi, lo))


def pack_config_report_record(
    attr_id: int,
    direction: int = REPORT_SEND,
    attr_type: int = 0x29,          # np. 0x10=bool, 0x20=u8, 0x21=u16, 0x29=s16
    min_interval: int = 5,
    max_interval: int = 60,
    reportable_change: int = 0,
    signed: bool = False,
    timeout: int = 0,
) -> bytes:
    """Pakuje 24-bajtową strukturę ezb_zcl_config_report_record_t (wyrównanie ESP32-C6 RISC-V)."""
    if direction == REPORT_SEND:
        delta_bytes = struct.pack("<q" if signed else "<Q", reportable_change)
        return struct.pack("<BxH4xBxHH2x8s", direction, attr_id, attr_type, min_interval, max_interval, delta_bytes)
    else:
        return struct.pack("<BxH4xH14x", direction, attr_id, timeout)


def pack_level(level: int, transition_ds: int = 10) -> bytes:
    """Cluster 0x0008, Cmd 0x04 (Move to Level with On/Off): level (0..254), czas [0.1 s]."""
    level = max(0, min(254, level))
    return struct.pack("<BH", level, transition_ds)


def pack_color_temp(kelvin: int, transition_ds: int = 10) -> bytes:
    """Cluster 0x0300, Cmd 0x0A (Move to Color Temperature): mireds = 1e6/K, czas [0.1 s]."""
    mireds = max(153, min(500, round(1_000_000 / kelvin)))
    return struct.pack("<HH", mireds, transition_ds)


def pack_color_rgb(r: int, g: int, b: int, transition_ds: int = 10) -> bytes:
    """Cluster 0x0300, Cmd 0x06 (Move to Hue and Saturation): RGB (0..255) -> ZCL Hue/Sat (0..254)."""
    h, s, _ = colorsys.rgb_to_hsv(r / 255.0, g / 255.0, b / 255.0)
    hue = min(254, round(h * 254))
    sat = min(254, round(s * 254))
    return struct.pack("<BBH", hue, sat, transition_ds)


@dataclass
class ZigbeeMsg:
    cluster_id: int
    cmd_id: int
    frame_type: int = FT_CLUSTER_SPEC
    src_ep: int = 1
    dst_ep: int = 1
    profile_id: int = 0x0104        # HA Profile
    manuf_spec: int = 0
    direction: int = 0              # 0 = Client->Server, 1 = Server->Client
    def_resp: int = 0               # 0 = enable default rsp, 1 = disable
    manuf_code: int = 0x0000
    tsn: int = 1
    payload: bytes = b""

    def pack(self) -> bytes:
        if len(self.payload) > ZIGBEE_MAX_PAYLOAD:
            raise ValueError(f"Payload {len(self.payload)} B > {ZIGBEE_MAX_PAYLOAD} B")
        fc = (
            (self.frame_type & 0x03)
            | ((self.manuf_spec & 0x01) << 2)
            | ((self.direction & 0x01) << 3)
            | ((self.def_resp & 0x01) << 4)
        )
        header = struct.pack(
            "<BBHHBHBBH",
            self.src_ep,
            self.dst_ep,
            self.cluster_id,
            self.profile_id,
            fc,
            self.manuf_code,
            self.tsn,
            self.cmd_id,
            len(self.payload),
        )
        return header + self.payload


# --- PRESETY TESTOWE ---
PRESETS: dict[str, ZigbeeMsg] = {
    "on": ZigbeeMsg(cluster_id=0x0006, cmd_id=0x01, frame_type=FT_CLUSTER_SPEC),
    "off": ZigbeeMsg(cluster_id=0x0006, cmd_id=0x00, frame_type=FT_CLUSTER_SPEC),
    "toggle": ZigbeeMsg(cluster_id=0x0006, cmd_id=0x02, frame_type=FT_CLUSTER_SPEC),
    "identify": ZigbeeMsg(
        cluster_id=0x0003, cmd_id=0x00, frame_type=FT_CLUSTER_SPEC,
        payload=struct.pack("<H", 10),
    ),
    # Jasność (Cluster 0x0008, Cmd 0x04 - Move to Level with On/Off)
    "level_25": ZigbeeMsg(cluster_id=0x0008, cmd_id=0x04, payload=pack_level(64)),
    "level_50": ZigbeeMsg(cluster_id=0x0008, cmd_id=0x04, payload=pack_level(127)),
    "level_100": ZigbeeMsg(cluster_id=0x0008, cmd_id=0x04, payload=pack_level(254)),
    # Temperatura bieli CCT (Cluster 0x0300, Cmd 0x0A - Move to Color Temperature)
    "temp_warm": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x0A, payload=pack_color_temp(2700)),
    "temp_neutral": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x0A, payload=pack_color_temp(4000)),
    "temp_cold": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x0A, payload=pack_color_temp(6500)),
    # Barwa RGB (Cluster 0x0300, Cmd 0x06 - Move to Hue and Saturation)
    "rgb_red": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x06, payload=pack_color_rgb(255, 0, 0)),
    "rgb_green": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x06, payload=pack_color_rgb(0, 255, 0)),
    "rgb_blue": ZigbeeMsg(cluster_id=0x0300, cmd_id=0x06, payload=pack_color_rgb(0, 0, 255)),
    # Configure Reporting (24 B / rekord)
    "report_onoff": ZigbeeMsg(
        cluster_id=0x0006, cmd_id=CMD_CONFIGURE_REPORTING, frame_type=FT_COMMON,
        payload=pack_config_report_record(
            attr_id=0x0000, attr_type=0x10, min_interval=0, max_interval=300
        ),
    ),
    "report_temp": ZigbeeMsg(
        cluster_id=0x0402, cmd_id=CMD_CONFIGURE_REPORTING, frame_type=FT_COMMON,
        payload=pack_config_report_record(
            attr_id=0x0000, attr_type=0x29, min_interval=5, max_interval=60,
            reportable_change=50, signed=True
        ),
    ),
    "report_multi": ZigbeeMsg(
        cluster_id=0x0001, cmd_id=CMD_CONFIGURE_REPORTING, frame_type=FT_COMMON,
        payload=(
            pack_config_report_record(attr_id=0x0020, attr_type=0x20, min_interval=60, max_interval=3600, reportable_change=1)
            + pack_config_report_record(attr_id=0x0021, attr_type=0x20, min_interval=60, max_interval=3600, reportable_change=2)
        ),
    ),
}


def send_frame(ipv6_addr: str, scope: str | None, msg: ZigbeeMsg, port: int = WIFI_RAW_PORT) -> None:
    target = f"{ipv6_addr}%{scope}" if scope and "%" not in ipv6_addr else ipv6_addr
    data = msg.pack()

    addrinfo = socket.getaddrinfo(target, port, socket.AF_INET6, socket.SOCK_DGRAM)[0]
    with socket.socket(addrinfo[0], addrinfo[1], addrinfo[2]) as sock:
        sock.sendto(data, addrinfo[4])

    print(f"TX -> [{target}]:{port} | {len(data)} B (payload: {len(msg.payload)} B)")
    print(f"HEX: {data.hex(' ')}")


def main() -> None:
    p = argparse.ArgumentParser(description="Tester ramek UDP RAW dla bramki Zigbee-IPv6")
    addr_grp = p.add_mutually_exclusive_group(required=True)
    addr_grp.add_argument("--ip6", help="Docelowy adres IPv6 urządzenia (np. fe80::...)")
    addr_grp.add_argument("--ieee", help="Adres IEEE urządzenia (np. a4:c1:38:12:34:56:78:9a)")
    p.add_argument("--scope", help="ID lub nazwa interfejsu Wi-Fi dla fe80::")
    p.add_argument("--preset", choices=PRESETS.keys(), default="toggle", help="Gotowy szablon ramki")
    p.add_argument("--port", type=int, default=WIFI_RAW_PORT)

    # Szybkie sterowanie światłem (nadpisuje preset)
    p.add_argument("--level", type=int, help="Jasność 0..254 (wysyła 0x0008/0x04)")
    p.add_argument("--kelvin", type=int, help="Temperatura bieli 2000..6500 K (wysyła 0x0300/0x0A)")
    p.add_argument("--rgb", help="Kolor RGB jako 'R,G,B', np. '255,128,0' (wysyła 0x0300/0x06)")
    p.add_argument("--transition", type=int, default=10, help="Czas przejścia w 0.1 s (domyślnie 10 = 1 s)")

    # Ręczne nadpisanie pól ramki
    p.add_argument("--dst-ep", type=int)
    p.add_argument("--cluster", type=lambda x: int(x, 0))
    p.add_argument("--cmd", type=lambda x: int(x, 0))
    p.add_argument("--tsn", type=int)
    p.add_argument("--payload-hex", help="Surowy payload w hex (np. '0a00')")

    args = p.parse_args()
    ip6 = args.ip6 if args.ip6 else ieee_to_ipv6(args.ieee)

    if args.level is not None:
        msg = ZigbeeMsg(cluster_id=0x0008, cmd_id=0x04, payload=pack_level(args.level, args.transition))
    elif args.kelvin is not None:
        msg = ZigbeeMsg(cluster_id=0x0300, cmd_id=0x0A, payload=pack_color_temp(args.kelvin, args.transition))
    elif args.rgb is not None:
        r, g, b = (int(v) for v in args.rgb.split(","))
        msg = ZigbeeMsg(cluster_id=0x0300, cmd_id=0x06, payload=pack_color_rgb(r, g, b, args.transition))
    else:
        msg = PRESETS[args.preset]

    if args.dst_ep is not None:
        msg.dst_ep = args.dst_ep
    if args.cluster is not None:
        msg.cluster_id = args.cluster
    if args.cmd is not None:
        msg.cmd_id = args.cmd
    if args.tsn is not None:
        msg.tsn = args.tsn
    if args.payload_hex is not None:
        msg.payload = bytes.fromhex(args.payload_hex)

    send_frame(ip6, args.scope, msg, args.port)


if __name__ == "__main__":
    main()