"""Read and inspect a 3-channel STM32F405 simultaneous ADC binary file (.bin, V1 FLOAT32_LE or V2 UINT16_LE)."""
import struct
import sys
from pathlib import Path

HEADER_SIZE = 1024


def unpack_frame(payload: bytes, idx: int, is_u16: bool, scale: float) -> tuple[float, float, float]:
    if is_u16:
        r1, r2, r3 = struct.unpack_from("<3H", payload, idx * 6)
        return (r1 & 0x0FFF) * scale, (r2 & 0x0FFF) * scale, (r3 & 0x0FFF) * scale
    return struct.unpack_from("<3f", payload, idx * 12)


def main() -> None:
    if len(sys.argv) < 2:
        print("Usage: python scripts/read_adc_bin.py <path_to_adc_0001.bin>")
        sys.exit(1)

    path = Path(sys.argv[1])
    raw = path.read_bytes()
    if len(raw) < HEADER_SIZE:
        raise ValueError(f"File too small ({len(raw)} bytes < {HEADER_SIZE} bytes header)")

    header_text = raw[:HEADER_SIZE].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    meta = {}
    for line in header_text.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            meta[k.strip()] = v.strip()

    is_u16 = meta.get("DATA_FORMAT", "FLOAT32_LE").upper() == "UINT16_LE"
    frame_bytes = 6 if is_u16 else 12
    scale = float(meta.get("SCALE_V_PER_LSB", str(3.3 / 4095.0)))

    payload = raw[HEADER_SIZE:]
    num_frames = len(payload) // frame_bytes

    print("=== 1KB HEADER ===")
    print(header_text.strip())
    print(f"\n=== PAYLOAD ({len(payload)} bytes = {num_frames} frames, fmt={'UINT16_LE' if is_u16 else 'FLOAT32_LE'}, unit: V) ===")

    preview = min(num_frames, 10)
    for i in range(preview):
        v1, v2, v3 = unpack_frame(payload, i, is_u16, scale)
        print(f"  Frame {i:5d}: CH1(PA0)={v1:.4f} V | CH2(PA1)={v2:.4f} V | CH3(PA2)={v3:.4f} V")

    if num_frames > preview:
        print(f"  ... ({num_frames - preview} more frames) ...")
        v1, v2, v3 = unpack_frame(payload, num_frames - 1, is_u16, scale)
        print(f"  Frame {num_frames - 1:5d}: CH1(PA0)={v1:.4f} V | CH2(PA1)={v2:.4f} V | CH3(PA2)={v3:.4f} V")


if __name__ == "__main__":
    main()
