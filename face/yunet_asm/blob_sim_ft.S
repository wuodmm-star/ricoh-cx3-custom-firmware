    .section .data
    .balign 4
    .global blob_start, blob_end
blob_start:
    .incbin "ref/yunet_w_ft.bin"
blob_end:
