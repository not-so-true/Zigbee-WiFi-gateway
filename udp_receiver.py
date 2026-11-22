import socket
import struct

PORT = 3636
USE_IPV6 = True

# zigbee_msg_t (packed, 13 B nagłówka):
# src_ep(B), dst_ep(B), cluster_id(H), profile_id(H), fc(B), manuf_code(H), tsn(B), cmd_id(B), length(H)
HEADER_FORMAT = "<BBHHBHBBH"
HEADER_SIZE = struct.calcsize(HEADER_FORMAT)  # 13 bajtów


def main() -> None:
    family = socket.AF_INET6 if USE_IPV6 else socket.AF_INET
    bind_addr = "::" if USE_IPV6 else "0.0.0.0"

    with socket.socket(family, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.settimeout(0.5)  # pozwala na natychmiastową obsługę Ctrl+C pod Windows
        sock.bind((bind_addr, PORT))

        print(f"[*] Nasłuchiwanie UDP na porcie {PORT} ({'IPv6' if USE_IPV6 else 'IPv4'})... [Ctrl+C aby zamknąć]")

        while True:
            try:
                data, addr = sock.recvfrom(512)
            except TimeoutError:
                continue

            if len(data) < HEADER_SIZE:
                print(f"[!] Odebrano za krótki pakiet ({len(data)} B) od {addr}")
                continue

            src_ep, dst_ep, cluster_id, profile_id, fc, manuf_code, tsn, cmd_id, length = struct.unpack(
                HEADER_FORMAT, data[:HEADER_SIZE]
            )

            frame_type = fc & 0x03
            manuf_spec = (fc >> 2) & 0x01
            direction = (fc >> 3) & 0x01
            def_resp = (fc >> 4) & 0x01

            payload = data[HEADER_SIZE : HEADER_SIZE + length]

            print("-" * 50)
            print(f"Nadawca IP:      {addr[0]}")
            print(f"Profile ID:      0x{profile_id:04X} | Cluster ID: 0x{cluster_id:04X}")
            print(f"Endpoints:       Src EP: {src_ep} -> Dst EP: {dst_ep}")
            print(f"FC:              type={frame_type} manuf={manuf_spec} dir={direction} dis_def_rsp={def_resp} | Manuf: 0x{manuf_code:04X}")
            print(f"TSN:             0x{tsn:02X} | Cmd ID: 0x{cmd_id:02X}")
            print(f"Payload ({length} B): {payload.hex(' ')}")
            print("-" * 50)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[*] Zakończono nasłuch.")