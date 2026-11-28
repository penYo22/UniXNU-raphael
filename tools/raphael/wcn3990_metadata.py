"""WCN3990 SNOC firmware API description; the DSP loads the actual firmware."""
import argparse
from pathlib import Path
import struct


def firmware_api5():
    def ie(kind, payload):
        return struct.pack('<II', kind, len(payload)) + payload + bytes(-len(payload) % 4)

    # Raphael bring-up's TLV WMI, TLV HTT and externally loaded (NON_BMI) firmware.
    return (b'QCA-ATH10K\0'.ljust(12, b'\0')
            + ie(1, struct.pack('<I', 0x5bbee4a4))
            + ie(2, bytes.fromhex('40 00 0c'))
            + ie(5, struct.pack('<I', 4))
            + ie(6, struct.pack('<I', 3)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    with parser.parse_args().output.open('xb') as dest:
        dest.write(firmware_api5())
