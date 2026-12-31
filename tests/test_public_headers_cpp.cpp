/* SPDX-License-Identifier: Apache-2.0 */
/* Compile-time strict C++17 compatibility smoke test for Apache-2.0 public headers. */

#include "bk_err.h"
#include "bk_port_cache.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"
#include "bk_core_event.h"
#include "bk_kv_storage.h"
#include "bk_health.h"
#include "bk_board.h"
#include "bk_of_net.h"
#include "bk_modem_ecm.h"
#include "bk_button.h"
#include "bk_led_effect.h"
#include "bk_audio_session.h"
#include "bk_audio_mixer.h"
#include "bk_video_frame_pool.h"
#include "bk_cam_gc2083.h"
#include "bk_ui_core.h"
#include "bk_protocol_xiaozhi.h"
#include "bk_ws_transport.h"
#include "bk_xiaozhi_ota.h"
#include "bk_xiaozhi_certs.h"
#include "bk_ota.h"
#include "bk_esp_now.h"
#include "bk_esp_now_frame.h"
#include "bk_at_modem.h"
#include "bk_net_diag.h"
#include "bk_net_mgmt.h"
#include "lsd_net_mgmt.h"
#include "bk_video_push.h"
#include "bk_http_vfs.h"
#include "bk_http_tiny.h"
#include "bk_motion.h"
#include "bk_robot_face.h"
#include "bk_battery_policy.h"
#include "bk_plugin_agora.h"
#if defined(BK_OF_TEST_HAS_ESP_CAM_BRIDGE) && BK_OF_TEST_HAS_ESP_CAM_BRIDGE
#include "bk_esp_cam_bridge.h"
#endif

int main()
{
    bk_event_loop_config_t evt_cfg = BK_EVENT_LOOP_CONFIG_DEFAULT();
    bk_storage_config_t kv_cfg = BK_KV_STORAGE_CONFIG_DEFAULT();
    bk_push_server_config_t push_cfg = BK_VIDEO_PUSH_CONFIG_DEFAULT();
    (void)evt_cfg;
    (void)kv_cfg;
    (void)push_cfg;
    return 0;
}
