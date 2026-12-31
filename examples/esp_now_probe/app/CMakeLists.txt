set(incs .)
set(srcs ap_main.c)

set(priv_req bk_board bk_esp_now bk_wifi bk_cli)

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")
