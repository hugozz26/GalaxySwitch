    .section .rodata.sysdata_080b_romfs, "a", @progbits
    .global g_embedded_sysdata_080b_romfs_data
    .global g_embedded_sysdata_080b_romfs_size
    .align 4
g_embedded_sysdata_080b_romfs_data:
    .incbin "../../../out/sysdata_080b.romfs"
1:
g_embedded_sysdata_080b_romfs_size:
    .quad 1b - g_embedded_sysdata_080b_romfs_data
