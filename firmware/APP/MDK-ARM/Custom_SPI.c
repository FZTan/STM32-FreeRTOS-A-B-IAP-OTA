#include "Custom_SPI.h"

static __IO uint32_t  SPITimeout = SPIT_LONG_TIMEOUT;   

static uint16_t SPI_TIMEOUT_UserCallback(uint8_t errorCode);


/**
  * @brief  等待超时回调函数
  * @param  None.
  * @retval None.
  */
static  uint16_t SPI_TIMEOUT_UserCallback(uint8_t errorCode)
{
  /* 等待超时后的处理,输出错误信息 */
  FLASH_ERROR("SPI 等待超时!errorCode = %d",errorCode);
  return 0;
}

 /**
  * @brief  使用SPI读取一个字节的数据
  * @param  无
  * @retval 返回接收到的数据
  */
uint8_t SPI_FLASH_ReadByte(SPI_HandleTypeDef* hspi)
{
  return (SPI_FLASH_SendByte(Dummy_Byte, hspi));
}

/**
  * @brief  读取FLASH数据
  * @param 	pBuffer，存储读出数据的指针
  * @param   ReadAddr，读取地址
  * @param   NumByteToRead，读取数据长度
  * @retval 无
  读取 Flash 数据一般会先这样：
  1.发送读指令 0x03
  2.发送 3 个地址字节(首地址)
  3.再连续发送若干个 Dummy Byte(NumByteToRead)个
  4.每发一个 Dummy Byte，就从 Flash 收回一个真实数据字节
  */
void SPI_FLASH_BufferRead(uint8_t* pBuffer, uint32_t ReadAddr, uint16_t NumByteToRead, SPI_HandleTypeDef* hspi)
{
	/*首先拉低片选信号,选择FLASH: CS低电平*/
	SPI_FLASH_CS_LOW();
	/*开启读指令,否则其将一直处于休眠状态*/
	SPI_FLASH_SendByte(W25X_ReadData, hspi);
	/*写入要读去的地址*/
	/* 发送 读 地址高位 */
  SPI_FLASH_SendByte((ReadAddr & 0xFF0000) >> 16, hspi);
  /* 发送 读 地址中位 */
  SPI_FLASH_SendByte((ReadAddr& 0xFF00) >> 8, hspi);
  /* 发送 读 地址低位 */
  SPI_FLASH_SendByte(ReadAddr & 0xFF, hspi);
	
	/* 读取数据 */
	while (NumByteToRead--)
	{
		/* 读取一个字节*/
		*pBuffer = SPI_FLASH_SendByte(Dummy_Byte, hspi);
		/* 指向下一个字节缓冲区 */
    pBuffer++;
	}
	/* 结束读取 停止信号 FLASH: CS 高电平 */
  SPI_FLASH_CS_HIGH();
}

/*测试,读取FLASH ID*/
/**
  * @brief  读取FLASH ID
  * @param 	无
  * @retval FLASH ID
  */
uint32_t SPI_FLASH_ReadID(SPI_HandleTypeDef* hspi)
{
	uint32_t Temp = 0, Temp0 = 0, Temp1 = 0, Temp2 = 0;
	/* 开始通讯：CS低电平 */
  SPI_FLASH_CS_LOW();
	/* 发送JEDEC指令，读取ID */
  SPI_FLASH_SendByte(W25X_JedecDeviceID, hspi);
	/* 读取一个字节数据 */
  Temp0 = SPI_FLASH_SendByte(Dummy_Byte, hspi);
  /* 读取一个字节数据 */
  Temp1 = SPI_FLASH_SendByte(Dummy_Byte, hspi);
  /* 读取一个字节数据 */
  Temp2 = SPI_FLASH_SendByte(Dummy_Byte, hspi);
  /* 停止通讯：CS高电平 */
  SPI_FLASH_CS_HIGH();
	/*把数据组合起来，作为函数的返回值*/
  Temp = (Temp0 << 16) | (Temp1 << 8) | Temp2;
	return Temp;
}

/*测试,读取FLASH Device ID*/
 /**
  * @brief  读取FLASH Device ID
  * @param 	无
  * @retval FLASH Device ID
  */
uint32_t SPI_FLASH_ReadDeviceID(SPI_HandleTypeDef* hspi)
{
	uint32_t Temp = 0;
	/* 开始通讯：CS低电平 */
  SPI_FLASH_CS_LOW();
	/* 发送JEDEC指令，读取FLASH Device ID,这里需要参考手册 */
  SPI_FLASH_SendByte(W25X_DeviceID, hspi);
	SPI_FLASH_SendByte(Dummy_Byte, hspi);
  SPI_FLASH_SendByte(Dummy_Byte, hspi);
  SPI_FLASH_SendByte(Dummy_Byte, hspi);
	/* 读取字节数据 */
  Temp = SPI_FLASH_SendByte(Dummy_Byte, hspi);
  /* 停止通讯：CS高电平 */
  SPI_FLASH_CS_HIGH();
	return Temp;
}
	
/**
  * @brief  使用SPI发送一个字节的数据
  * @param  byte：要发送的数据
  * @retval 返回接收到的数据
  */
uint8_t SPI_FLASH_SendByte(uint8_t byte, SPI_HandleTypeDef* hspi)
{
	HAL_StatusTypeDef ret;
	uint8_t rx_buf;
	if (hspi == NULL)
		{
			return 0;   // 或错误处理
		}
/* 写入数据寄存器，把要写入的数据写入发送缓冲区,HAL库会自检查,不需要使用标志位检查 */
    ret = HAL_SPI_TransmitReceive(hspi, &byte, &rx_buf, 1, 100);
    if (ret != HAL_OK)
    {
        printf("\r\nSPI收发失败！\r\n");
        return SPI_TIMEOUT_UserCallback(1);
    }
    return rx_buf;
}

 /**
  * @brief  向FLASH发送 写使能 命令
  * @param  none
  * @retval none
  */
void SPI_FLASH_WriteEnable(SPI_HandleTypeDef* hspi)
{
  /* 通讯开始：CS低 */
  SPI_FLASH_CS_LOW();
  /* 发送写使能命令*/
  SPI_FLASH_SendByte(W25X_WriteEnable, hspi);
  /*通讯结束：CS高 */
  SPI_FLASH_CS_HIGH();
}

/*接下来开始写操作*/

/*首先进行的操作是扇区擦除*/
 /**
  * @brief  擦除FLASH扇区
  * @param  SectorAddr：要擦除的扇区地址
  * @retval 无
  */
void SPI_FLASH_SectorErase(uint32_t SectorAddr, SPI_HandleTypeDef* hspi)
{
	/*写指令开启*/
	SPI_FLASH_WriteEnable(hspi);
	/* 开始通讯：CS低电平 */
  SPI_FLASH_CS_LOW();
	
	/* 发送扇区擦除指令*/
  SPI_FLASH_SendByte(W25X_SectorErase,hspi);
	
	/*发送擦除扇区地址的高位*/
  SPI_FLASH_SendByte((SectorAddr & 0xFF0000) >> 16,hspi);
  /* 发送擦除扇区地址的中位 */
  SPI_FLASH_SendByte((SectorAddr & 0xFF00) >> 8,hspi);
  /* 发送擦除扇区地址的低位 */
  SPI_FLASH_SendByte(SectorAddr & 0xFF,hspi);
	/* 停止信号 FLASH: CS 高电平 */
  SPI_FLASH_CS_HIGH();
	/* 非常重要 等待擦除完毕*/
  SPI_FLASH_WaitForWriteEnd(hspi);
}

/*由于写指令后,不代表立刻写入,所以需要一个等待写入完成的指令*/
/**
  * @brief  等待WIP(BUSY)标志被置0，即等待到FLASH内部数据写入完毕
  * @param  none
  * @retval none
  */
void SPI_FLASH_WaitForWriteEnd(SPI_HandleTypeDef* hspi)
{
	/*读取状态位置*/
	uint8_t FLASH_Status = 0;
	SPI_FLASH_CS_LOW();
	/* 发送 读状态寄存器 命令 */
  SPI_FLASH_SendByte(W25X_ReadStatusReg,hspi);
	SPITimeout = SPIT_FLAG_TIMEOUT;
	/* 若FLASH忙碌，则等待 */	
	FLASH_Status = SPI_FLASH_SendByte(Dummy_Byte,hspi);
	uint32_t tickstart = osKernelGetTickCount();
  do
  {
    /* 读取FLASH芯片的状态寄存器 */
    FLASH_Status = SPI_FLASH_SendByte(Dummy_Byte,hspi);	 
    {
      if((osKernelGetTickCount() - tickstart) > 150) 
      {
				SPI_FLASH_CS_HIGH();
        SPI_TIMEOUT_UserCallback(4);
        return;
      }
    } 
  }
  while (FLASH_Status & WIP_Flag);/* 正在写入标志 */
  SPI_FLASH_CS_HIGH();	
}



 /**
  * @brief  对FLASH按页写入数据，调用本函数写入数据前需要先擦除扇区
  * @param	pBuffer，要写入数据的指针
  * @param WriteAddr，写入地址
  * @param  NumByteToWrite，写入数据长度，必须小于等于SPI_FLASH_PerWritePageSize
  * @retval 无
  */
void SPI_FLASH_PageWrite(uint8_t* pBuffer, uint32_t WriteAddr, uint16_t NumByteToWrite,SPI_HandleTypeDef* hspi)
{
	/*写指令开启*/
	SPI_FLASH_WriteEnable(hspi);
	/*首先拉低片选信号,选择FLASH: CS低电平*/
	SPI_FLASH_CS_LOW();
	/* 写页写指令*/
  SPI_FLASH_SendByte(W25X_PageProgram,hspi);
	/*写入要写入的地址*/
  /*发送写地址的高位*/
  SPI_FLASH_SendByte((WriteAddr & 0xFF0000) >> 16,hspi);
  /*发送写地址的中位*/
  SPI_FLASH_SendByte((WriteAddr & 0xFF00) >> 8,hspi);
  /*发送写地址的低位*/
  SPI_FLASH_SendByte(WriteAddr & 0xFF,hspi);
	
	  if(NumByteToWrite > SPI_FLASH_PerWritePageSize)
  {
     NumByteToWrite = SPI_FLASH_PerWritePageSize;
     FLASH_ERROR("SPI_FLASH_PageWrite too large!");
  }
	/* 写入数据*/
  while (NumByteToWrite--)
		{
			/* 发送当前要写入的字节数据 */
			SPI_FLASH_SendByte(*pBuffer,hspi);	
			/* 指向下一字节数据 */			
			pBuffer++;
		}
	/* 结束读取 停止信号 FLASH: CS 高电平 */
  SPI_FLASH_CS_HIGH();
  /* 等待写入完毕*/
  SPI_FLASH_WaitForWriteEnd(hspi);
}

//进入掉电模式
void SPI_Flash_PowerDown(SPI_HandleTypeDef* hspi)   
{ 
  /* 选择 FLASH: CS 低 */
  SPI_FLASH_CS_LOW();

  /* 发送 掉电 命令 */
  SPI_FLASH_SendByte(W25X_PowerDown, hspi);

  /* 停止信号  FLASH: CS 高 */
  SPI_FLASH_CS_HIGH();
}   