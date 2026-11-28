    .section .rodata, "a", @progbits
    .global g_embedded_stratosphere_romfs_data
    .global g_embedded_stratosphere_romfs_size
    .align 4
g_embedded_stratosphere_romfs_data:
    .incbin "../../../out/atmosphere/stratosphere_core.romfs"
1:
g_embedded_stratosphere_romfs_size:
    .quad 1b - g_embedded_stratosphere_romfs_data
