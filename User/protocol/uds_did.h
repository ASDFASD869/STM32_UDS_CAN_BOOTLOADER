#ifndef __UDS_DID_H
#define __UDS_DID_H

#include <stdint.h>

/* DID（Data Identifier）表项
 * on_read : 把数据写进 out，返回写入字节数；返回 0 表示该 DID 暂时不可读
 * on_write: 写入 in 指向的数据，返回 1 成功
 * 不做读写回调的 DID 直接返回 table 里的静态 data
 */
typedef struct
{
    uint16_t did;
    uint8_t  readable;
    uint8_t  writable;
    uint16_t size;
    const uint8_t *data;                                  /* 静态数据（只读用） */
    uint16_t (*on_read)(uint8_t *out, uint16_t max_len);  /* 动态读数，可为 NULL */
    uint8_t  (*on_write)(const uint8_t *in, uint16_t len);/* 动态写入，可为 NULL */
} uds_did_item_t;

/* 初始化（记录上电时刻，供运行时长 DID 使用） */
void uds_did_init(void);

/* 查表，未找到返回 NULL */
const uds_did_item_t *uds_did_find(uint16_t did);

/* 当前活动会话（0x01/0x02/0x03），由 uds_server 提供，供 0xF186 使用 */
uint8_t uds_did_get_session(void);

/* 供 uds_server 在切换会话时同步状态 */
void uds_did_set_session(uint8_t session);

#endif /* __UDS_DID_H */
