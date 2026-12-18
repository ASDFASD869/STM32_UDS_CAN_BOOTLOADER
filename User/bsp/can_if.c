#include "can_if.h"
#include "uds_cfg.h"

static QueueHandle_t s_rx_queue = NULL;
static uint32_t      s_err_cnt  = 0;

/* 只接收标准数据帧，ID 精确匹配。mask 的 bit2=IDE、bit1=RTR 置位表示"要求这两位为 0" */
static void can_filter_config(uint32_t id)
{
    CAN_FilterTypeDef f = {0};

    f.FilterBank           = 0;
    f.FilterMode           = CAN_FILTERMODE_IDMASK;
    f.FilterScale          = CAN_FILTERSCALE_32BIT;
    /* 32 位过滤器寄存器布局：STID[10:0] 位于 bit31..21，故左移 5 位后取高 16 位 */
    f.FilterIdHigh         = (uint16_t)(id << 5);
    f.FilterIdLow          = 0x0000u;
    f.FilterMaskIdHigh     = (uint16_t)(0x7FFu << 5);   /* 只比较 11 位标准 ID */
    f.FilterMaskIdLow      = 0x0006u;                   /* IDE=0 且 RTR=0，即标准数据帧 */
    f.FilterFIFOAssignment = CAN_RX_FIFO0;
    f.FilterActivation     = ENABLE;
    f.SlaveStartFilterBank = 14;
    HAL_CAN_ConfigFilter(&hcan, &f);
}

void can_if_init(void)
{
    /* 先建队列，再开中断，避免中断先到而无处可放 */
    if (s_rx_queue == NULL)
    {
        s_rx_queue = xQueueCreate(CANIF_QUEUE_LEN, sizeof(can_frame_t));
    }

    can_filter_config(UDS_REQ_ID);

    HAL_CAN_Start(&hcan);

    /* 优先级 6：>= configMAX_SYSCALL_INTERRUPT_PRIORITY(5)，中断里可调用 FromISR API */
    HAL_NVIC_SetPriority(USB_LP_CAN1_RX0_IRQn, 6, 0);
    HAL_NVIC_EnableIRQ(USB_LP_CAN1_RX0_IRQn);

    HAL_CAN_ActivateNotification(&hcan, CAN_IT_RX_FIFO0_MSG_PENDING
                                       | CAN_IT_ERROR
                                       | CAN_IT_BUSOFF);
}

uint8_t can_if_send(uint32_t id, const uint8_t *data, uint8_t dlc)
{
    CAN_TxHeaderTypeDef tx = {0};
    uint32_t mailbox = 0;
    uint32_t t0;

    if (dlc > 8u) { dlc = 8u; }

    tx.StdId = id;
    tx.ExtId = 0;
    tx.IDE   = CAN_ID_STD;
    tx.RTR   = CAN_RTR_DATA;
    tx.DLC   = dlc;

    /* 等一个空闲邮箱，最多 5ms：通信任务不能无限阻塞在发送上 */
    t0 = HAL_GetTick();
    while (HAL_CAN_GetTxMailboxesFreeLevel(&hcan) == 0u)
    {
        if ((HAL_GetTick() - t0) > 5u)
        {
            s_err_cnt++;
            return 0u;
        }
    }

    if (HAL_CAN_AddTxMessage(&hcan, &tx, (uint8_t *)data, &mailbox) != HAL_OK)
    {
        s_err_cnt++;
        return 0u;
    }
    return 1u;
}

uint8_t can_if_recv(can_frame_t *frame, uint32_t timeout_ms)
{
    if (s_rx_queue == NULL)
    {
        return 0u;
    }
    return (xQueueReceive(s_rx_queue, frame, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) ? 1u : 0u;
}

uint32_t can_if_error_count(void)
{
    return s_err_cnt;
}

/* ------------------------- CAN RX 中断回调 ------------------------- */
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan_ptr)
{
    CAN_RxHeaderTypeDef rx;
    can_frame_t f;
    BaseType_t woken = pdFALSE;

    (void)hcan_ptr;

    if (HAL_CAN_GetRxMessage(&hcan, CAN_RX_FIFO0, &rx, f.data) != HAL_OK)
    {
        return;
    }

    /* 只处理标准数据帧 */
    if ((rx.IDE != CAN_ID_STD) || (rx.RTR != CAN_RTR_DATA))
    {
        return;
    }

    f.id  = rx.StdId;
    f.dlc = (uint8_t)rx.DLC;

    if (s_rx_queue != NULL)
    {
        (void)xQueueSendFromISR(s_rx_queue, &f, &woken);
    }
    portYIELD_FROM_ISR(woken);
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *hcan_ptr)
{
    (void)hcan_ptr;
    s_err_cnt++;
}

void HAL_CAN_BusOffCallback(CAN_HandleTypeDef *hcan_ptr)
{
    (void)hcan_ptr;
    s_err_cnt++;
    /* 硬件自动恢复（AutoBusOff=ENABLE）时无需软件重启；这里只计数 */
}
