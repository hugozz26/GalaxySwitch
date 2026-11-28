#!/usr/bin/env python3
import struct
import sys
import os

def wrap_kernel(input_path, output_path):
    print(f"[wrap_kernel] Wrapping {input_path} with ARM64 Image Header...")
    with open(input_path, 'rb') as f:
        kernel_data = f.read()

    kernel_size = len(kernel_data)
    total_size = kernel_size + 4096

    # Build 4096-byte (4KB) ARM64 Linux Kernel Image Header
    # Offset 0 (4 bytes):  b 4096 (0x14000400) - branch to real entry (PC + 4096)
    # Offset 4 (4 bytes):  0 (reserved)
    # Offset 8 (8 bytes):  0 (text_offset)
    # Offset 16 (8 bytes): total_size (image_size)
    # Offset 24 (8 bytes): 0x0A (flags: LE, 4K pages, physical placement anywhere)
    # Offset 32 (8 bytes): 0 (reserved)
    # Offset 40 (8 bytes): 0 (reserved)
    # Offset 48 (8 bytes): 0 (reserved)
    # Offset 56 (4 bytes): 0x644d5241 (magic: "ARM\x64")
    # Offset 60 (4 bytes): 0 (reserved)

    header = struct.pack('<IIQQQQQQII',
                         0x14000400, # b 4096
                         0,          # reserved
                         0,          # text_offset
                         total_size, # image_size
                         0x0A,       # flags
                         0,          # res2
                         0,          # res3
                         0,          # res4
                         0x644d5241, # magic: "ARM\x64"
                         0)          # res5

    # Pad header to 4096 bytes
    header += b'\x00' * (4096 - len(header))

    assert len(header) == 4096, f"Header size is {len(header)}, must be 4096!"

    with open(output_path, 'wb') as f:
        f.write(header)
        f.write(kernel_data)

    print(f"[wrap_kernel] Successfully created bootable {output_path} ({total_size} bytes)")

if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <kernel.bin> <output_Image>")
        sys.exit(1)
    wrap_kernel(sys.argv[1], sys.argv[2])
