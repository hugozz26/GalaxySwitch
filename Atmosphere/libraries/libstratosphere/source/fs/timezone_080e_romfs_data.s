    .section .rodata.timezone_080e_romfs, "a", @progbits
    .global g_embedded_timezone_080e_romfs_data
    .global g_embedded_timezone_080e_romfs_size
    .align 4
g_embedded_timezone_080e_romfs_data:
    .incbin "../../../out/080e.romfs"
1:
g_embedded_timezone_080e_romfs_size:
    .quad 1b - g_embedded_timezone_080e_romfs_data
