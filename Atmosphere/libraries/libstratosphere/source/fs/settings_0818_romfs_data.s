    .section .rodata.settings_0818_romfs, "a", @progbits
    .global g_embedded_settings_0818_romfs_data
    .global g_embedded_settings_0818_romfs_size
    .align 4
g_embedded_settings_0818_romfs_data:
    .incbin "../../../out/0818.romfs"
1:
g_embedded_settings_0818_romfs_size:
    .quad 1b - g_embedded_settings_0818_romfs_data
