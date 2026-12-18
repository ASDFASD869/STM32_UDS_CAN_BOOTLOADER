#include "flash_if.h"
#include "stm32f1xx_hal.h"
#include <string.h>

/* [addr, addr+len) 是否完整落在 AppA 或 AppB 槽内 */
static uint8_t app_range_ok(uint32_t addr, uint32_t len)
{
    uint32_t end;

    if(len == 0U)
    {
        return 0U;
    } 
    end = addr + len;
    if((addr >= FLASH_IF_APPA_ADDR) && (end <= FLASH_IF_APPA_ADDR + FLASH_IF_APPA_SIZE))
    {
        return 1U;
    }
    if((addr >= FLASH_IF_APPB_ADDR) && (end <= FLASH_IF_APPB_ADDR + FLASH_IF_APPB_SIZE))
    {
        return 1U;
    }
    return 0U;
}

uint8_t flash_if_addr_valid(uint32_t addr, uint32_t len)
{
    return (app_range_ok(addr, len)!=0U)?FLASH_IF_OK:FLASH_IF_ERR_RANGE;
}

/* 擦除 addr 所在的那一页（2KB） */
uint8_t flash_if_erase_page(uint32_t addr)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t page_err=0U;

    if(flash_if_addr_valid(addr, 1U)!=FLASH_IF_OK)
    {
        return FLASH_IF_ERR_RANGE;
    }

    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.PageAddress = addr&~(FLASH_IF_PAGE_SIZE-1U);/* 向下对齐到页首 */
    erase.NbPages = 1U;
    erase.Banks = FLASH_BANK_1;
    /* 若你的 HAL 结构体含 Banks 字段，这里补 erase.Banks = FLASH_BANK_1; */

    HAL_FLASH_Unlock();
    if(HAL_FLASHEx_Erase(&erase, &page_err)!=HAL_OK)
    {
        HAL_FLASH_Lock();
        return FLASH_IF_ERR_ERASE;
    }
    HAL_FLASH_Lock();
    return FLASH_IF_OK;
}

/* 按半字写入；len 为奇数时末字节用 0xFF 补齐 */
uint8_t flash_if_write_buf(uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i;
    uint16_t half;
    if((data==0)||(len==0U))
    {
        return FLASH_IF_ERR_PARAM;
    }   
    if(flash_if_addr_valid(addr, len)!=FLASH_IF_OK)
    {
        return FLASH_IF_ERR_RANGE;
    }
    if((addr&1U)!=0U)
    {
        return FLASH_IF_ERR_RANGE;/* 地址必须半字对齐 */
    } 
    HAL_FLASH_Unlock();
    for(i=0U; i<len; i+=2U)
    {
        if((i+1U)<len)
        {
            half = (uint16_t)data[i] | ((uint16_t)data[i+1U]<<8U);
        }
        else
        {
            half = (uint16_t)data[i] | 0xFF00U;/* 奇数长度时末字节补 0xFF */
        }
        if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr+i, (uint64_t)half)!=HAL_OK)
        {
            HAL_FLASH_Lock();
            return FLASH_IF_ERR_PROGRAM;
        }
    }  
    HAL_FLASH_Lock();
    return FLASH_IF_OK;
}

uint8_t flash_if_read_buf(uint32_t addr, uint8_t *buf, uint32_t len)
{
    if((buf==0)||(len==0U))
    {
        return FLASH_IF_ERR_PARAM;
    }   
    if(flash_if_addr_valid(addr, len)!=FLASH_IF_OK)
    {
        return FLASH_IF_ERR_RANGE;
    }
    memcpy(buf, (const void*)addr, len);/* Flash 可直接按地址读 */
    return FLASH_IF_OK;
}

/* 软件 CRC32，多项式 0xEDB88320，与 Python zlib.crc32 完全一致 */
uint8_t flash_if_crc32(uint32_t addr, uint32_t len, uint32_t *out_crc)
{
    const uint8_t *p;
    uint32_t crc=0xFFFFFFFFU;
    uint32_t i, j;

    if((out_crc==0)||len==0U)
    {
        return FLASH_IF_ERR_PARAM;
    }   
    if(flash_if_addr_valid(addr, len)!=FLASH_IF_OK)
    {
        return FLASH_IF_ERR_RANGE;
    }
    p=(const uint8_t*)addr;
    for(i=0U; i<len; i++)
    {   
        crc ^= (uint32_t)p[i];
        for(j=0U; j<8U; j++)
        {
            if((crc&1U)!=0U)
            {
                crc = (crc>>1U) ^ 0xEDB88320U;
            }
            else
            {
                crc >>= 1U;
            }
        }
    }
    *out_crc = crc ^ 0xFFFFFFFFU;
    return FLASH_IF_OK;
}

uint32_t flash_if_crc32_update(uint32_t crc, const uint8_t *p, uint32_t len)
{
    uint32_t i;
    uint32_t b;
     
    for(i=0u;i<len;i++)
    {
        crc ^=(uint32_t)p[i];
        for(b=0u;b<8u;b++)
        {
            if((crc&1u)!=0u)
            {
                crc=(crc>>1)^0xEDB88320u;
            }
            else
            {
                crc=(crc>>1);
            }
        }
    }
    return crc;
}
uint32_t flash_if_crc32_final(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFu;
}

