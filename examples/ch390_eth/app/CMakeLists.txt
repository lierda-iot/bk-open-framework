# SPDX-License-Identifier: Apache-2.0
set(incs .)
set(srcs app_main.c)

set(priv_req bk_ch390 lwip_intf_v2_1 bk_cli)

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")
