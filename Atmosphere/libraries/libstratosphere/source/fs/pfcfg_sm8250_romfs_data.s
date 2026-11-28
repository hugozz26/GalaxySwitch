    .section .rodata.pfcfg_sm8250_romfs, "a", @progbits
    .global g_embedded_pfcfg_sm8250_romfs_data
    .global g_embedded_pfcfg_sm8250_romfs_size
    .align 4
g_embedded_pfcfg_sm8250_romfs_data:
    .incbin "../../../out/pfcfg_sm8250.romfs"
1:
g_embedded_pfcfg_sm8250_romfs_size:
    .quad 1b - g_embedded_pfcfg_sm8250_romfs_data
