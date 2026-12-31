set(incs .)
set(srcs ap_main.c)

set(priv_req
    bk_board
    bk_video_frame_pool
    bk_cam_gc2083
    bk_esp_compat
    bk_esp_cam_bridge
    bk_ui_core
    bk_cli
    bk_camera
    bk_display
    avdk_driver
    bk_peripheral
    bk_frame_buffer
    media_service
    fatfs
)

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")
