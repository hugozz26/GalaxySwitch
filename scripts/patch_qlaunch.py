import struct
import lz4.block
import hashlib
import os
import shutil

BASE_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
QL_TID = '0100000000001000'
CONTENTS_DIRS = [
    os.path.join(BASE_DIR, 'out', 'atmosphere', 'contents', QL_TID),
    os.path.join(BASE_DIR, 'out', 'romfs_staging', 'atmosphere', 'contents', QL_TID),
]

def build_pfs0(out_path, files):
    num_files = len(files)
    strtab = b''
    entries = []
    data_offset = 0
    file_data = []
    for name, path in files:
        with open(path, 'rb') as f:
            d = f.read()
        file_data.append(d)
        name_offset = len(strtab)
        strtab += name.encode('utf-8') + b'\0'
        entries.append((data_offset, len(d), name_offset))
        data_offset += len(d)
        
    strtab_pad = (16 - (len(strtab) % 16)) % 16
    strtab += b'\0' * strtab_pad
    
    header = struct.pack('<4sIII', b'PFS0', num_files, len(strtab), 0)
    entry_bytes = b''
    for doff, dsz, noff in entries:
        entry_bytes += struct.pack('<QQII', doff, dsz, noff, 0)
        
    with open(out_path, 'wb') as f:
        f.write(header)
        f.write(entry_bytes)
        f.write(strtab)
        for d in file_data:
            f.write(d)
    print(f'  [+] Packed PFS0 {out_path}: {os.path.getsize(out_path):,} bytes')

def patch_qlaunch():
    print('[*] Patching qlaunch (0100000000001000)...')
    primary_dir = CONTENTS_DIRS[0]
    exefs_dir = os.path.join(primary_dir, 'exefs')
    main_path = os.path.join(exefs_dir, 'main')
    main_orig = os.path.join(exefs_dir, 'main.orig')

    if not os.path.exists(main_orig):
        shutil.copy2(main_path, main_orig)
        print(f'  [+] Created backup {main_orig}')

    with open(main_orig, 'rb') as f:
        nso_data = f.read()

    hdr = bytearray(nso_data[:0x100])
    text_off, text_mem, text_decomp_sz = struct.unpack('<III', hdr[0x10:0x1c])
    ro_off, ro_mem, ro_decomp_sz = struct.unpack('<III', hdr[0x20:0x2c])
    data_off, data_mem, data_decomp_sz = struct.unpack('<III', hdr[0x30:0x3c])
    text_comp_sz, ro_comp_sz, data_comp_sz = struct.unpack('<III', hdr[0x60:0x6c])

    text_comp = nso_data[text_off:text_off+text_comp_sz]
    ro_comp = nso_data[ro_off:ro_off+ro_comp_sz]
    data_comp = nso_data[data_off:data_off+data_comp_sz]

    text_decomp = bytearray(lz4.block.decompress(text_comp, uncompressed_size=text_decomp_sz))
    data_decomp = bytearray(lz4.block.decompress(data_comp, uncompressed_size=data_decomp_sz))

    # Abort gates to nop (guarantee proceeding into 0x2e1078 Main Menu Display Pipeline)
    abort_gates = [
        (0x2e0b04, 0x35002195, 'check 1: CommonStateGetter abort check'),
        (0x2e0ba4, 0x35001de0, 'check 2: SelfController abort check'),
        (0x2e0c54, 0x350019c0, 'check 3: WindowController abort check'),
        (0x2e0ce0, 0x350016c0, 'check 4: ISystemAppletProxy method +120 abort check'),
        (0x2e0d64, 0x35001420, 'check 5: ISystemAppletProxy::GetHomeMenuFunctions abort check'),
        (0x2e0df0, 0x35001140, 'check 6: ISystemAppletProxy::GetGlobalStateGetter abort check'),
        (0x2e0e7c, 0x35000e60, 'check 7: ISystemAppletProxy::GetApplicationCreator abort check'),
        # 0x2e1078 sub-initializer abort checks:
        (0x2e10e8, 0x35001ba0, 'check 8: 0x2e1078 stage 1 abort check'),
        (0x2e1164, 0x35001940, 'check 9: 0x2e1078 stage 2 abort check'),
        (0x2e11e8, 0x350016a0, 'check 10: 0x2e1078 stage 3 abort check'),
        (0x2e1274, 0x350013c0, 'check 11: 0x2e1078 stage 4 abort check'),
        (0x2e1294, 0x350015c0, 'check 12: 0x2e1078 stage 5 abort check'),
        (0x2e1320, 0x35000fe0, 'check 13: 0x2e1078 stage 6 abort check'),
        (0x2e139c, 0x35000dc0, 'check 14: 0x2e1078 stage 7 abort check'),
        (0x2e1420, 0x35000b20, 'check 15: 0x2e1078 stage 8 abort check'),
    ]

    for addr, expected, desc in abort_gates:
        val = struct.unpack_from('<I', text_decomp, addr)[0]
        assert val == expected, f'Unexpected opcode at 0x{addr:x}: 0x{val:08x} (expected 0x{expected:08x})'
        text_decomp[addr:addr+4] = struct.pack('<I', 0xd503201f) # nop
        print(f'  [+] Patched 0x{addr:x} to nop ({desc})')

    # Guard 0x2e1284: if out_ptr [sp] is null, skip deref and branch straight to 0x2e12bc (which sets up x20 mutex)
    orig_2e1284 = struct.unpack_from('<I', text_decomp, 0x2e1284)[0]
    assert orig_2e1284 == 0xf9400008, f'Unexpected opcode at 0x2e1284: 0x{orig_2e1284:08x}'
    text_decomp[0x2e1284:0x2e1288] = struct.pack('<I', 0xb40001c0) # cbz x0, #0x2e12bc
    print('  [+] Patched 0x2e1284 to cbz x0, #0x2e12bc (guard null out_ptr dereference, resume at mutex setup)')

    # Skip pre-flight null checks at 0x5b5a4, branch directly to 0x5b620 (blr x19 -> Home Menu UI runner!)
    orig_5b5a4 = struct.unpack_from('<I', text_decomp, 0x5b5a4)[0]
    assert orig_5b5a4 == 0x940a1417, f'Unexpected opcode at 0x5b5a4: 0x{orig_5b5a4:08x}'
    text_decomp[0x5b5a4:0x5b5a8] = struct.pack('<I', 0x1400001f) # b 0x5b620
    print('  [+] Patched 0x5b5a4 to b 0x5b620 (jump directly to Home Menu UI runner blr x19)')

    # Build #20: nn::time::Initialize at 0xf1a20..0xf1cf8 is left intact so
    # TimeSharedMemory + GetTimeZoneService initialize naturally via SM's time: stub.

    # Stub 0x5a130, 0x5a170, 0x5a1b0 to return immediately (ret) to prevent NULL proxy dereference
    for addr, desc in [
        (0x5a130, '0x5a130 proxy focus setter'),
        (0x5a170, '0x5a170 proxy focus setter'),
        (0x5a1b0, '0x5a1b0 proxy method setter'),
    ]:
        val = struct.unpack_from('<I', text_decomp, addr)[0]
        assert val == 0xd10083ff, f'Unexpected opcode at 0x{addr:x}: 0x{val:08x}'
        text_decomp[addr:addr+4] = struct.pack('<I', 0xd65f03c0) # ret
        print(f'  [+] Patched 0x{addr:x} to ret ({desc})')

    # Keep real nn::fs::QueryMountRomCacheSize (0x223d00) and nn::fs::MountRom (0x223e10)
    # enabled so qlaunch mounts its real retail RomFS (rom:/) served by fs.kip.

    # Stub 0x2285f0 (nn::fs::detail::IsAbortNeeded) to always return w0 = 0 (never abort on any FS error)
    orig_2285f0 = struct.unpack_from('<2I', text_decomp, 0x2285f0)
    assert orig_2285f0 == (0xa9be7bfd, 0xf9000bf3), f'Unexpected opcode at 0x2285f0: {orig_2285f0}'
    text_decomp[0x2285f0:0x2285f8] = struct.pack('<2I',
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x2285f0 (nn::fs::detail::IsAbortNeeded) to return w0=0')

    # Nop 0x20ff38 (tbnz w0, #0, #0x21000c in OpenFile) to guarantee clean error return to caller
    orig_20ff38 = struct.unpack_from('<I', text_decomp, 0x20ff38)[0]
    assert orig_20ff38 == 0x370006a0, f'Unexpected opcode at 0x20ff38: 0x{orig_20ff38:08x}'
    text_decomp[0x20ff38:0x20ff3c] = struct.pack('<I', 0xd503201f) # nop
    print('  [+] Patched 0x20ff38 in OpenFile to nop')

    # Nop 0x20fe24 (tbnz w0, #0, #0x20fe64 in GetEntryType) to guarantee clean error return to caller
    orig_20fe24 = struct.unpack_from('<I', text_decomp, 0x20fe24)[0]
    assert orig_20fe24 == 0x37000200, f'Unexpected opcode at 0x20fe24: 0x{orig_20fe24:08x}'
    text_decomp[0x20fe24:0x20fe28] = struct.pack('<I', 0xd503201f) # nop
    print('  [+] Patched 0x20fe24 in GetEntryType to nop')

    # Stub 0x227340 (nn::fs::MountSystemSaveData) to return rc = 0
    orig_227340 = struct.unpack_from('<2I', text_decomp, 0x227340)
    assert orig_227340 == (0xd10283ff, 0xa9067bfd), f'Unexpected opcode at 0x227340: {orig_227340}'
    text_decomp[0x227340:0x227348] = struct.pack('<2I',
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x227340 (MountSystemSaveData) to return rc=0')

    # Stub 0x225910 (nn::fs::CreateSystemSaveData) to return rc = 0
    orig_225910 = struct.unpack_from('<2I', text_decomp, 0x225910)
    assert orig_225910 == (0x2a0303e7, 0xaa0203e6), f'Unexpected opcode at 0x225910: {orig_225910}'
    text_decomp[0x225910:0x225918] = struct.pack('<2I',
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x225910 (CreateSystemSaveData) to return rc=0')

    # Stub 0x210440 (nn::fs::CommitSaveData) to return rc = 0
    orig_210440 = struct.unpack_from('<2I', text_decomp, 0x210440)
    assert orig_210440 == (0xb0005021, 0x9123f821), f'Unexpected opcode at 0x210440: {orig_210440}'
    text_decomp[0x210440:0x210448] = struct.pack('<2I',
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x210440 (CommitSaveData) to return rc=0')

    # Stub 0x148ea0 to return w0 = 0 (enables direct vi:s + nvnflinger + NVNwindow display pipeline)
    orig_148ea0 = struct.unpack_from('<2I', text_decomp, 0x148ea0)
    assert orig_148ea0 == (0xa9be7bfd, 0xf9000bf3), f'Unexpected opcode at 0x148ea0: {orig_148ea0}'
    text_decomp[0x148ea0:0x148ea8] = struct.pack('<2I',
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x148ea0 to mov w0, wzr; ret (direct vi:s + nvnflinger + NVNwindow pipeline)')

    # Force standalone retail vi:s CreateStrayLayer + GetNativeWindow + nvnWindowInitialize path
    vi_direct_branches = [
        (0x14c0bc, 0xb4000a40, 0x14000052, 'b #0x14c204 in nn::vi::CreateLayer (skip dummy_proxy, use CreateStrayLayer)'),
        (0x3417c0, 0x540001a1, 0x1400000d, 'b #0x3417f4 in GameFrameworkNvn display init (direct vi OpenDefaultDisplay/CreateLayer)'),
        (0x341b9c, 0x540000a1, 0x14000005, 'b #0x341bb0 in GameFrameworkNvn (GetNativeWindow on [x19, #0x1a0])'),
        (0x341f94, 0x54000641, 0x14000032, 'b #0x34205c in GameFrameworkNvn (skip indirect-layer thread)'),
    ]
    for addr, expected, patch_op, desc in vi_direct_branches:
        val = struct.unpack_from('<I', text_decomp, addr)[0]
        assert val == expected, f'Unexpected opcode at 0x{addr:x}: 0x{val:08x} (expected 0x{expected:08x})'
        text_decomp[addr:addr+4] = struct.pack('<I', patch_op)
        print(f'  [+] Patched 0x{addr:x} -> {desc}')

    # Replace 0x2e0840 (GetAppletProxy) with universal self-initializing dummy proxy provider
    # Automatically initializes dummy_obj at unused BSS [0x119e000] and 500-entry dummy_vtable at [0x119e008]
    # Uses [0x119efa8] as initialized_flag so dummy_obj[0] is never overwritten
    # Every method call through any proxy invokes stub_ret_zero (mov w0, #0; ret)
    dummy_proxy_insns = [
        0xd00075e8, # 0x00: adrp x8, #0x119e000
        0xf947d500, # 0x04: ldr x0, [x8, #4008] (offset 0xfa8: initialized_flag)
        0xb5000180, # 0x08: cbnz x0, #0x2e0878
        0xaa0803e0, # 0x0c: mov x0, x8 (&dummy_obj = 0x119e000)
        0x91002109, # 0x10: add x9, x8, #8 (&dummy_vtable = 0x119e008)
        0xf9000009, # 0x14: str x9, [x0] (dummy_obj[0] = &dummy_vtable)
        0x1000014a, # 0x18: adr x10, #0x2e0880 (&stub_ret_zero)
        0x52803e8b, # 0x1c: mov w11, #500 (500 vtable entries = 4000 bytes)
        0xf800852a, # 0x20: str x10, [x9], #8
        0x7100056b, # 0x24: subs w11, w11, #1
        0x54ffffc1, # 0x28: b.ne #0x2e0860
        0xf907d500, # 0x2c: str x0, [x8, #4008] (cache in initialized_flag)
        0xd65f03c0, # 0x30: ret
        0xd503201f, # 0x34: nop
        0xaa0803e0, # 0x38: mov x0, x8 (fast path)
        0xd65f03c0, # 0x3c: ret
        0x52800000, # 0x40: mov w0, wzr (stub_ret_zero)
        0xd65f03c0, # 0x44: ret
    ]
    orig_2e0840 = struct.unpack_from('<18I', text_decomp, 0x2e0840)
    assert orig_2e0840[0] == 0xa9be7bfd and orig_2e0840[3] == 0xb00075e8, f'Unexpected opcode at 0x2e0840: {orig_2e0840}'
    text_decomp[0x2e0840:0x2e0888] = struct.pack('<18I', *dummy_proxy_insns)
    print('  [+] Patched 0x2e0840 to self-initializing dummy proxy provider (500 stubbed vtable methods at 0x119e000)')

    # Route all 10 uninitialized singleton proxy getters directly to 0x2e0840
    singleton_getters = [
        (0x2e05b8, 0x140000a2, 'get_950'),
        (0x2e0600, 0x14000090, 'get_970'),
        (0x2e0648, 0x1400007e, 'get_9b0'),
        (0x2e0690, 0x1400006c, 'get_9d0'),
        (0x2e06d8, 0x1400005a, 'get_9f0'),
        (0x2e0720, 0x14000048, 'get_a30'),
        (0x2e0768, 0x14000036, 'get_af0'),
        (0x2e07b0, 0x14000024, 'get_a50'),
        (0x2e07f8, 0x14000012, 'get_b10'),
        (0x2e0888, 0x17ffffee, 'get_b70'),
    ]
    for addr, branch_op, name in singleton_getters:
        orig_op = struct.unpack_from('<I', text_decomp, addr)[0]
        assert orig_op == 0xa9be7bfd, f'Unexpected opcode at {hex(addr)} ({name}): {hex(orig_op)}'
        text_decomp[addr:addr+4] = struct.pack('<I', branch_op)
        print(f'  [+] Routed {name} ({hex(addr)}) -> b #0x2e0840')

    # Install safe null shader guard at unused padding 0x34a5d8 (cbnz x2, #0x34a5e0; ret)
    orig_34a5d8 = struct.unpack_from('<2I', text_decomp, 0x34a5d8)
    assert orig_34a5d8 == (0, 0), f'Unexpected at 0x34a5d8: {orig_34a5d8}'
    text_decomp[0x34a5d8:0x34a5e0] = struct.pack('<2I',
        0xb5000042, # cbnz x2, #0x34a5e0
        0xd65f03c0  # ret
    )
    print('  [+] Installed null shader guard at 0x34a5d8 (cbnz x2 -> 0x34a5e0; ret)')

    # Patch vtable[0] at 0x10787b0 in .data to route through 0x34a5d8 null guard
    offset_10787b0 = 0x10787b0 - data_mem
    orig_vtable0 = struct.unpack_from('<Q', data_decomp, offset_10787b0)[0]
    assert orig_vtable0 == 0x34a5e0, f'Unexpected vtable[0] at 0x10787b0: 0x{orig_vtable0:08x}'
    struct.pack_into('<Q', data_decomp, offset_10787b0, 0x34a5d8)
    print('  [+] Patched vtable[0] at 0x10787b0 -> 0x34a5d8 (intercept null shader buffer)')

    # Install safe null guard at 0x3d273c for 0x3d2740 (bce44c caller passing null [x19, #0x328])
    orig_3d273c = struct.unpack_from('<I', text_decomp, 0x3d273c)[0]
    assert orig_3d273c == 0, f'Unexpected at 0x3d273c: {hex(orig_3d273c)}'
    text_decomp[0x3d273c:0x3d2740] = struct.pack('<I', 0xb4ffffe0) # cbz x0, #0x3d2738 (ret)
    print('  [+] Installed null guard at 0x3d273c (cbz x0 -> 0x3d2738; ret)')

    orig_bce44c = struct.unpack_from('<I', text_decomp, 0xbce44c)[0]
    assert orig_bce44c == 0x97e010bd, f'Unexpected at 0xbce44c: {hex(orig_bce44c)}'
    text_decomp[0xbce44c:0xbce450] = struct.pack('<I', 0x97e010bc) # bl #0x3d273c
    print('  [+] Rerouted 0xbce44c -> bl #0x3d273c')

    # Install safe null guard at 0x3ededc for 0x3edee0 (in case x1 is null)
    orig_3ededc = struct.unpack_from('<I', text_decomp, 0x3ededc)[0]
    assert orig_3ededc == 0, f'Unexpected at 0x3ededc: {hex(orig_3ededc)}'
    text_decomp[0x3ededc:0x3edee0] = struct.pack('<I', 0xb4ffffa1) # cbz x1, #0x3eded0 (ret)
    print('  [+] Installed null guard at 0x3ededc (cbz x1 -> 0x3eded0; ret)')

    orig_3d2764 = struct.unpack_from('<I', text_decomp, 0x3d2764)[0]
    assert orig_3d2764 == 0x94006ddf, f'Unexpected at 0x3d2764: {hex(orig_3d2764)}'
    text_decomp[0x3d2764:0x3d2768] = struct.pack('<I', 0x94006dde) # bl #0x3ededc
    print('  [+] Rerouted 0x3d2764 -> bl #0x3ededc')

    # Patch 0xfae90 in nn::pl::GetSharedFont (0xfae40) to map our 512 KB pl:u SharedMemory (0x80000)
    # instead of 17 MB (0x1100000), while letting the REAL pl:u shared font loader at 0xfac90 run!
    orig_fae90 = struct.unpack_from('<I', text_decomp, 0xfae90)[0]
    assert orig_fae90 == 0x52a02201, f'Unexpected at 0xfae90: 0x{orig_fae90:08x}'
    text_decomp[0xfae90:0xfae94] = struct.pack('<I', 0x52a00101) # mov w1, #0x80000 (512 KB)
    print('  [+] Patched 0xfae90 (pl:u shared font shmem map size -> 0x80000 / 512 KB; real pl:u enabled)')

    # Force 0xbbacb8 to branch directly to 0xbbacd0 (breaks infinite font polling loop)
    orig_bbacb8 = struct.unpack_from('<I', text_decomp, 0xbbacb8)[0]
    assert orig_bbacb8 == 0x370000c0, f'Unexpected at 0xbbacb8: {hex(orig_bbacb8)}'
    text_decomp[0xbbacb8:0xbbacbc] = struct.pack('<I', 0x14000006) # b #0xbbacd0
    print('  [+] Patched 0xbbacb8 -> b #0xbbacd0 (breaks infinite font load polling loop)')

    # Guard 0x24a370 against buffer size w2 < 0x5000 (allocator overhead is 0x41d0, avoids heap underflow crash)
    orig_24a370 = struct.unpack_from('<12I', text_decomp, 0x24a370)
    assert orig_24a370[0] == 0xa9bd7bfd and orig_24a370[7] == 0xd503201f, f'Unexpected at 0x24a370: {orig_24a370}'
    text_decomp[0x24a370:0x24a3a0] = struct.pack('<12I',
        0x7140145f, # 0x24a370: cmp w2, #5, lsl #12
        0x540003a3, # 0x24a374: b.lo #0x24a3e8
        0xa9bd7bfd, # 0x24a378: stp x29, x30, [sp, #-0x30]!
        0xf9000bf5, # 0x24a37c: str x21, [sp, #0x10]
        0xa9024ff4, # 0x24a380: stp x20, x19, [sp, #0x20]
        0x910003fd, # 0x24a384: mov x29, sp
        0x2a0203f3, # 0x24a388: mov w19, w2
        0xaa0103f4, # 0x24a38c: mov x20, x1
        0xaa0003f5, # 0x24a390: mov x21, x0
        0x10000260, # 0x24a394: adr x0, #0x24a3e0
        0x100002c1, # 0x24a398: adr x1, #0x24a3f0
        0xd503201f  # 0x24a39c: nop
    )
    print('  [+] Installed heap size guard at 0x24a370 (cmp w2, #0x5000; b.lo -> 0x24a3e8)')

    orig_24a3e8 = struct.unpack_from('<2I', text_decomp, 0x24a3e8)
    assert orig_24a3e8 == (0, 0), f'Unexpected at 0x24a3e8: {orig_24a3e8}'
    text_decomp[0x24a3e8:0x24a3f0] = struct.pack('<2I',
        0x52804160, # 0x24a3e8: mov w0, #0x20b (ResultOutOfMemory)
        0xd65f03c0  # 0x24a3ec: ret
    )
    print('  [+] Installed error return at 0x24a3e8 (mov w0, #0x20b; ret)')

    # Keep real FreeType2 / nn::font::ScalableFont / TextureCache active now that pl:u serves real TTF font!
    # Keep ONLY the NULL-node guard at 0x19c0a0 in case any exotic glyph returns NULL.
    orig_19c0a0 = struct.unpack_from('<3I', text_decomp, 0x19c0a0)
    assert orig_19c0a0 == (0x3940e008, 0x321b0108, 0x3900e008), f'Unexpected at 0x19c0a0: {orig_19c0a0}'
    text_decomp[0x19c0a0:0x19c0ac] = struct.pack('<3I',
        0xb4000060, # 0x19c0a0: cbz x0, #0x19c0ac
        0xd503201f, # 0x19c0a4: nop
        0xd503201f  # 0x19c0a8: nop
    )
    print('  [+] Real FreeType2 / TextureCache::FindGlyphNode / GetGlyphMetrics enabled (null guard at 0x19c0a0 kept)')

    # Guard 0x58f00 (nn::am::detail::RegisterLibraryAppletAccessor): when *pOutAccessor ([x19]) is NULL
    # (from dummy proxy 0x2e06d8), populate [x19] with &dummy_obj (0x119e000) via dead abort tail at 0x58ffc
    # and skip the NULL vtable deref at 0x58fa8 (DataAbort_EL0 FAR=0x0 right after [GPU_DRW] #1..#8).
    orig_58f9c = struct.unpack_from('<8I', text_decomp, 0x58f9c)
    assert orig_58f9c == (
        0xf9400260, 0xf90007ff, 0x910023e1, 0xf9400008,
        0xf9401508, 0xd63f0100, 0xb90007e0, 0x35000220,
    ), f'Unexpected opcodes at 0x58f9c: {[hex(x) for x in orig_58f9c]}'
    orig_58ffc = struct.unpack_from('<4I', text_decomp, 0x58ffc)
    assert orig_58ffc == (0x910013e0, 0x9406c658, 0x9406c64f, 0x00000000), (
        f'Unexpected opcodes at 0x58ffc: {[hex(x) for x in orig_58ffc]}'
    )
    text_decomp[0x58f9c:0x58fbc] = struct.pack('<8I',
        0xf9400260, # 0x58f9c: ldr  x0, [x19]
        0xb40002e0, # 0x58fa0: cbz  x0, #0x58ffc
        0xf90007ff, # 0x58fa4: str  xzr, [sp, #8]
        0x910023e1, # 0x58fa8: add  x1, sp, #0x8
        0xf9400008, # 0x58fac: ldr  x8, [x0]
        0xf9401508, # 0x58fb0: ldr  x8, [x8, #40]
        0xd63f0100, # 0x58fb4: blr  x8
        0xd503201f, # 0x58fb8: nop
    )
    text_decomp[0x58ffc:0x5900c] = struct.pack('<4I',
        0xf90007ff, # 0x58ffc: str  xzr, [sp, #8]
        0xb0008a28, # 0x59000: adrp x8, #0x119e000 (&dummy_obj)
        0xf9000268, # 0x59004: str  x8, [x19]
        0x17ffffed, # 0x59008: b    #0x58fbc
    )
    print('  [+] Patched 0x58f9c/0x58ffc (guard NULL accessor in 0x58f00 -> &dummy_obj 0x119e000)')

    # Guard 0x1aee00 (message archive reader) against null archive header (DataAbort_EL0 at 0x1aee2c with FAR=0x6)
    # When [x0, #8] == 0, returns w0 = 0 immediately via clean epilogue at 0x1aefbc
    orig_1aee18 = struct.unpack_from('<13I', text_decomp, 0x1aee18)
    expected_1aee18 = (
        0xf940040a, 0xaa0103f3, 0x2a1f03f4, 0xb9403009,
        0x7100013f, 0x79400d4a, 0xb9400028, 0x1a9f17e9,
        0x5ac0094b, 0x53107d6b, 0x1a8a016a, 0x7100047f,
        0x54000b8b
    )
    assert orig_1aee18 == expected_1aee18, f'Unexpected at 0x1aee18: {orig_1aee18}'
    text_decomp[0x1aee18:0x1aee4c] = struct.pack('<13I',
        0xf940040a, # 0x1aee18: ldr x10, [x0, #8]
        0x2a1f03f4, # 0x1aee1c: mov w20, wzr
        0xb4000cea, # 0x1aee20: cbz x10, #0x1aefbc
        0xaa0103f3, # 0x1aee24: mov x19, x1
        0xb9403009, # 0x1aee28: ldr w9, [x0, #0x30]
        0x79400d4a, # 0x1aee2c: ldrh w10, [x10, #6]
        0xb9400028, # 0x1aee30: ldr w8, [x1]
        0x7100013f, # 0x1aee34: cmp w9, #0
        0x1a9f17e9, # 0x1aee38: cset w9, eq
        0x5ac0054b, # 0x1aee3c: rev16 w11, w10
        0x1a8a016a, # 0x1aee40: csel w10, w11, w10, eq
        0x7100047f, # 0x1aee44: cmp w3, #1
        0x54000b8b  # 0x1aee48: b.lt #0x1aefb8
    )
    print('  [+] Installed null archive header guard at 0x1aee18 (cbz x10 -> 0x1aefbc)')

    # Stub 0xb0f360 (FooterBar::Update) to ret immediately
    # Avoids DataAbort_EL0 at 0xb0f730 where dynamic_cast on missing/dummy T_Key pane dereferences invalid vtable
    orig_b0f360 = struct.unpack_from('<I', text_decomp, 0xb0f360)[0]
    assert orig_b0f360 == 0xd10283ff, f'Unexpected at 0xb0f360: {hex(orig_b0f360)}'
    text_decomp[0xb0f360:0xb0f364] = struct.pack('<I', 0xd65f03c0) # ret
    print('  [+] Patched 0xb0f360 (FooterBar::Update) -> ret')

    # Bypass footer bar update call at 0xbbd480 directly to 0xbbd49c (b #0xbbd49c)
    # Completely avoids the blr x8 at 0xbbd498 entering the footer bar update
    orig_bbd480 = struct.unpack_from('<I', text_decomp, 0xbbd480)[0]
    assert orig_bbd480 == 0xf85083a0, f'Unexpected at 0xbbd480: {hex(orig_bbd480)}'
    text_decomp[0xbbd480:0xbbd484] = struct.pack('<I', 0x14000007) # b #0xbbd49c
    print('  [+] Patched 0xbbd480 -> b #0xbbd49c (bypasses footer bar update invocation)')

    # Keep 0x33efc0 (sead::FileDevice::tryClose) intact so sead::FileDevice::doLoad_ (0x35aba8)
    # returns loaded content:/ .szs layout and shader buffers instead of freeing them.

    # Guard 0x1b57a8 (nn::ui2d::Layout::SetTagProcessor): when m_pRootPane (x20) is NULL,
    # skip the children loop (0x1b5810) and branch directly to the clean epilogue at 0x1b5838.
    orig_1b57a8 = struct.unpack_from('<I', text_decomp, 0x1b57a8)[0]
    assert orig_1b57a8 == 0xb4000354, f'Unexpected opcode at 0x1b57a8: {hex(orig_1b57a8)}'
    text_decomp[0x1b57a8:0x1b57ac] = struct.pack('<I', 0xb4000494) # cbz x20, #0x1b5838
    print('  [+] Patched 0x1b57a8 -> cbz x20, #0x1b5838 (guard null m_pRootPane in SetTagProcessor)')

    # Guard 0x35c390, 0x35c3a0, 0x35c3e0 (ArchiveStream virtual methods) against null underlying archive pointer
    # When ControllerIcon (0x010000000000081e) or other auxiliary archive has no file/data, [x0, #8] is null (0x0).
    # Without these guards, 0x33f7f0 / 0x33fa40 dereferences [x0, #8] at 0x33f808 (DataAbort_EL0 FAR=0x8).
    orig_35c390 = struct.unpack_from('<I', text_decomp, 0x35c390)[0]
    assert orig_35c390 == 0xf9400400, f'Unexpected at 0x35c390: {hex(orig_35c390)}'
    text_decomp[0x35c390:0x35c3a0] = struct.pack('<IIII',
        0xf9400400, # ldr x0, [x0, #8]
        0xb4000040, # cbz x0, #0x35c39c
        0x17ff8d16, # b #0x33f7f0
        0xd65f03c0  # ret (w0 is 0 since x0 == 0)
    )
    print('  [+] Patched 0x35c390 (ArchiveStream::Read) with null archive check -> returns 0 on null')

    orig_35c3a0 = struct.unpack_from('<I', text_decomp, 0x35c3a0)[0]
    assert orig_35c3a0 == 0xf9400400, f'Unexpected at 0x35c3a0: {hex(orig_35c3a0)}'
    text_decomp[0x35c3a0:0x35c3b0] = struct.pack('<IIII',
        0xf9400400, # ldr x0, [x0, #8]
        0xb4000040, # cbz x0, #0x35c3ac
        0x17ff8da6, # b #0x33fa40
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x35c3a0 (ArchiveStream::Peek/Read) with null archive check -> returns 0 on null')

    orig_35c3e0 = struct.unpack_from('<I', text_decomp, 0x35c3e0)[0]
    assert orig_35c3e0 == 0xf9400408, f'Unexpected at 0x35c3e0: {hex(orig_35c3e0)}'
    text_decomp[0x35c3e0:0x35c400] = struct.pack('<IIIIIIII',
        0xf9400408, # ldr x8, [x0, #8]
        0xb40000a8, # cbz x8, #0x35c3f8
        0x52800002, # mov w2, wzr
        0xb9401001, # ldr w1, [x0, #0x10]
        0xaa0803e0, # mov x0, x8
        0x17ff8dbf, # b #0x33faf0
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x35c3e0 (ArchiveStream::Seek/Tell) with null archive check -> returns 0 on null')

    # Neutralize all 55 abort branch gates in BCAT/Settings IPC wrapper module (0x310a00 - 0x311600)
    # Functions that immediately return w0 are patched to mov w0, wzr (0x52800000); others to nop (0xd503201f)
    bcat_abort_branches = [
        (0x310a00, 0x350000a0, 0xd503201f, 'nop'),
        (0x310a34, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310a6c, 0x350000a0, 0xd503201f, 'nop'),
        (0x310aa4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310ad8, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310b0c, 0x350000a0, 0xd503201f, 'nop'),
        (0x310b44, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310b7c, 0x350000a0, 0xd503201f, 'nop'),
        (0x310bb4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310bf4, 0x350000a0, 0xd503201f, 'nop'),
        (0x310c24, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310c54, 0x35000080, 0x52800000, 'mov w0, wzr (0x310c40 abort gate)'),
        (0x310c84, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310cb4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310d0c, 0x350000a8, 0xd503201f, 'nop'),
        (0x310d4c, 0x350000a0, 0xd503201f, 'nop'),
        (0x310d84, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310dbc, 0x350000a0, 0xd503201f, 'nop'),
        (0x310df4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310e24, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310e54, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310e84, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310eb4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310ee4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310f14, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310f44, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310f88, 0x350000a0, 0xd503201f, 'nop'),
        (0x310fc8, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x310ff4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x31102c, 0x350000a0, 0xd503201f, 'nop'),
        (0x31106c, 0x350000a0, 0xd503201f, 'nop'),
        (0x3110a4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3110e8, 0x350000e0, 0xd503201f, 'nop'),
        (0x311124, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311154, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311184, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3111b4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3111ec, 0x350000a0, 0xd503201f, 'nop'),
        (0x311224, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x31125c, 0x350000a0, 0xd503201f, 'nop'),
        (0x311294, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3112c4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3112f4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311324, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311354, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x31138c, 0x350000a0, 0xd503201f, 'nop'),
        (0x3113c4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x3113f4, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311424, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x31145c, 0x350000a0, 0xd503201f, 'nop'),
        (0x31149c, 0x350000a0, 0xd503201f, 'nop'),
        (0x3114dc, 0x350000a0, 0xd503201f, 'nop'),
        (0x311524, 0x350000a0, 0xd503201f, 'nop'),
        (0x311554, 0x35000080, 0x52800000, 'mov w0, wzr'),
        (0x311584, 0x35000080, 0x52800000, 'mov w0, wzr'),
    ]
    for addr, expected, patch_op, desc in bcat_abort_branches:
        val = struct.unpack_from('<I', text_decomp, addr)[0]
        assert val == expected, f'Unexpected opcode at 0x{addr:x}: 0x{val:08x} (expected 0x{expected:08x})'
        text_decomp[addr:addr+4] = struct.pack('<I', patch_op)
    print(f'  [+] Patched all {len(bcat_abort_branches)} abort branches in 0x310c00-0x311600')

    # In 0x1e7ed0 (AttachReadableHandleToSystemEvent), if w1 (readable handle) is 0 (from a stubbed IPC service),
    # set [x19, #0x28] = 0 instead of 2 so WaitSystemEvent/TimedWaitSystemEvent take the 16.77ms sleep gate
    # rather than spinning on svcWaitSynchronization(handle=0) in 0x1ed400.
    orig_1e7ef0 = struct.unpack_from('<8I', text_decomp, 0x1e7ef0)
    assert orig_1e7ef0[0] == 0x52800048 and orig_1e7ef0[1] == 0x3900a268 and orig_1e7ef0[5] == 0x00000000, f'Unexpected opcodes at 0x1e7ef0: {orig_1e7ef0}'
    text_decomp[0x1e7ef0:0x1e7f10] = struct.pack('<8I',
        0x350000a1, # 0x1e7ef0: cbnz w1, #0x1e7f04
        0x3900a27f, # 0x1e7ef4: strb wzr, [x19, #0x28]
        0xf9400bf3, # 0x1e7ef8: ldr x19, [sp, #0x10]
        0xa8c27bfd, # 0x1e7efc: ldp x29, x30, [sp], #0x20
        0xd65f03c0, # 0x1e7f00: ret
        0x52800048, # 0x1e7f04: mov w8, #2
        0x3900a268, # 0x1e7f08: strb w8, [x19, #0x28]
        0x17fffffb, # 0x1e7f0c: b #0x1e7ef8
    )
    print('  [+] Patched 0x1e7ef0..0x1e7f0c to guard w1==0 in AttachReadableHandleToSystemEvent')

    # Neutralize SystemEvent / controller assertion abort gates (0x1e7f10 - 0x1e8088)
    # For WaitSystemEvent (0x1e7f5c) and TimedWaitSystemEvent (0x1e7fbc), sleep 16.77ms via svcSleepThread (#0xb)
    # before returning 0 so NonBlocking sead::DelegateThread workers never spin at 100% CPU when waiting on an uninitialized event.
    ctrl_abort_gates = [
        (0x1e7f30, '0x1e7f10 DestroySystemEvent abort'),
        (0x1e7f8c, '0x1e7f70 TryWaitSystemEvent abort'),
        (0x1e7fec, '0x1e7fd0 SignalSystemEvent abort'),
        (0x1e801c, '0x1e8000 ClearSystemEvent abort'),
    ]
    for addr, desc in ctrl_abort_gates:
        val1, val2 = struct.unpack_from('<II', text_decomp, addr)
        assert val1 == 0xa9bf7bfd and val2 == 0x910003fd, f'Unexpected opcodes at 0x{addr:x} for {desc}: 0x{val1:08x} 0x{val2:08x}'
        text_decomp[addr:addr+8] = struct.pack('<II', 0x52800000, 0xd65f03c0) # mov w0, wzr; ret

    # Zero-initialize MultiWaitHolder on uninitialized SystemEvent (state == 0 at 0x1e8088)
    # and make LinkMultiWaitHolder (0x1e86b0) / UnlinkMultiWaitHolder (0x1e86e0) no-op safely on zeroed holders.
    orig_1e8088 = struct.unpack_from('<4I', text_decomp, 0x1e8088)
    assert orig_1e8088 == (0xa9bf7bfd, 0x910003fd, 0x94008a2c, 0x00000000), f'Unexpected opcodes at 0x1e8088: {[hex(x) for x in orig_1e8088]}'
    text_decomp[0x1e8088:0x1e8098] = struct.pack('<4I',
        0xa9007c1f, # stp xzr, xzr, [x0]
        0xa9017c1f, # stp xzr, xzr, [x0, #16]
        0xa9027c1f, # stp xzr, xzr, [x0, #32]
        0xd65f03c0, # ret
    )
    orig_1e86b0 = struct.unpack_from('<10I', text_decomp, 0x1e86b0)
    assert orig_1e86b0 == (
        0xf8408c28, 0xf8408c09, 0xf9000029, 0xf9000500, 0xf9400009,
        0xf9000521, 0xf9000008, 0xf9001020, 0xd65f03c0, 0x00000000,
    ), f'Unexpected opcodes at 0x1e86b0: {[hex(x) for x in orig_1e86b0]}'
    text_decomp[0x1e86b0:0x1e86d8] = struct.pack('<10I',
        0xf8408c28, # ldr x8, [x1, #8]!
        0xb4000108, # cbz x8, #0x1e86d4
        0xf8408c09, 0xf9000029, 0xf9000500, 0xf9400009,
        0xf9000521, 0xf9000008, 0xf9001020, 0xd65f03c0,
    )
    orig_1e86e0 = struct.unpack_from('<14I', text_decomp, 0x1e86e0)
    assert orig_1e86e0 == (
        0xf9401409, 0x91002008, 0xeb09011f, 0x54000100, 0xa940a40a,
        0xf940012b, 0xf9000549, 0xf940040a, 0xf900012a, 0xf9000568,
        0xf900040b, 0xf900141f, 0xd65f03c0, 0x00000000,
    ), f'Unexpected opcodes at 0x1e86e0: {[hex(x) for x in orig_1e86e0]}'
    text_decomp[0x1e86e0:0x1e8718] = struct.pack('<14I',
        0xf9401409, # ldr x9, [x0, #40]
        0xb4000189, # cbz x9, #0x1e8714
        0x91002008, 0xeb09011f, 0x54000100, 0xa940a40a,
        0xf940012b, 0xf9000549, 0xf940040a, 0xf900012a,
        0xf9000568, 0xf900040b, 0xf900141f, 0xd65f03c0,
    )
    print('  [+] Patched MultiWaitHolder uninit zero-fill (0x1e8088) + Link/Unlink NULL guards (0x1e86b0/0x1e86e0)')

    for addr, desc in [
        (0x1e7f5c, '0x1e7f40 WaitSystemEvent sleep+return gate'),
        (0x1e7fbc, '0x1e7fa0 TimedWaitSystemEvent sleep+return gate'),
    ]:
        val1, val2, val3, val4 = struct.unpack_from('<4I', text_decomp, addr)
        assert val1 == 0xa9bf7bfd and val2 == 0x910003fd and val4 == 0x00000000, f'Unexpected opcodes at 0x{addr:x} for {desc}'
        text_decomp[addr:addr+16] = struct.pack('<4I',
            0x52a02000, # movz w0, #0x100, lsl #16 (16,777,216 ns = 16.77ms)
            0xd4000161, # svc #0xb (svcSleepThread)
            0x52800020, # mov w0, #1 (return true = signaled)
            0xd65f03c0, # ret
        )
    print('  [+] Patched SystemEvent abort gates (0x1e7f10-0x1e8088) with 16.77ms yield on Wait/TimedWait')

    # In 0xbc0900 (DelegateThread callback at prio=35 spawned by 0xbbffc0), nop 0xbc09e4 (cbz x9, #0xbc0a2c)
    # so it always takes the 16.66ms sead::Thread::sleep path (0xbc0a28: b #0x35f6c0).
    orig_bc09e4 = struct.unpack_from('<I', text_decomp, 0xbc09e4)[0]
    assert orig_bc09e4 == 0xb4000249, f'Unexpected opcode at 0xbc09e4: 0x{orig_bc09e4:08x}'
    text_decomp[0xbc09e4:0xbc09e8] = struct.pack('<I', 0xd503201f) # nop
    print('  [+] Patched 0xbc09e4 to nop (force 16.66ms sleep in 0xbc0900 worker thread)')

    # Stub 0xa5090 (sead::AudioSystem::initialize) to ret so AudioManager::initialize (0xbb26e0)
    # sees isInitialized() == 0 at 0xbb2884 and cleanly takes its skip branch (tbz w0, #0, #0xbb2c5c)
    # without blocking on unlaunched audren:u / audout:u services.
    orig_a5090 = struct.unpack_from('<I', text_decomp, 0xa5090)[0]
    assert orig_a5090 == 0x3941e008, f'Unexpected opcode at 0xa5090: 0x{orig_a5090:08x}'
    text_decomp[0xa5090:0xa5094] = struct.pack('<I', 0xd65f03c0) # ret
    print('  [+] Patched 0xa5090 (sead::AudioSystem::initialize) to ret (cleanly skip audren:u/audout:u init)')

    # Boost TaskPrepareThread (id=95) priority in sead::TaskMgr::initialize (0x345a60 -> 0x345d1c)
    # from sead prio 20 (Horizon prio 48) to sead prio 12 (Horizon prio 40) so Core 0 threads at
    # prio 40 (Main thread / id=89) cannot starve TaskPrepareThread while RootTask::prepare_() runs.
    # Also keep 0x3439a4 (b.ne #0x3439b4 in sead::GameFramework::waitForTask_) unpatched so Main
    # sleeps 10ms cleanly until TaskMgr::afterPrepare_() publishes mTaskMgr->mRootTask.
    orig_345d1c = struct.unpack_from('<I', text_decomp, 0x345d1c)[0]
    assert orig_345d1c == 0x1a880124, f'Unexpected opcode at 0x345d1c: 0x{orig_345d1c:08x}'
    text_decomp[0x345d1c:0x345d20] = struct.pack('<I', 0x52800184) # mov w4, #12 (Horizon prio 40)
    print('  [+] Patched 0x345d1c to mov w4, #12 (boost TaskPrepareThread to Horizon prio 40)')

    # Defense-in-depth: make all 20 nn::hid Npad internal query helpers in 0x2355a0..0x236ec0
    # return ResultSuccess (w<reg> = 0) instead of 0x00058aca / 0x00058cca if polled early.
    # (Callers already zero stack output variables with stur wzr, [x29, #-4] before calling.)
    npad_init_count = 0
    npad_add_count = 0
    for a in range(0x2355a0, 0x236ec0, 4):
        w0 = struct.unpack_from('<I', text_decomp, a)[0]
        if (w0 & 0xffffffe0) == 0x52915940:
            w1 = struct.unpack_from('<I', text_decomp, a + 4)[0]
            reg = w0 & 0x1f
            assert w1 == (0x72a000a0 | reg), f'Unexpected movk at 0x{a+4:x}: 0x{w1:08x}'
            struct.pack_into('<II', text_decomp, a, 0x2a1f03e0 | reg, 0xd503201f) # mov w<reg>, wzr; nop
            npad_init_count += 1
        elif (w0 & 0xfffffc00) == 0x11080000:
            reg = w0 & 0x1f
            struct.pack_into('<I', text_decomp, a, 0x2a1f03e0 | reg) # mov w<reg>, wzr
            npad_add_count += 1
    assert npad_init_count == 20 and npad_add_count == 20, (
        f'Unexpected Npad patch counts: init={npad_init_count}, add={npad_add_count}'
    )
    print(f'  [+] Patched {npad_init_count} Npad query helpers in 0x2355a0..0x236ec0 -> ResultSuccess')

    # In 0x235690 (GetJoyHoldType internal), guard x0 == NULL from 0x237040 before ldrb w9, [x0, #0xc],
    # preserve cmp w9, #1; b.ne #0x2356d0, and make 0x2356d0 store 0 into [x19] and return w0 = 0.
    orig_2356a8_block = struct.unpack_from('<6I', text_decomp, 0x2356a8)
    assert orig_2356a8_block == (
        0x39403009, # ldrb w9, [x0, #0xc]
        0x7100053f, # cmp w9, #1
        0x54000101, # b.ne #0x2356d0
        0xaa0003e8, # mov x8, x0
        0x2a1f03e0, # mov w0, wzr
        0xb9400908, # ldr w8, [x8, #8]
    ), f'Unexpected opcodes at 0x2356a8: {[hex(x) for x in orig_2356a8_block]}'
    orig_2356d0_block = struct.unpack_from('<II', text_decomp, 0x2356d0)
    assert orig_2356d0_block == (0x52919940, 0x72a000a0), (
        f'Unexpected opcodes at 0x2356d0: {[hex(x) for x in orig_2356d0_block]}'
    )
    struct.pack_into(
        '<6I', text_decomp, 0x2356a8,
        0xb4000140, # cbz x0, #0x2356d0
        0x39403009, # ldrb w9, [x0, #0xc]
        0x7100053f, # cmp w9, #1
        0x540000e1, # b.ne #0x2356d0
        0xb9400808, # ldr w8, [x0, #8]
        0x2a1f03e0, # mov w0, wzr
    )
    struct.pack_into(
        '<II', text_decomp, 0x2356d0,
        0xb900027f, # str wzr, [x19]
        0x2a1f03e0, # mov w0, wzr
    )
    print('  [+] Patched 0x235690 (GetJoyHoldType internal) NULL guard -> ResultSuccess')

    # Install NULL-pointer guards in sead mutex wrappers:
    # 0x35f0f0 (LockMutex): cbz x0, #0x35f0fc; add x0, x0, #0x20; b #0x1e8780; ret
    # 0x35f100 (TryLockMutex): cbz x0, #0x35f10c; add x0, x0, #0x20; b #0x1e87d0; ret
    # 0x35f110 (UnlockMutex): cbz x0, #0x35f11c; add x0, x0, #0x20; b #0x1e8830; ret
    cbz_x0_imm3 = (0b10110100 << 24) | (3 << 5) | 0 # cbz x0, +12 bytes
    mutex_wrappers = [
        (0x35f0f0, 0x17fa25a3, 0x17fa25a2, '0x35f0f0 LockMutex wrapper'),
        (0x35f100, 0x17fa25b3, 0x17fa25b2, '0x35f100 TryLockMutex wrapper'),
        (0x35f110, 0x17fa25c7, 0x17fa25c6, '0x35f110 UnlockMutex wrapper'),
    ]
    for addr, exp_branch, new_branch, desc in mutex_wrappers:
        val0, val1 = struct.unpack_from('<II', text_decomp, addr)
        assert val0 == 0x91008000 and val1 == exp_branch, f'Unexpected opcodes at 0x{addr:x} ({desc}): 0x{val0:08x} 0x{val1:08x}'
        text_decomp[addr:addr+16] = struct.pack('<4I',
            cbz_x0_imm3, # cbz x0, #addr+12
            0x91008000,  # add x0, x0, #0x20
            new_branch,  # b #target
            0xd65f03c0   # ret
        )
        print(f'  [+] Patched {desc} with NULL check (cbz x0 -> ret)')

    # In 0xbb9300 (qlaunch::GameFramework::procCalc_), install NULL guards for [0x425ac78] (x9)
    # and [0x4254568] (x8) to prevent DataAbort #28 (PC=+0xbb9318, FAR=0x20) when procCalc_ runs
    # before RootTask finishes asynchronous singleton initialization.
    orig_bb9300 = struct.unpack_from('<18I', text_decomp, 0xbb9300)
    assert orig_bb9300[0] == 0xb001b509 and orig_bb9300[4] == 0xf9463d29, f'Unexpected opcodes at 0xbb9300: {orig_bb9300[:4]}'
    cbz_x9_imm4 = (0b10110100 << 24) | (4 << 5) | 9 # cbz x9, #0xbb9328 (+16 bytes)
    cbz_x8_imm5 = (0b10110100 << 24) | (5 << 5) | 8 # cbz x8, #0xbb9344 (+20 bytes)
    text_decomp[0xbb9300:0xbb9348] = struct.pack('<18I',
        0xb001b509, # 0xbb9300: adrp x9, #0x425a000
        0xbd43c000, # 0xbb9304: ldr s0, [x0, #0x3c0]
        0x394ec808, # 0xbb9308: ldrb w8, [x0, #0x3b2]
        0x390ecc08, # 0xbb930c: strb w8, [x0, #0x3b3]
        0xf941dc0a, # 0xbb9310: ldr x10, [x0, #0x3b8]
        0xf9463d29, # 0xbb9314: ldr x9, [x9, #0xc78]
        cbz_x9_imm4,# 0xbb9318: cbz x9, #0xbb9328 (skip uninitialized singleton deref)
        0x39008128, # 0xbb931c: strb w8, [x9, #0x20]
        0xf802412a, # 0xbb9320: stur x10, [x9, #0x24]
        0xbd002d20, # 0xbb9324: str s0, [x9, #0x2c]
        0xf001b4c8, # 0xbb9328: adrp x8, #0x4254000
        0xf942b508, # 0xbb932c: ldr x8, [x8, #0x568]
        cbz_x8_imm5,# 0xbb9330: cbz x8, #0xbb9344 (skip uninitialized singleton deref)
        0x39179d08, # 0xbb9334: strb w8, [x8, #0x5e7]
        0xf902f50a, # 0xbb9338: str x10, [x8, #0x5e8]
        0xbd05f100, # 0xbb933c: str s0, [x8, #0x5f0]
        0xd503201f, # 0xbb9340: nop
        0x17de250f  # 0xbb9344: b #0x342780
    )
    print('  [+] Patched 0xbb9300..0xbb9348 with NULL guards for [0x425ac78] and [0x4254568]')

    # LibMessageStudio (LMS_*) NULL MSBT/MSBP buffer & empty-string patches (Crash #31: PC=+0x36bb34, FAR=0xc).
    # Because MountRom (rom:/) is stubbed, sead::Message/MessageProject receive a NULL buffer (x1=0).
    orig_36bb34 = struct.unpack_from('<I', text_decomp, 0x36bb34)[0]
    assert orig_36bb34 == 0x39403109, f'Unexpected opcode at 0x36bb34: 0x{orig_36bb34:08x}'
    orig_36bc20 = struct.unpack_from('<8I', text_decomp, 0x36bc20)
    assert orig_36bc20 == (
        0xf9000e7f, 0xb8412108, 0xf9000668, 0xf9400bf3,
        0xa8c27bfd, 0xd65f03c0, 0x00000000, 0x00000000,
    ), f'Unexpected opcodes at 0x36bc20: {[hex(x) for x in orig_36bc20]}'
    struct.pack_into('<I', text_decomp, 0x36bb34, 0x1400003f) # b #0x36bc30
    struct.pack_into(
        '<8I', text_decomp, 0x36bc20,
        0xb8412108, # 0x36bc20: ldur w8, [x8, #0x12]
        0xf9000e7f, # 0x36bc24: str xzr, [x19, #0x18]
        0xf9000668, # 0x36bc28: str x8, [x19, #8]
        0x17fffffa, # 0x36bc2c: b #0x36bc14
        0xf9000a7f, # 0x36bc30: str xzr, [x19, #0x10]
        0xb4ffff88, # 0x36bc34: cbz x8, #0x36bc24
        0x39403109, # 0x36bc38: ldrb w9, [x8, #0xc]
        0x17ffffbf, # 0x36bc3c: b #0x36bb38
    )

    orig_36b7d4 = struct.unpack_from('<I', text_decomp, 0x36b7d4)[0]
    assert orig_36b7d4 == 0x12800000, f'Unexpected opcode at 0x36b7d4: 0x{orig_36b7d4:08x}'
    struct.pack_into('<I', text_decomp, 0x36b7d4, 0x2a1f03e0) # mov w0, wzr

    orig_36be54 = struct.unpack_from('<I', text_decomp, 0x36be54)[0]
    assert orig_36be54 == 0x12800000, f'Unexpected opcode at 0x36be54: 0x{orig_36be54:08x}'
    struct.pack_into('<I', text_decomp, 0x36be54, 0x2a1f03e0) # mov w0, wzr

    # Keep real LibMessageStudio (LMS_GetText / LMS_GetTextByLabel / LMS_GetAttribute / LMS_GetTextIndexByLabel)
    # active now that qlaunch's RomFS (rom:/message/*/qlaunch.msbt.szs) is mounted!
    print('  [+] Patched LibMessageStudio NULL-header guards only (real MSBT strings enabled!)')

    # RootTask::onPrepare_ (0x9c82d0) and RootTask::prepare_ completion (0xbcf27c).
    # Keep RootTask::onPrepare_ running so it registers ResidentWorkHeap, Setting, and creates RootScene
    # (0x9ca708..0x9ca824 -> UI scenes + draw calls), while skipping ONLY the CloudBackupManager (olsc:s /
    # CBM Monitor) initialization sub-block (0x9c8d10..0x9c8f2c -> b #0x9c8f30).
    orig_9c8d10 = struct.unpack_from('<I', text_decomp, 0x9c8d10)[0]
    assert orig_9c8d10 == 0xf94003e8, f'Unexpected opcode at 0x9c8d10: 0x{orig_9c8d10:08x}'
    struct.pack_into('<I', text_decomp, 0x9c8d10, 0x14000088) # b #0x9c8f30 (skip CloudBackupManager olsc:s init)

    orig_bcf27c = struct.unpack_from('<I', text_decomp, 0xbcf27c)[0]
    assert orig_bcf27c == 0x370000a8, f'Unexpected opcode at 0xbcf27c: 0x{orig_bcf27c:08x}'
    struct.pack_into('<I', text_decomp, 0xbcf27c, 0x14000005) # b #0xbcf290 (jump straight to epilogue)
    print('  [+] Patched RootTask::onPrepare_ (0x9c8d10 -> b #0x9c8f30 skip CBM/olsc:s, RootScene enabled) & RootTask::prepare_ (0xbcf27c -> b #0xbcf290)')

    # Stub 0x310cd0 (set:sys cmd 0xB9 called at 0x9c8924 inside RootTask::onPrepare_) so onPrepare_ never aborts/stalls
    orig_310cd0 = struct.unpack_from('<3I', text_decomp, 0x310cd0)
    assert orig_310cd0 == (0xd10083ff, 0xa9017bfd, 0x910043fd), f'Unexpected opcodes at 0x310cd0: {[hex(x) for x in orig_310cd0]}'
    struct.pack_into('<3I', text_decomp, 0x310cd0,
        0xb900001f, # str wzr, [x0]
        0x52800000, # mov w0, wzr
        0xd65f03c0  # ret
    )
    print('  [+] Patched 0x310cd0 (set:sys cmd 0xB9 called at 0x9c8924) -> str wzr, [x0]; mov w0, wzr; ret')

    # Synchronous RootTask creation in sead::TaskMgr::initialize (0x345c1c & 0x345c3c):
    # First publish GameFramework->mTaskMgr ([mFramework, #0x38] = mTaskMgr) before createTaskSync
    # so child tasks created during RootTask::prepare_() see a non-NULL mTaskMgr in TaskMgr::appendToList_.
    # Then replace bl #0x346770 (TaskMgr::createTaskAsync) with bl #0x3462f0 (TaskMgr::createTaskSync) so
    # RootTask::prepare_() and RootTask::enter() run synchronously, populating [0x425ac78], [0x11be040],
    # [0x4254568], and [mTaskMgr, #0x120] before waitForTask_ runs.
    orig_345c1c = struct.unpack_from('<5I', text_decomp, 0x345c1c)
    assert orig_345c1c == (0xf940da60, 0xb4000080, 0x9104a261, 0x94000762, 0x14000005), (
        f'Unexpected opcodes at 0x345c1c: {[hex(x) for x in orig_345c1c]}'
    )
    struct.pack_into('<5I', text_decomp, 0x345c1c,
        0xf9402268, # ldr x8, [x19, #0x40] (mTaskMgr->mFramework)
        0xb4000048, # cbz x8, #0x345c28
        0xf9001d13, # str x19, [x8, #0x38] (GameFramework->mTaskMgr = mTaskMgr)
        0xd503201f, # nop
        0xd503201f, # nop
    )

    orig_345c3c = struct.unpack_from('<I', text_decomp, 0x345c3c)[0]
    assert orig_345c3c == 0x940002cd, f'Unexpected opcode at 0x345c3c: 0x{orig_345c3c:08x}'
    struct.pack_into('<I', text_decomp, 0x345c3c, 0x940001ad) # bl #0x3462f0
    print('  [+] Patched sead::TaskMgr::initialize (0x345c1c -> publish mTaskMgr, 0x345c3c -> bl #0x3462f0 createTaskSync)')

    # qlaunch::GameFramework::calc() & draw() UI activation:
    # 0xbb90fc: cbnz w8, #0xbb918c (0x35000488) -> nop (0xd503201f) so that UI layers 0 & 1 update every frame.
    # 0xbb92b4: cbz w8, #0xbb92bc (0x34000048) -> b #0xbb92bc (0x14000002) so that draw() never early-returns on suspend/sleep flag.
    # 0xbb92dc: b.ne #0xbb92e8 (0x54000061) -> nop (0xd503201f) so that 0x349340 (display list / render submit) is always executed.
    orig_bb90fc = struct.unpack_from('<I', text_decomp, 0xbb90fc)[0]
    assert orig_bb90fc == 0x35000488, f'Unexpected opcode at 0xbb90fc: 0x{orig_bb90fc:08x}'
    struct.pack_into('<I', text_decomp, 0xbb90fc, 0xd503201f) # nop

    orig_bb92b4 = struct.unpack_from('<I', text_decomp, 0xbb92b4)[0]
    assert orig_bb92b4 == 0x34000048, f'Unexpected opcode at 0xbb92b4: 0x{orig_bb92b4:08x}'
    struct.pack_into('<I', text_decomp, 0xbb92b4, 0x14000002) # b #0xbb92bc

    orig_bb92dc = struct.unpack_from('<I', text_decomp, 0xbb92dc)[0]
    assert orig_bb92dc == 0x54000061, f'Unexpected opcode at 0xbb92dc: 0x{orig_bb92dc:08x}'
    struct.pack_into('<I', text_decomp, 0xbb92dc, 0xd503201f) # nop

    # Force [x19, #0x3c4] (mFrameSkip / mIsSleeping) to 0 and neutralise frame skip / sleep gates:
    # 0xbb8fac: ldr w8, [x19, #0x3c8] -> mov w8, wzr (0x52800008)
    # 0xbb8fb8: str w8, [x19, #0x3c4] -> str wzr, [x19, #0x3c4] (0xb903c67f)
    # 0xbb8fc0: cbnz w8, #0xbb905c -> nop (0xd503201f) (never skip first half of calc)
    # 0xbb9054: ldr w8, [x19, #0x3c8] -> mov w8, wzr (0x52800008)
    # 0xbb9058: str w8, [x19, #0x3c4] -> str wzr, [x19, #0x3c4] (0xb903c67f)
    # 0xbb93a4: cbz w8, #0xbb93e4 -> b #0xbb93e4 (0x14000010) (always submit render, never divert to 16.6ms sleep)
    # 0x34248c: b.eq #0x3426ec -> nop (0xd503201f) (never skip present_ in GameFrameworkNX)
    game_framework_gates = [
        (0xbb8fac, 0xb943ca68, 0x52800008, 'mov w8, wzr for sleep request in calc()'),
        (0xbb8fb8, 0xb903c668, 0xb903c67f, 'str wzr, [x19, #0x3c4] in calc()'),
        (0xbb8fc0, 0x350004e8, 0xd503201f, 'nop 0xbb8fc0 cbnz skip'),
        (0xbb9054, 0xb943ca68, 0x52800008, 'mov w8, wzr for sleep request after mutex'),
        (0xbb9058, 0xb903c668, 0xb903c67f, 'str wzr, [x19, #0x3c4] after mutex in calc()'),
        (0xbb93a4, 0x34000208, 0x14000010, 'b #0xbb93e4 (force render submit over sleep)'),
        (0x34248c, 0x54001300, 0xd503201f, 'nop present_ early return in 0x342480'),
    ]
    for addr, expected, patch_op, desc in game_framework_gates:
        val = struct.unpack_from('<I', text_decomp, addr)[0]
        assert val == expected, f'Unexpected opcode at 0x{addr:x}: 0x{val:08x} (expected 0x{expected:08x})'
        text_decomp[addr:addr+4] = struct.pack('<I', patch_op)
    print('  [+] Patched qlaunch GameFramework calc (0xbb90fc -> nop) & draw (0xbb92b4 -> b, 0xbb92dc -> nop)')
    print('  [+] Patched all GameFramework sleep / frame skip gates (0xbb8fac..0x34248c)')

    # NVN GPU Sync Wait (0x380440 & 0x380450):
    # NVN sync wait dispatch entry at 0x380440 branches to 0x380450 (NVNsync::wait).
    # On Tegra, this waits for GPU hardware syncpoints. On SM8250, Tegra syncpoint interrupts are not hardware-fired,
    # causing Thread 87 to spin forever in the wait loop at 0x380680..0x3806ac calling svcWaitSynchronization (#0x18).
    # Stubbing both 0x380440 and 0x380450 to mov w0, wzr; ret allows every frame to complete and present immediately.
    orig_380440 = struct.unpack_from('<I', text_decomp, 0x380440)[0]
    assert orig_380440 == 0x14000004, f'Unexpected opcode at 0x380440: 0x{orig_380440:08x}'
    struct.pack_into('<2I', text_decomp, 0x380440, 0x52800000, 0xd65f03c0) # mov w0, wzr; ret

    orig_380450 = struct.unpack_from('<2I', text_decomp, 0x380450)
    assert orig_380450 == (0xa9ba7bfd, 0xa9016ffc), f'Unexpected opcodes at 0x380450: {[hex(x) for x in orig_380450]}'
    struct.pack_into('<2I', text_decomp, 0x380450, 0x52800000, 0xd65f03c0) # mov w0, wzr; ret
    print('  [+] Patched NVNsync::wait (0x380440 & 0x380450 -> mov w0, wzr; ret)')

    # FocusState_InFocus (0x05a10c):
    # UpdateFocusState (0x05a0e0) calls our dummy ICommonStateGetter::GetCurrentFocusState (vtable[12] -> return 0),
    # leaving focus=0 (OutOfFocus/invalid) in [0x1128000 + 3472], hiding the cyan cursor/footer and blocking HID input.
    # Patch 0x05a10c: ldurb w8, [x29, #-4] (0x385fc3a8) -> mov w8, #1 (0x52800028) = FocusState_InFocus.
    orig_5a10c = struct.unpack_from('<I', text_decomp, 0x05a10c)[0]
    assert orig_5a10c == 0x385fc3a8, f'Unexpected opcode at 0x05a10c: 0x{orig_5a10c:08x}'
    struct.pack_into('<I', text_decomp, 0x05a10c, 0x52800028) # mov w8, #1 (FocusState_InFocus)
    print('  [+] Patched nn::oe::GetCurrentFocusState (0x05a10c -> mov w8, #1 FocusState_InFocus)')

    # AppletMessage_ChangeIntoForeground (0x059c00..0x059c1c):
    # PopNotificationMessage (0x059be0) loops calling our dummy ICommonStateGetter::ReceiveMessage (returns 0),
    # so qlaunch's dispatcher at 0xb5bb80 NEVER receives AppletMessage 1 (ChangeIntoForeground -> Internal Event #2).
    # Patch 0x059c00..0x059c1c to count 120 ticks (~2s after boot) at [0x119e000 + 4080] and emit AppletMessage 1 ONCE!
    orig_59c00 = struct.unpack_from('<2I', text_decomp, 0x059c00)
    assert orig_59c00 == (0x940a1afe, 0xf9400008), f'Unexpected opcodes at 0x059c00: {[hex(x) for x in orig_59c00]}'
    struct.pack_into('<8I', text_decomp, 0x059c00,
        0xb0008a29, # adrp x9, 0x119e000
        0xb94ff128, # ldr  w8, [x9, #4080]
        0x11000508, # add  w8, w8, #1
        0xb90ff128, # str  w8, [x9, #4080]
        0x7101e11f, # cmp  w8, #120
        0x54ffff01, # b.ne 0x59bf4
        0x52800028, # mov  w8, #1 (AppletMessage_ChangeIntoForeground)
        0x1400000d, # b    0x59c50
    )
    print('  [+] Patched PopNotificationMessage (0x059c00 -> emit AppletMessage_ChangeIntoForeground(1) once at ~2s)')

    # Skip StStarter (0x9ef618 in StRoot::enter):
    # StRoot::enter (0x9ef600) checks *(u64 *)(*(u64 *)(0x4254350) + 608) != 0 and enters StStarter (+0xdc0)
    # instead of StSa (+0x5c0). StStarter locks all 3 input systems with "WaitAppletSequence" and waits
    # forever for the first-time setup applet (starter) to finish.
    # Patch 0x9ef618: csel x8, x9, x8, eq (0x9a880128) -> mov x8, x9 (0xaa0903e8) so StRoot always enters StSa (+0x5c0)!
    orig_9ef618 = struct.unpack_from('<I', text_decomp, 0x9ef618)[0]
    assert orig_9ef618 == 0x9a880128, f'Unexpected opcode at 0x9ef618: 0x{orig_9ef618:08x}'
    struct.pack_into('<I', text_decomp, 0x9ef618, 0xaa0903e8) # mov x8, x9 (always StSa +0x5c0)
    print('  [+] Patched StRoot::enter (0x9ef618 -> mov x8, x9: always enter StSa instead of StStarter)')

    # Skip StPrepareStarter (+0x4ac0) & SceneEntrance lock screen in AppletSequenceManager boot (0x9e6e44):
    # At 0x9e6e9c (tbz w26, #0, 0x9e6ebc), when OOBE/provisioning flag w26==0, qlaunch enters StPrepareStarter (+0x4ac0),
    # which launches 0x0100000000001012 (starter) and locks all 3 input systems in StStarter (+0xdc0) forever!
    # Patch 0x9e6e44: tbnz w8, #0, 0x9e6e80 (0x370001e8) -> b 0x9e6e80 (0x1400000f) to boot straight into StSa (+0x5c0) Home Menu!
    orig_9e6e44 = struct.unpack_from('<I', text_decomp, 0x9e6e44)[0]
    assert orig_9e6e44 == 0x370001e8, f'Unexpected opcode at 0x9e6e44: 0x{orig_9e6e44:08x}'
    struct.pack_into('<I', text_decomp, 0x9e6e44, 0x1400000f) # b 0x9e6e80 (direct StSa Home Menu)
    print('  [+] Patched AppletSequenceManager boot (0x9e6e44 -> b 0x9e6e80: skip StPrepareStarter, enter StSa Home Menu)')


    # Recompress text
    print('  [*] Compressing patched .text section...')
    new_text_comp = lz4.block.compress(bytes(text_decomp), store_size=False)
    new_text_hash = hashlib.sha256(text_decomp).digest()

    # Recompress data
    print('  [*] Compressing patched .data section...')
    new_data_comp = lz4.block.compress(bytes(data_decomp), store_size=False)
    new_data_hash = hashlib.sha256(data_decomp).digest()

    new_text_off = 0x104
    new_ro_off = new_text_off + len(new_text_comp)
    new_data_off = new_ro_off + len(ro_comp)

    struct.pack_into('<III', hdr, 0x10, new_text_off, text_mem, text_decomp_sz)
    struct.pack_into('<III', hdr, 0x20, new_ro_off, ro_mem, ro_decomp_sz)
    struct.pack_into('<III', hdr, 0x30, new_data_off, data_mem, data_decomp_sz)
    struct.pack_into('<III', hdr, 0x60, len(new_text_comp), ro_comp_sz, len(new_data_comp))
    hdr[0xa0:0xc0] = new_text_hash
    hdr[0xe0:0x100] = new_data_hash

    new_nso = bytes(hdr) + b'\x00\x00\x00\x00' + new_text_comp + ro_comp + new_data_comp

    for cdir in CONTENTS_DIRS:
        if not os.path.exists(cdir):
            continue
        c_exefs = os.path.join(cdir, 'exefs')
        os.makedirs(c_exefs, exist_ok=True)
        c_main = os.path.join(c_exefs, 'main')
        with open(c_main, 'wb') as f:
            f.write(new_nso)
        print(f'  [+] Wrote patched main NSO to {c_main} ({len(new_nso):,} bytes)')

        c_npdm = os.path.join(c_exefs, 'main.npdm')
        if not os.path.exists(c_npdm):
            orig_npdm = os.path.join(exefs_dir, 'main.npdm')
            shutil.copy2(orig_npdm, c_npdm)

        c_nsp = os.path.join(cdir, 'exefs.nsp')
        files = [('main', c_main), ('main.npdm', c_npdm)]
        build_pfs0(c_nsp, files)

if __name__ == '__main__':
    patch_qlaunch()
