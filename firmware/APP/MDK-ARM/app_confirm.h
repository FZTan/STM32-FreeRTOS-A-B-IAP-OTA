#ifndef __APP_CONFIRM_H
#define __APP_CONFIRM_H

#include "stm32f4xx_hal.h"
#include "boot_param.h"
#include "iap_def.h"
#include "cmsis_os.h"
#include <boot_param.h>

void App_ConfirmUpgradeIfNeeded(void);

#endif
