#ifndef __UDS_APP_H
#define __UDS_APP_H

/* ============================================================================
 * S1 应用层：CAN -> ISO-TP -> UDS 服务端 的接线与任务
 * 调用时机：MX_CAN_Init() 之后、vTaskStartScheduler() / osKernelStart() 之前
 * ==========================================================================*/
void uds_app_init(void);

#endif /* __UDS_APP_H */
