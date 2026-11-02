import socket
import struct

PORT = 3636
USE_IPV6 = True  # Zmień na True, jeśli testujesz z adresem IPv6 (np. fd00:: / fe80::)

# Format pierwszych 11 bajtów: < 3x uint16, 4x uint8, 1x uint16
# < : Little-Endian (architektura ESP32-C6)
HEADER_FORMAT = "<HHHBBBBH"
HEADER_SIZE = struct.calcsize(HEADER_FORMAT)  # Dokładnie 11 bajtów

def main():
    family = socket.AF_INET6 if USE_IPV6 else socket.AF_INET
    bind_addr = "::" if USE_IPV6 else "0.0.0.0"

    sock = socket.socket(family, socket.SOCK_DGRAM)
    # Zezwalaj na ponowne użycie adresu i portu
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((bind_addr, PORT))

    print(f"[*] Nasłuchiwanie UDP na porcie {PORT} ({'IPv6' if USE_IPV6 else 'IPv4'})...")

    while True:
        data, addr = sock.recvfrom(512)
        
        if len(data) < HEADER_SIZE:
            print(f"[!] Odebrano za krótki pakiet ({len(data)} B) od {addr}")
            continue

        # Rozpakowanie 11-bajtowego nagłówka
        profile_id, cluster_id, manuf_code, src_ep, dst_ep, tsn, cmd_id, length = struct.unpack(
            HEADER_FORMAT, data[:HEADER_SIZE]
        )

        # Wyciągnięcie payloadu ZCL na podstawie pola length
        payload = data[HEADER_SIZE : HEADER_SIZE + length]

        print("-" * 50)
        print(f"Nadawca IP/Port: {addr[0]}:{addr[1]}")
        print(f"Profile ID:      0x{profile_id:04X}")
        print(f"Cluster ID:      0x{cluster_id:04X}")
        print(f"Manuf Code:      0x{manuf_code:04X}")
        print(f"Endpoints:       Src EP: {src_ep} -> Dst EP: {dst_ep}")
        print(f"TSN:             0x{tsn:02X} | Cmd ID: 0x{cmd_id:02X}")
        print(f"Payload ({length} B):     {payload.hex(' ')}")
        print("-" * 50)

if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[*] Zakończono nasłuch.")