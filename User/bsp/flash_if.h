#ifndef __FLASH_IF_H
#define __FLASH_IF_H

#include <stdint.h>
/* 错误码：0 成功，非 0 为具体原因，方便上层翻译成 NRC */
#define FLASH_IF_OK          0U
#define FLASH_IF_ERR_RANGE   1U  /* 地址/长度超出范围 */
#define FLASH_IF_ERR_ERASE   2U  /* 擦除失败 */
#define FLASH_IF_ERR_PROGRAM 3U  /* 编程失败 */
#define FLASH_IF_ERR_VERIFY  4U  /* 验证失败 */
#define FLASH_IF_ERR_PARAM   5U  /* 空指针等参数错误 */

/*-----ZET6分区（2KB/页）-----*/
#define FLASH_IF_PAGE_SIZE   0x800U  /* 2KB/页 */
#define FLASH_IF_BOOT_ADDR   0x08000000U  /* Bootloader起始地址 */
#define FLASH_IF_BOOT_SIZE   0x8000U  /* Bootloader大小：32KB */
#define FLASH_IF_PARAM_ADDR  0x08008000U  /* 参数区起始地址 */
#define FLASH_IF_PARAM_SIZE  0x800U  /* 参数区大小：2KB*/
#define FLASH_IF_APPA_ADDR   0x08010000U  /* APPA起始地址 */
#define FLASH_IF_APPA_SIZE   0x20000U  /* APPA大小：128KB */
#define FLASH_IF_APPB_ADDR   0x08030000U  /* APPB起始地址 */
#define FLASH_IF_APPB_SIZE   0x20000U  /* APPB大小：128KB */

uint8_t flash_if_addr_valid(uint32_t addr, uint32_t len);
uint8_t flash_if_erase_page(uint32_t addr);
uint8_t flash_if_write_buf(uint32_t addr, const uint8_t *data, uint32_t len);
uint8_t flash_if_read_buf(uint32_t addr, uint8_t *buf, uint32_t len);
uint8_t flash_if_crc32(uint32_t addr, uint32_t len, uint32_t *out_crc);

/* 增量 CRC32：crc 首次传 0xFFFFFFFF，返回中间值（未做最终异或） */
uint32_t flash_if_crc32_update(uint32_t crc, const uint8_t *p, uint32_t len);
uint32_t flash_if_crc32_final(uint32_t crc);

#endif /* __FLASH_IF_H */
