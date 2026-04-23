/* boot main.c 中最小调用示例 */

#include "main.h"
#include "boot_upgrade.h"

int main(void)
{
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();

    /* Boot 入口只做一件事：根据参数区决定
     * 1) 擦除待升级槽
     * 2) 拷贝 pending -> run
     * 3) 未确认次数超限则回滚 current_slot -> run
     * 4) 最后跳转到 APP_RUN_ADDR
     */
    Boot_Process();

    while (1)
    {
    }
}
