armino_component_register(
    SRCS "ap_main.c" "video_push_player.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES bk_video_push bk_http_vfs bk_net bk_core_event bk_kv_storage espressif__qrcode bk_esp_compat bk_port bk_board bk_display bk_peripheral bk_frame_buffer media_service lvgl bk_wifi bk_netif lwip_intf_v2_1 bk_video_player bk_vpu bk_audio bk_vfs psa_mbedtls easy_flash
)

# shortcut: 绕过预编译 libvcdec.a 在 H.264 Stream Mode 下误写 swreg5[9:0] 踩坏 HWIF_FIELDPIC_FLAG_E 的 Bug，待原厂更新 libvcdec.a 后移除
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=vcdec_hal_update_regs")
