#include "ble_svc.h"
#include <string.h>
#include <assert.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "led_status.h"

static const char *TAG = "ble_svc";

#define DEVICE_NAME    CONFIG_STATUS_LED_BLE_NAME

/* 自定义服务UUID: 12345678-1234-5678-1234-56789abcdef0（小端字节序） */
static const ble_uuid128_t svc_uuid =
    BLE_UUID128_INIT(0xf0, 0xde, 0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12,
                     0x78, 0x56, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12);

/* 状态特征UUID: 12345678-1234-5678-1234-56789abcdef1 */
static const ble_uuid128_t chr_uuid =
    BLE_UUID128_INIT(0xf1, 0xde, 0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12,
                     0x78, 0x56, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12);

static void start_advertise(void);

/* 当前已建立的连接数：只在 GAP 回调（NimBLE host 任务）里读写，天然串行。
 * 不能用 ble_gap_conn_active() 判断——它返回的是本机“主动发起连接”流程是否
 * 进行中，作为外设恒为 0，多连接场景下会误判成“全部断开”。 */
static int s_conn_count = 0;

/**
 * @brief       状态特征读写回调
 * @note        写入1字节状态码(0~3)，读取返回当前状态
 */
static int gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    switch (ctxt->op)
    {
        case BLE_GATT_ACCESS_OP_READ_CHR:
        {
            uint8_t v = led_status_get();
            int rc = os_mbuf_append(ctxt->om, &v, sizeof(v));
            return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }

        case BLE_GATT_ACCESS_OP_WRITE_CHR:
        {
            uint8_t v;

            if (OS_MBUF_PKTLEN(ctxt->om) != 1)
            {
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            if (os_mbuf_copydata(ctxt->om, 0, 1, &v) != 0)
            {
                return BLE_ATT_ERR_UNLIKELY;
            }
            if (v > LED_STATUS_DONE)
            {
                return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
            }

            led_status_set(v);
            ESP_LOGI(TAG, "state <- %u", (unsigned)v);
            return 0;
        }

        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

/* 状态特征定义：支持读/写/无响应写 */
static const struct ble_gatt_chr_def chrs[] = {
    {
        .uuid = &chr_uuid.u,
        .access_cb = gatt_access_cb,
        .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                 BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {0}   /* 结束标记 */
};

/* GATT服务定义 */
static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &svc_uuid.u,
        .characteristics = chrs,
    },
    {0}   /* 结束标记 */
};

/**
 * @brief       GAP事件回调：连接/断开/广播完成
 * @note        多连接设计：只要还有空余连接槽就继续保持广播，
 *              这样 bridge 长期连接时手机/诊断工具仍能扫描并接入；
 *              全部断开后状态回到 idle 并恢复广播。
 */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0)
            {
                /* 请求更短的连接间隔，降低“写入->灯变”的延迟 */
                struct ble_gap_upd_params up = {
                    .itvl_min = 8,                /* 10ms */
                    .itvl_max = 24,               /* 30ms */
                    .latency = 0,
                    .supervision_timeout = 400,   /* 4s */
                };
                int rc = ble_gap_update_params(event->connect.conn_handle, &up);
                s_conn_count++;
                ESP_LOGI(TAG, "connected, conns=%d, update_params rc=%d",
                         s_conn_count, rc);
                led_status_set_link(s_conn_count > 0);   /* 屏幕角标：已连接 */
                start_advertise();    /* 还有空余槽位：保持可被发现 */
            }
            else
            {
                start_advertise();    /* 连接失败，继续广播 */
            }
            break;

        case BLE_GAP_EVENT_DISCONNECT:
        {
            if (s_conn_count > 0)
            {
                s_conn_count--;
            }
            ESP_LOGI(TAG, "disconnected, reason=%d, conns=%d",
                     event->disconnect.reason, s_conn_count);
            led_status_set_link(s_conn_count > 0);   /* 屏幕角标跟随剩余连接 */
            if (s_conn_count == 0)
            {
                led_status_set(LED_STATUS_IDLE);   /* 无任何中心连接时才熄灯 */
            }
            start_advertise();
            break;
        }

        case BLE_GAP_EVENT_CONN_UPDATE:
            if (event->conn_update.status == 0)
            {
                struct ble_gap_conn_desc desc;
                if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0)
                {
                    ESP_LOGI(TAG, "conn update: itvl=%d latency=%d timeout=%d",
                             desc.conn_itvl, desc.conn_latency,
                             desc.supervision_timeout);
                }
            }
            else
            {
                ESP_LOGW(TAG, "conn update failed, status=%d", event->conn_update.status);
            }
            break;

        case BLE_GAP_EVENT_CONN_UPDATE_REQ:
            /* 主机主动改参数时默认接受，记录请求值便于排查链路问题 */
            ESP_LOGI(TAG, "conn update req: itvl=%d..%d latency=%d timeout=%d",
                     event->conn_update_req.peer_params->itvl_min,
                     event->conn_update_req.peer_params->itvl_max,
                     event->conn_update_req.peer_params->latency,
                     event->conn_update_req.peer_params->supervision_timeout);
            break;

        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "mtu updated: conn=%d mtu=%d",
                     event->mtu.conn_handle, event->mtu.value);
            break;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            start_advertise();
            break;

        default:
            break;
    }
    return 0;
}

/* 开始广播：广播包携带完整设备名，便于PC端按名称扫描 */
static void start_advertise(void)
{
    struct ble_hs_adv_fields fields = {0};
    struct ble_hs_adv_fields rsp_fields = {0};
    struct ble_gap_adv_params params = {0};
    uint8_t own_addr_type;
    int rc;

    if (ble_gap_adv_active())
    {
        return;     /* 已在广播，重复启动会返回 EALREADY */
    }

    /* 自动推断本机地址类型（优先公共地址，其次随机地址） */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "id_infer_auto rc=%d", rc);
        return;
    }

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)DEVICE_NAME;
    fields.name_len = strlen(DEVICE_NAME);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "adv_set_fields rc=%d", rc);
        return;
    }

    /* 扫描响应携带128位服务UUID：客户端可按服务过滤，避免同名设备误连 */
    rsp_fields.uuids128 = &svc_uuid;
    rsp_fields.num_uuids128 = 1;
    rsp_fields.uuids128_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0)
    {
        /* 扫描响应失败只影响按服务过滤，按名称扫描仍然可用 */
        ESP_LOGW(TAG, "adv_rsp_set_fields rc=%d", rc);
    }

    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;

    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER,
                           &params, gap_event_cb, NULL);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "adv_start rc=%d", rc);
    }
    else
    {
        ESP_LOGI(TAG, "advertising as \"%s\"", DEVICE_NAME);
    }
}

/* 协议栈同步完成回调：确保地址可用后开始广播 */
static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0)
    {
        /* 不用 assert：地址异常时重启循环反而让设备彻底不可用，
         * 只记录错误，等控制器下一次 sync/reset 后再试 */
        ESP_LOGE(TAG, "ensure_addr rc=%d, advertising skipped", rc);
        return;
    }
    start_advertise();
}

/* 控制器/主机复位后，NimBLE 会重新走 sync 流程，这里只需记录 */
static void on_reset(int reason)
{
    ESP_LOGE(TAG, "host reset, reason=%d (will resume advertising on sync)", reason);
    s_conn_count = 0;             /* 主机复位后所有链路失效 */
    led_status_set_link(false);   /* 清掉屏幕角标 */
}

/* NimBLE主机任务 */
static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_svc_init(void)
{
    int rc;

    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    /* 不要求配对/加密：写入即生效，PC 端无需额外握手 */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(DEVICE_NAME));

    rc = ble_gatts_count_cfg(gatt_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(gatt_svcs);
    assert(rc == 0);
    (void)rc;

    nimble_port_freertos_init(host_task);
}