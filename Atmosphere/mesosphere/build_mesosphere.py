#!/usr/bin/env python
import sys, os
from struct import pack as pk, unpack as up

def atmosphere_target_firmware(major, minor, micro, rev = 0):
    return (major << 24) | (minor << 16) | (micro << 8) | rev

def align_up(val, algn):
    val += algn - 1
    return val - (val % algn)

def main(argc, argv):
    if argc < 4:
        print('Usage: %s kernel_ldr.bin kernel.bin output.bin [initial_process.kip ...]' % argv[0])
        return 1
    with open(argv[1], 'rb') as f:
        kernel_ldr = f.read()
    with open(argv[2], 'rb') as f:
        kernel = f.read()

    # Read layout from kernel.elf and inject it into kernel_ldr
    kernel_elf_path = argv[2].replace('.bin', '.elf')
    print(f"[build_mesosphere] Parsing {kernel_elf_path} to extract KernelLayout...")
    try:
        with open(kernel_elf_path, 'rb') as elf_f:
            elf = elf_f.read()
        
        assert elf[:4] == b'\x7fELF'
        e_shoff = up('<Q', elf[40:48])[0]
        e_shentsize = up('<H', elf[58:60])[0]
        e_shnum = up('<H', elf[60:62])[0]
        e_shstrndx = up('<H', elf[62:64])[0]
        
        shstr_sh = elf[e_shoff + e_shstrndx * e_shentsize : e_shoff + (e_shstrndx + 1) * e_shentsize]
        shstr_offset, shstr_size = up('<QQ', shstr_sh[24:40])
        shstrtab = elf[shstr_offset : shstr_offset + shstr_size]
        
        sections = {}
        symtab_offset, symtab_size, symtab_entsize = 0, 0, 0
        strtab_offset, strtab_size = 0, 0
        
        for i in range(e_shnum):
            sh = elf[e_shoff + i * e_shentsize : e_shoff + (i + 1) * e_shentsize]
            sh_name_offset = up('<I', sh[:4])[0]
            name = shstrtab[sh_name_offset:].split(b'\x00')[0].decode('utf-8')
            sh_addr, sh_offset, sh_size = up('<QQQ', sh[16:40])
            sections[name] = (sh_addr, sh_size)
            
            if name == '.symtab':
                symtab_offset, symtab_size = up('<QQ', sh[24:40])
                symtab_entsize = up('<Q', sh[56:64])[0]
            elif name == '.strtab':
                strtab_offset, strtab_size = up('<QQ', sh[24:40])
                
        sysreg_offset = 0
        if symtab_offset and strtab_offset:
            strtab = elf[strtab_offset : strtab_offset + strtab_size]
            num_symbols = symtab_size // symtab_entsize
            for i in range(num_symbols):
                sym = elf[symtab_offset + i * symtab_entsize : symtab_offset + (i + 1) * symtab_entsize]
                st_name = up('<I', sym[:4])[0]
                st_value = up('<Q', sym[8:16])[0]
                sym_name = strtab[st_name:].split(b'\x00')[0].decode('utf-8')
                if sym_name == '__sysreg_constant_ttbr0_el1':
                    sysreg_offset = st_value
                    break
        
        print(f"[build_mesosphere] All Sections: {sections}")
        rx_offset = 0
        rx_end_offset = align_up(sections['.vectors'][0] + sections['.vectors'][1], 0x1000)
        ro_offset = rx_end_offset
        ro_end_offset = align_up(sections['.data'][0], 0x1000)
        rw_offset = ro_end_offset
        rw_end_offset = align_up(sections['.bss'][0], 0x1000)
        bss_offset = rw_end_offset
        bss_end_offset = align_up(sections['.bss'][0] + sections['.bss'][1], 0x1000)
        resource_offset = bss_end_offset
        dynamic_offset = sections['.dynamic'][0]
        init_array_offset = sections['.init_array'][0]
        init_array_end_offset = sections['.init_array'][0] + sections['.init_array'][1]
        
        print(f"[build_mesosphere] Layout: rx={hex(rx_offset)}..{hex(rx_end_offset)}, ro={hex(ro_offset)}..{hex(ro_end_offset)}, rw={hex(rw_offset)}..{hex(rw_end_offset)}, bss={hex(bss_offset)}..{hex(bss_end_offset)}")
        print(f"[build_mesosphere] Found sysreg_offset={hex(sysreg_offset)}")
        print(f"[build_mesosphere] Found bss_end_offset={hex(bss_end_offset)}")
        
        layout_bytes = pk('<13I', rx_offset, rx_end_offset, ro_offset, ro_end_offset,
                          rw_offset, rw_end_offset, bss_offset, bss_end_offset,
                          resource_offset, dynamic_offset, init_array_offset,
                          init_array_end_offset, sysreg_offset)
                          
        lyt_offset = kernel_ldr.find(b'LYT1')
        if lyt_offset != -1:
            print(f"[build_mesosphere] Found LYT1 magic at offset {hex(lyt_offset)} in kernel_ldr, injecting layout...")
            kernel_ldr = kernel_ldr[:lyt_offset + 4] + layout_bytes + kernel_ldr[lyt_offset + 4 + 52:]
        else:
            print("[build_mesosphere] WARNING: LYT1 magic NOT found in kernel_ldr.bin!")
            
    except Exception as e:
        print(f"[build_mesosphere] ERROR parsing ELF or modifying kernel_ldr: {e}")
        import traceback
        traceback.print_exc()
        sys.exit(1)

    kernel_metaptr_offset = 4
    assert (kernel_metaptr_offset <= len(kernel) - 0x40)
    assert (kernel[kernel_metaptr_offset:kernel_metaptr_offset + 4] == b'MSS1')
    kernel_metadata_offset = up('<I', kernel[kernel_metaptr_offset+4:kernel_metaptr_offset+8])[0]
    assert (kernel_metadata_offset <= len(kernel) - 0x40)

    bss_start, bss_end, kernel_end = up('<III', kernel[kernel_metadata_offset + 0x2C:kernel_metadata_offset + 0x38])
    bss_start  += kernel_metadata_offset + 0x14
    bss_end    += kernel_metadata_offset + 0x14
    kernel_end += kernel_metadata_offset + 0x14
    assert (bss_end >= bss_start)
    assert (bss_end == kernel_end)

    assert (len(kernel) <= kernel_end)
    if len(kernel) < kernel_end:
        kernel += b'\x00' * (kernel_end - len(kernel))
    assert (kernel_end == len(kernel))

    embedded_kips = b''
    num_kips = 0
    for kip_file in argv[4:]:
        try:
            with open(kip_file, 'rb') as f:
                data = f.read()
                if data.startswith(b'KIP1'):
                    embedded_kips += data
                    num_kips += 1
        except:
            pass
    if num_kips > 0:
        embedded_ini_header = pk('<4sIII', b'INI1', len(embedded_kips) + 0x10, num_kips, 0)
    else:
        embedded_ini_header = b''
    embedded_ini_offset = align_up(kernel_end, 0x1000)
    embedded_ini_end = embedded_ini_offset + len(embedded_ini_header) + len(embedded_kips)

    kernel_ldr_offset = align_up(embedded_ini_end, 0x1000) + (0x1000 if len(embedded_ini_header) == 0 else 0)
    kernel_ldr_end    = kernel_ldr_offset + len(kernel_ldr)
    mesosphere_end    = align_up(kernel_ldr_end, 0x1000)

    with open(argv[3], 'wb') as f:
        f.write(kernel[:kernel_metadata_offset])
        f.write(pk('<QQI', embedded_ini_offset - (kernel_metadata_offset), kernel_ldr_offset  - (kernel_metadata_offset + 8), atmosphere_target_firmware(17, 0, 0)))
        f.write(kernel[kernel_metadata_offset + 0x14:])
        f.seek(embedded_ini_offset)
        f.write(embedded_ini_header)
        f.write(embedded_kips)
        f.seek(embedded_ini_end)
        f.seek(kernel_ldr_offset)
        f.write(kernel_ldr)
        f.seek(mesosphere_end)
        f.write(b'\x00'*0x1000)
    return 0


if __name__ == '__main__':
    sys.exit(main(len(sys.argv), sys.argv))
