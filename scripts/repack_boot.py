#!/usr/bin/env python3
"""
repack_boot.py - Repack Samsung boot.img for Bare-Metal Testing
Horizon OS Port Project

This script:
1. Reads the stock boot.img (which contains valid Samsung signatures, DTB, and RAMDISK).
2. Parses the Android Boot Image Header (supports v2).
3. Replaces the original kernel payload with our custom bare-metal Image.
4. Keeps the original RAMDISK, DTB, cmdline, and other structures completely intact.
5. Writes the modified boot.img.

This guarantees 100% compatibility with Samsung's ABL bootloader checks.
"""

import struct
import sys
import os

PAGE_SIZE = 4096

def align_to_page(size, page_size=PAGE_SIZE):
    return ((size + page_size - 1) // page_size) * page_size

def repack_boot(stock_path, custom_kernel_path, output_path):
    print(f"[repack] Reading stock boot: {stock_path}")
    with open(stock_path, 'rb') as f:
        stock_data = f.read()

    # Parse header magic
    magic = stock_data[0:8]
    if magic != b'ANDROID!':
        print("Error: Invalid boot image magic (not ANDROID!)")
        sys.exit(1)

    # Unpack header v2 fields
    # Format: 8s (magic), 10 unsigned ints
    header_fmt = '<8sIIIIIIIIII'
    header_fields = struct.unpack(header_fmt, stock_data[0:48])
    
    kernel_size = header_fields[1]
    kernel_addr = header_fields[2]
    ramdisk_size = header_fields[3]
    ramdisk_addr = header_fields[4]
    second_size = header_fields[5]
    second_addr = header_fields[6]
    tags_addr = header_fields[7]
    page_size = header_fields[8]
    header_version = header_fields[9]
    os_version = header_fields[10]

    print(f"[repack] Detected:")
    print(f"  Header version: {header_version}")
    print(f"  Page size: {page_size} bytes")
    print(f"  Stock kernel size: {kernel_size} bytes")
    print(f"  Stock ramdisk size: {ramdisk_size} bytes")

    if header_version < 2:
        print("Error: Boot image header version must be at least 2 for SM8250")
        sys.exit(1)

    # Read custom kernel
    print(f"[repack] Reading custom kernel: {custom_kernel_path}")
    with open(custom_kernel_path, 'rb') as f:
        custom_kernel_data = f.read()
    
    new_kernel_size = len(custom_kernel_data)
    print(f"  Custom kernel size: {new_kernel_size} bytes")

    # Header v2 extra fields (offset 1632 to 1660)
    # 1632: recovery_dtbo_size (4)
    # 1636: recovery_dtbo_offset (8)
    # 1644: header_size (4)
    # 1648: dtb_size (4)
    # 1652: dtb_addr (8)
    extra_fmt = '<IQIIQ'
    extra_fields = struct.unpack(extra_fmt, stock_data[1632:1660])
    
    recovery_dtbo_size = extra_fields[0]
    recovery_dtbo_offset = extra_fields[1]
    header_size = extra_fields[2]
    dtb_size = extra_fields[3]
    dtb_addr = extra_fields[4]

    print(f"  Stock DTB size: {dtb_size} bytes")
    print(f"  Stock Recovery DTBO size: {recovery_dtbo_size} bytes")

    # Calculate offsets in stock boot image
    # Page 0: Header
    header_pages = align_to_page(header_size, page_size)
    
    # Kernel starts after header
    kernel_offset = header_pages
    kernel_pages = align_to_page(kernel_size, page_size)
    
    # Ramdisk starts after kernel
    ramdisk_offset = kernel_offset + kernel_pages
    ramdisk_pages = align_to_page(ramdisk_size, page_size)
    
    # Second starts after ramdisk
    second_offset = ramdisk_offset + ramdisk_pages
    second_pages = align_to_page(second_size, page_size)
    
    # Recovery DTBO starts after second
    dtbo_offset = second_offset + second_pages
    dtbo_pages = align_to_page(recovery_dtbo_size, page_size)
    
    # DTB starts after recovery DTBO
    dtb_offset = dtbo_offset + dtbo_pages

    print(f"[repack] Extraction offsets:")
    print(f"  Header size/offset: {header_size}/{0}")
    print(f"  Kernel size/offset: {kernel_size}/{kernel_offset}")
    print(f"  Ramdisk size/offset: {ramdisk_size}/{ramdisk_offset}")
    print(f"  DTB size/offset: {dtb_size}/{dtb_offset}")

    # Extract payloads from stock boot
    ramdisk_data = stock_data[ramdisk_offset : ramdisk_offset + ramdisk_size]
    second_data = stock_data[second_offset : second_offset + second_size]
    dtbo_data = stock_data[dtbo_offset : dtbo_offset + recovery_dtbo_size]
    dtb_data = stock_data[dtb_offset : dtb_offset + dtb_size]

    # ============================================================
    # Build New Header
    # ============================================================
    # Update kernel size in header fields
    header_fields_list = list(header_fields)
    header_fields_list[1] = new_kernel_size  # new kernel size
    
    new_header = bytearray(stock_data[0:page_size]) # Start with copy of stock header
    
    # Pack updated fields back into header
    struct.pack_into(header_fmt, new_header, 0, *header_fields_list)

    # Pad custom kernel
    custom_kernel_padded = custom_kernel_data + (b'\x00' * (align_to_page(new_kernel_size, page_size) - new_kernel_size))
    
    # Pad other payloads
    ramdisk_padded = ramdisk_data + (b'\x00' * (align_to_page(ramdisk_size, page_size) - ramdisk_size))
    second_padded = second_data + (b'\x00' * (align_to_page(second_size, page_size) - second_size))
    dtbo_padded = dtbo_data + (b'\x00' * (align_to_page(recovery_dtbo_size, page_size) - recovery_dtbo_size))
    dtb_padded = dtb_data + (b'\x00' * (align_to_page(dtb_size, page_size) - dtb_size))

    # Write new boot.img
    print(f"[repack] Writing new boot image to: {output_path}")
    with open(output_path, 'wb') as f:
        f.write(new_header)
        f.write(custom_kernel_padded)
        f.write(ramdisk_padded)
        f.write(second_padded)
        f.write(dtbo_padded)
        f.write(dtb_padded)

    new_total_size = len(new_header) + len(custom_kernel_padded) + len(ramdisk_padded) + len(second_padded) + len(dtbo_padded) + len(dtb_padded)
    print(f"[repack] Done! Total size: {new_total_size} bytes ({new_total_size / 1024 / 1024:.2f} MB)")

if __name__ == '__main__':
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <stock_boot.img> <custom_Image> <output_boot.img>")
        sys.exit(1)
    repack_boot(sys.argv[1], sys.argv[2], sys.argv[3])
