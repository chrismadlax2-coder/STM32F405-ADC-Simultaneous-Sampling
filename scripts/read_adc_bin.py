"""Read and inspect a 3-channel STM32F405 simultaneous ADC binary file (.bin)."""
import struct
import sys
from pathlib import Path

HEADER_SIZE = 1024


def main() -> None:
    if len(sys.argv) < 2:
        print("Usage: python scripts/read_adc_bin.py <path_to_adc_0001.bin>")
        sys.exit(1)

    path = Path(sys.argv[1])
    raw = path.read_bytes()
    if len(raw) < HEADER_SIZE:
        raise ValueError(f"File too small ({len(raw)} bytes < {HEADER_SIZE} bytes header)")

    header_text = raw[:HEADER_SIZE].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    payload = raw[HEADER_SIZE:]
    num_frames = len(payload) // 12

    print("=== 1KB HEADER ===")
    print(header_text.strip())
    print(f"\n=== PAYLOAD ({len(payload)} bytes = {num_frames} frames, unit: V) ===")

    preview = min(num_frames, 10)
    for i in range(preview):
        v1, v2, v3 = struct.unpack_from("<3f", payload, i * 12)
        print(f"  Frame {i:5d}: CH1(PA0)={v1:.4f} V | CH2(PA1)={v2:.4f} V | CH3(PA2)={v3:.4f} V")

    if num_frames > preview:
        print(f"  ... ({num_frames - preview} more frames) ...")
        v1, v2, v3 = struct.unpack_from("<3f", payload, (num_frames - 1) * 12)
        print(f"  Frame {num_frames - 1:5d}: CH1(PA0)={v1:.4f} V | CH2(PA1)={v2:.4f} V | CH3(PA2)={v3:.4f} V")


if __name__ == "__main__":
    main()
