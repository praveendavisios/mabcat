#!/usr/bin/env python3
"""Check that the firmware's frame code (main/mc_proto.c) and the MabixAI server agree byte for byte.

  python3 check_server_compat.py ./test_mc_proto [path/to/aivideo/mabixai/backend/api/protocol.py]

Without the server path, it uses a copy of the server's format: struct "<2sBBII".
"""
import importlib.util
import os
import random
import struct
import subprocess
import sys


def load_server(path):
    if path:
        if not os.path.isfile(path):
            sys.exit(f"server protocol file not found: {path!r} (pass the aivideo folder, quoted if it has spaces)")
        spec = importlib.util.spec_from_file_location("server_protocol", path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod.pack, mod.unpack, f"server code at {path}"
    hdr = struct.Struct("<2sBBII")

    def pack(kind, sid, seq, payload):
        return hdr.pack(b"MC", 1, kind, sid & 0xFFFFFFFF, seq & 0xFFFFFFFF) + payload

    def unpack(frame):
        if len(frame) < hdr.size:
            raise ValueError("short")
        magic, ver, kind, sid, seq = hdr.unpack_from(frame)
        if magic != b"MC" or ver != 1:
            raise ValueError("bad magic/version")
        return kind, sid, seq, frame[hdr.size:]

    return pack, unpack, 'built-in copy of struct "<2sBBII"'


def run(exe, *args):
    return subprocess.run([exe, *args], check=True, capture_output=True, text=True).stdout.strip()


def main():
    exe = sys.argv[1]
    pack, unpack, source = load_server(sys.argv[2] if len(sys.argv) > 2 else None)
    rng = random.Random(1)
    cases = [(1, 1, 0, b""), (2, 7, 42, b"\x01\x02"), (1, 0xFFFFFFFF, 0xFFFFFFFF, b"\x00" * 3200)]
    cases += [(rng.choice([1, 2]), rng.getrandbits(32), rng.getrandbits(32), rng.randbytes(rng.randint(0, 64)))
              for _ in range(200)]
    for kind, sid, seq, payload in cases:
        # firmware -> server (microphone frames)
        fw = bytes.fromhex(run(exe, "pack", str(kind), str(sid), str(seq), payload.hex()))
        assert fw == pack(kind, sid, seq, payload), (kind, sid, seq)
        assert unpack(fw) == (kind, sid, seq, payload)
        # server -> firmware (TTS frames)
        got = run(exe, "parse", pack(kind, sid, seq, payload).hex()).split(" ")
        assert [int(got[0]), int(got[1]), int(got[2])] == [kind, sid, seq], got
        assert bytes.fromhex(got[3] if len(got) > 3 else "") == payload
    # frames both sides must reject
    for bad in [b"MC\x01", b"XC\x01\x02" + bytes(8), b"MC\x02\x02" + bytes(8)]:
        assert run(exe, "parse", bad.hex()) == "invalid"
        try:
            unpack(bad)
            raise AssertionError("server accepted a bad frame")
        except ValueError:
            pass
    print(f"mc_proto matches the server format ({len(cases)} frames, {source})")


if __name__ == "__main__":
    main()
