    .section .rodata.sysdata_081e_romfs, "a", @progbits
    .global g_embedded_sysdata_081e_romfs_data
    .global g_embedded_sysdata_081e_romfs_size
    .align 4
g_embedded_sysdata_081e_romfs_data:
    .incbin "../../../out/sysdata_081e.romfs"
1:
g_embedded_sysdata_081e_romfs_size:
    .quad 1b - g_embedded_sysdata_081e_romfs_data
