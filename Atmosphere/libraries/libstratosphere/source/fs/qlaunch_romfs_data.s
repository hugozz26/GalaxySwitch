    .section .rodata.qlaunch_romfs, "a", @progbits
    .global g_embedded_qlaunch_romfs_data
    .global g_embedded_qlaunch_romfs_size
    .align 4
g_embedded_qlaunch_romfs_data:
    .incbin "../../../out/qlaunch_romfs.romfs"
1:
g_embedded_qlaunch_romfs_size:
    .quad 1b - g_embedded_qlaunch_romfs_data
