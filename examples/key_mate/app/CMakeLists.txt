if(CONFIG_LCD_HX8399C_MIPI_1080x1920)
    # bk7259_qfn128b_evb_v1 Dual-SPI USB Low-Speed passive sniffer app
    # (controlled by KEY_MATE_EVB_LS_SNIFFER; leaves bk7259_robot key_mate untouched)
    set(srcs
        ap_main.c
        key_mate_config.c
        key_mate_evb_app.c
        key_mate_evb_fonts.c
        key_mate_font_keycap.c
        key_mate_kbd.c
        usb_ls_decoder.c
        usb_ls_sniffer.c
    )
    set(priv_req
        bk_board
        bk_port
        driver
        bk_cli
        media_service
        bk_display
        bk_peripheral
        bk_frame_buffer
        lvgl
    )
else()
    set(srcs
        ap_main.c
        bt_kbd_host.c
        key_mate_audio_sync.c
        key_mate_config.c
        key_mate_font_keycap.c
        key_mate_font_zh.c
        key_mate_kbd.c
        key_mate_ui.c
        usb_key_mate.c
    )
    set(priv_req
        bk_board
        bk_port
        driver
        bk_usb
        bk_bluetooth
        bk_cli
        audio_pipeline
        raw_stream
        onboard_mic_stream
        media_service
        adc_key
        easy_flash
        bk_display
        bk_peripheral
        bk_frame_buffer
        lvgl
    )
endif()
if(CONFIG_SYS_CPU0)
    list(APPEND priv_req bk_net bk_wifi_csi)
endif()

armino_component_register(SRCS "${srcs}"
                          INCLUDE_DIRS "."
                          PRIV_REQUIRES "${priv_req}")
