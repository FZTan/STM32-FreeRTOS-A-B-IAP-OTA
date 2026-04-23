#ifndef __Custom_SPI_H
#define __Custom_SPI_H

#include "stm32f4xx_hal.h"
#include <stdio.h>
#include "cmsis_os.h"
#include <string.h>

#define  sFLASH_ID                       0XEF4018     //W25Q128



#define SPI_FLASH_PageSize              256
#define SPI_FLASH_PerWritePageSize      256

/* Private define ------------------------------------------------------------*/
/*命令定义-开头*******************************/
#define W25X_WriteEnable		      0x06 
#define W25X_WriteDisable		      0x04 
#define W25X_ReadStatusReg		    0x05 
#define W25X_WriteStatusReg		    0x01 
#define W25X_ReadData			        0x03 
#define W25X_FastReadData		      0x0B 
#define W25X_FastReadDual		      0x3B 
#define W25X_PageProgram		      0x02 
#define W25X_BlockErase			      0xD8 
#define W25X_SectorErase		      0x20 
#define W25X_ChipErase			      0xC7 
#define W25X_PowerDown			      0xB9 
#define W25X_ReleasePowerDown	  0xAB 
#define W25X_DeviceID			        0xAB 
#define W25X_ManufactDeviceID   	0x90 
#define W25X_JedecDeviceID		    0x9F 

#define WIP_Flag                  0x01  /* Write In Progress (WIP) flag */
#define Dummy_Byte                0xFF
/*命令定义-结尾*******************************/


/*SPI接口定义-开头****************************/
#define FLASH_CS_PIN                        GPIO_PIN_6               
#define FLASH_CS_GPIO_PORT                  GPIOG                     

#define SPI_FLASH_CS_LOW()   HAL_GPIO_WritePin(FLASH_CS_GPIO_PORT, FLASH_CS_PIN, GPIO_PIN_RESET)
#define SPI_FLASH_CS_HIGH()  HAL_GPIO_WritePin(FLASH_CS_GPIO_PORT, FLASH_CS_PIN, GPIO_PIN_SET)
/*SPI接口定义-结尾****************************/

/*等待超时时间*/
#define SPIT_FLAG_TIMEOUT         ((uint32_t)0x1000)
#define SPIT_LONG_TIMEOUT         ((uint32_t)(10 * SPIT_FLAG_TIMEOUT))

/*信息输出*/
#define FLASH_DEBUG_ON         1

#define FLASH_INFO(fmt,arg...)           printf("<<-FLASH-INFO->> "fmt"\n",##arg)
#define FLASH_ERROR(fmt,arg...)          printf("<<-FLASH-ERROR->> "fmt"\n",##arg)
#define FLASH_DEBUG(fmt,arg...)          do{\
                                          if(FLASH_DEBUG_ON)\
                                          printf("<<-FLASH-DEBUG->> [%d]"fmt"\n",__LINE__, ##arg);\
                                          }while(0)

uint8_t SPI_FLASH_ReadByte(SPI_HandleTypeDef* hspi);
void SPI_FLASH_BufferRead(uint8_t* pBuffer, uint32_t ReadAddr, uint16_t NumByteToRead, SPI_HandleTypeDef* hspi);
uint32_t SPI_FLASH_ReadID(SPI_HandleTypeDef* hspi);
uint32_t SPI_FLASH_ReadDeviceID(SPI_HandleTypeDef* hspi);		
uint8_t SPI_FLASH_SendByte(uint8_t byte, SPI_HandleTypeDef* hspi);
void SPI_FLASH_WriteEnable(SPI_HandleTypeDef* hspi);
void SPI_FLASH_SectorErase(uint32_t SectorAddr, SPI_HandleTypeDef* hspi);
void SPI_FLASH_WaitForWriteEnd(SPI_HandleTypeDef* hspi);
void SPI_FLASH_PageWrite(uint8_t* pBuffer, uint32_t WriteAddr, uint16_t NumByteToWrite,SPI_HandleTypeDef* hspi);
void SPI_Flash_PowerDown(SPI_HandleTypeDef* hspi);																					
#endif /* __Custom_SPI_H */
