/******************** (C) COPYRIGHT 2023 SONiX *******************************
* COMPANY:		SONiX
* DATE:				2023/11
* AUTHOR:			SA1
* IC:					SN32F400
*____________________________________________________________________________
*	REVISION	Date				User		Description
*	1.0				2023/11/06	SA1			First version released
*	1.1				2024			FIX			- App_Run() moved outside timer_1ms_flag block
*																- Update_Display() alarm state fix
*																- current_sec incremented properly
*	1.2				2024			FIX			- Digital_Scan() moved into 1ms timer
*																- DEBUG_FAST = 0
*	1.3				2024			FIX			- EEPROM validate range (0xFF check)
*	1.4				2024			FIX			- Magic byte: phân biệt EEPROM chưa ghi vs có giá trị cũ
*																  Nếu magic byte không khớp → reset alarm về 00:00
*	1.5				2026			UPDATE		- Thêm nháy LED (P3.9 / LED7) báo trạng thái cài đặt
*____________________________________________________________________________
*****************************************************************************/

/*_____ I N C L U D E S ____________________________________________________*/
#include <SN32F400.h>
#include <SN32F400_Def.h>
#include "..\Driver\GPIO.h"
#include "..\Driver\WDT.h"
#include "..\Driver\I2C.h"
#include "..\Driver\CT16B1.h"
#include "..\Driver\CT16B0.h"
#include "..\Driver\Utility.h"
#include "..\Module\EEPROM.h"
#include "..\Module\Segment.h"
#include "..\Module\KeyScan.h"
#include "..\Module\Buzzer.h"
#include "app_keymap.h"

/*_____ D E C L A R A T I O N S ____________________________________________*/
void PFPA_Init(void);
void NotPinOut_GPIO_init(void);
void App_Init(void);
void App_Run(void);
void Process_Key(uint16_t key);
void Update_Display(void);
void Blink_Segments(void);
void Save_Alarm_To_EEPROM(void);
void Load_Alarm_From_EEPROM(void);

/*_____ D E F I N I T I O N S ______________________________________________*/

/* === KHAI BÁO CHÂN ĐIỀU KHIỂN LED THEO PHẦN CỨNG CỦA BẠN === */
/* Nếu compiler báo lỗi thiếu SET_LED7_ON, bạn có thể thay bằng:
   #define LED_ON()  (SN_GPIO3->DATA_b.DATA9 = 0) // (hoặc = 1 tùy mạch active low/high) */
#define LED_ON    SET_LED6_ON
#define LED_OFF   SET_LED6_OFF
/* ================================================================= */

#define STATE_NORMAL        0
#define STATE_SETUP_HOUR    1
#define STATE_SETUP_MIN     2
#define STATE_ALARM_HOUR    3
#define STATE_ALARM_MIN     4

#define EEPROM_ALARM_HOUR_ADDR   0x00
#define EEPROM_ALARM_MIN_ADDR    0x01
#define EEPROM_ALARM_SEC_ADDR    0x02
#define EEPROM_MAGIC_ADDR        0x03
#define EEPROM_MAGIC_VALUE       0xA5

#define TIMEOUT_30S  30000

#define DEBUG_FAST 0

uint8_t current_hour = 0;
uint8_t current_min  = 0;
uint8_t current_sec  = 0;

uint8_t alarm_hour = 0;
uint8_t alarm_min  = 0;
uint8_t alarm_sec  = 0;

uint8_t  app_state       = STATE_NORMAL;
uint8_t  edit_position   = 0;

uint16_t timeout_counter = 0;
uint8_t  blink_enable    = 0;
uint8_t  blink_state     = 0;
uint32_t blink_timer     = 0;

uint8_t  alarm_triggered = 0;
uint32_t alarm_duration  = 0;
uint8_t  buzzer_request  = 0;
uint16_t buzzer_timer    = 0;

uint16_t second_counter = 0;
uint32_t last_1ms = 0;

/* Các biến quản lý chớp nháy đèn LED báo trạng thái */
uint16_t led_blink_timer = 0;
uint8_t  led_current_state = 0;

#define EEPROM_WRITE_ADDR  0xa0
#define EEPROM_READ_ADDR   0xa1

void TimeBase_Update(void)
{
    if(sys_tick_ms - last_1ms >= 1)
    {
        last_1ms += 1;
        timer_1ms_flag = 1;
    }
}

int main(void)
{
    SystemInit();
    SystemCoreClockUpdate();

    PFPA_Init();
    NotPinOut_GPIO_init();

    SN_SYS0->EXRSTCTRL_b.RESETDIS = 0;

    GPIO_Init();
    WDT_Init();
    I2C0_Init();

    CT16B0_Init();
    SN_PFPA->CT16B0_b.PWM0 = 1;

    CT16B1_Init();

    App_Init();

    while(1)
    {
        __WDT_FEED_VALUE;

        TimeBase_Update();

        if(timer_1ms_flag)
        {
            timer_1ms_flag = 0;
            timeout_counter++;

            /* 1 digit/ms → full refresh 4ms → 4 digit sáng đều */
            Digital_Scan();

            /* ==========================================
             * XỬ LÝ NHÁY ĐÈN BÁO TRẠNG THÁI CÀI ĐẶT
             * ========================================== */
            if(app_state != STATE_NORMAL) 
            {
                // Đang trong chức năng (SW3 hoặc SW16) -> Nháy đèn chu kỳ 1s
                led_blink_timer++;
                if(led_blink_timer >= 500) // 500ms Sáng, 500ms Tắt
                {
                    led_blink_timer = 0;
                    led_current_state = !led_current_state; // Đảo trạng thái
                    
                    if(led_current_state) {
                        LED_ON;  // Bật LED
                    } else {
                        LED_OFF; // Tắt LED
                    }
                }
            }
            else 
            {
                // Ở ngoài chức năng (màn hình chính) -> Tắt đèn hoàn toàn
                LED_OFF;
                led_blink_timer = 0;
                led_current_state = 0;
            }
            /* ========================================== */

            /* --- Buzzer countdown --- */
            if(buzzer_timer > 0)
            {
                buzzer_timer--;
                if(buzzer_timer == 0) Buzzer_Off();
            }

            /* --- Second tick (mỗi 1000ms) --- */
            second_counter++;
            if(second_counter >= 1000)
            {
                second_counter = 0;

                current_sec++;
                if(current_sec >= 60)
                {
                    current_sec = 0;
                    current_min++;
                    if(current_min >= 60)
                    {
                        current_min = 0;
                        current_hour++;
                        if(current_hour >= 24) current_hour = 0;
                    }
                }

                /* --- Alarm check --- */
                if(current_hour == alarm_hour &&
                   current_min  == alarm_min  &&
                   current_sec  == 0          &&
                   alarm_triggered == 0)
                {
                    alarm_triggered = 1;
                    alarm_duration  = 0;
                }

                if(alarm_triggered)
                {
                    // Nếu đã đếm đủ 5 giây thì tắt báo thức
                    if(alarm_duration >= 5)
                    {
                        alarm_triggered = 0;
                        alarm_duration  = 0;
                    }
                    else
                    {
                        // Cài timer còi kêu 500ms (0.5s). 
                        // 500ms còn lại của 1 giây còi sẽ tự tắt nhờ khối lệnh giảm buzzer_timer ở trên.
                        buzzer_timer = 500;
                        Buzzer_On(0);
                        
                        // Tăng biến đếm giây
                        alarm_duration++;
                    }
                }
            }

            /* --- Timeout về STATE_NORMAL sau 30s không bấm phím --- */
            if(app_state != STATE_NORMAL)
            {
                if(timeout_counter >= TIMEOUT_30S)
                {
                    timeout_counter = 0;
                    app_state = STATE_NORMAL;
                    buzzer_timer = 300;
                    Buzzer_On(0);
                }
            }

        } /* end if(timer_1ms_flag) */

        App_Run();
    }
}

/*****************************************************************************
* Function		: NotPinOut_GPIO_init
*****************************************************************************/
void NotPinOut_GPIO_init(void)
{
#if (PKG == SN32F405)
    SN_GPIO0->CFG = 0x00A008AA;
    SN_GPIO1->CFG = 0x000000AA;
    SN_GPIO3->CFG = 0x0002AAAA;
#elif (PKG == SN32F403)
    SN_GPIO0->CFG = 0x00A000AA;
    SN_GPIO1->CFG = 0x000000AA;
    SN_GPIO2->CFG = 0x000A82AA;
    SN_GPIO3->CFG = 0x0000AAA8;
#endif
}

/*****************************************************************************
* Function		: App_Init
*****************************************************************************/
void App_Init(void)
{
    /* Cấu hình chân P3.9 output mode để điều khiển LED7 (đóng vai trò LED0/báo trạng thái) */
    SN_GPIO3->MODE_b.MODE9 = 1;	
    LED_OFF; // Đảm bảo lúc mới khởi động đèn tắt

    current_hour = 0;
    current_min  = 0;
    current_sec  = 0;
    second_counter = 0;

    Load_Alarm_From_EEPROM();

    app_state       = STATE_NORMAL;
    edit_position   = 0;
    timeout_counter = 0;

    alarm_triggered = 0;
    alarm_duration  = 0;

    Digital_DisplayDEC(0);
}

/*****************************************************************************
* Function		: App_Run
*****************************************************************************/
void App_Run(void)
{
    uint16_t key;

    key = KeyScan();
    if(key)
    {
        Process_Key(key);
        timeout_counter = 0;
    }

    Update_Display();
    Blink_Segments();
}

/*****************************************************************************
* Function		: Process_Key
*****************************************************************************/
void Process_Key(uint16_t key)
{
    switch(key)
    {
        case KEY_SW3:
            buzzer_timer = 300;
            Buzzer_On(0);
            if(app_state == STATE_NORMAL)
                app_state = STATE_SETUP_HOUR;
            else if(app_state == STATE_SETUP_HOUR)
                app_state = STATE_SETUP_MIN;
            else if(app_state == STATE_SETUP_MIN)
            {
                app_state = STATE_NORMAL;
                buzzer_timer = 300;
                Buzzer_On(0);
            }
            break;

        case KEY_SW16:
            buzzer_timer = 300;
            Buzzer_On(0);
            if(app_state == STATE_NORMAL)
                app_state = STATE_ALARM_HOUR;
            else if(app_state == STATE_ALARM_HOUR)
                app_state = STATE_ALARM_MIN;
            else if(app_state == STATE_ALARM_MIN)
            {
                Save_Alarm_To_EEPROM();
                app_state = STATE_NORMAL;
                buzzer_timer = 300;
                Buzzer_On(0);
            }
            break;

        case KEY_SW6:
            buzzer_timer = 300;
            Buzzer_On(0);
            if(app_state == STATE_SETUP_HOUR)
            {
                current_hour++;
                if(current_hour >= 24) current_hour = 0;
            }
            else if(app_state == STATE_SETUP_MIN)
            {
                current_min++;
                if(current_min >= 60) current_min = 0;
            }
            else if(app_state == STATE_ALARM_HOUR)
            {
                alarm_hour++;
                if(alarm_hour >= 24) alarm_hour = 0;
            }
            else if(app_state == STATE_ALARM_MIN)
            {
                alarm_min++;
                if(alarm_min >= 60) alarm_min = 0;
            }
            break;

        case KEY_SW10:
            buzzer_timer = 300;
            Buzzer_On(0);
            if(app_state == STATE_SETUP_HOUR)
            {
                if(current_hour == 0) current_hour = 23;
                else current_hour--;
            }
            else if(app_state == STATE_SETUP_MIN)
            {
                if(current_min == 0) current_min = 59;
                else current_min--;
            }
            else if(app_state == STATE_ALARM_HOUR)
            {
                if(alarm_hour == 0) alarm_hour = 23;
                else alarm_hour--;
            }
            else if(app_state == STATE_ALARM_MIN)
            {
                if(alarm_min == 0) alarm_min = 59;
                else alarm_min--;
            }
            break;
    }
}

/*****************************************************************************
* Function		: Update_Display
*****************************************************************************/
void Update_Display(void)
{
    uint8_t display_hour = current_hour;
    uint8_t display_min  = current_min;

    if(app_state == STATE_ALARM_HOUR || app_state == STATE_ALARM_MIN)
    {
        display_hour = alarm_hour;
        display_min  = alarm_min;
    }

    Display_HH(display_hour);
    Display_MM(display_min);
    Display_Dot();
}

/*****************************************************************************
* Function		: Blink_Segments
*****************************************************************************/
void Blink_Segments(void)
{
    if(app_state == STATE_NORMAL) return;

    if(sys_tick_ms - blink_timer >= 500)
    {
        blink_timer = sys_tick_ms;
        blink_state = !blink_state;
    }

    if(app_state == STATE_SETUP_HOUR || app_state == STATE_ALARM_HOUR)
    {
        if(blink_state)
        {
            segment_buff[0] = 0;
            segment_buff[1] = 0;
        }
    }
    else if(app_state == STATE_SETUP_MIN || app_state == STATE_ALARM_MIN)
    {
        if(blink_state)
        {
            segment_buff[2] = 0;
            segment_buff[3] = 0;
        }
    }
}

/*****************************************************************************
* Function		: Save_Alarm_To_EEPROM
* Note			: Ghi magic byte cùng lúc để đánh dấu EEPROM đã được khởi tạo
*****************************************************************************/
void Save_Alarm_To_EEPROM(void)
{
    uint8_t magic = EEPROM_MAGIC_VALUE;

    eeprom_write(EEPROM_WRITE_ADDR, EEPROM_ALARM_HOUR_ADDR, &alarm_hour, 1);
    eeprom_write(EEPROM_WRITE_ADDR, EEPROM_ALARM_MIN_ADDR,  &alarm_min,  1);
    alarm_sec = 0;
    eeprom_write(EEPROM_WRITE_ADDR, EEPROM_ALARM_SEC_ADDR,  &alarm_sec,  1);
    eeprom_write(EEPROM_WRITE_ADDR, EEPROM_MAGIC_ADDR,      &magic,      1);
}

/*****************************************************************************
* Function		: Load_Alarm_From_EEPROM
*****************************************************************************/
void Load_Alarm_From_EEPROM(void)
{
    uint8_t magic = 0;

    eeprom_read(EEPROM_READ_ADDR, EEPROM_MAGIC_ADDR, &magic, 1);

    if(magic != EEPROM_MAGIC_VALUE)
    {
        /* EEPROM chưa được ghi bởi app này → dùng giá trị mặc định */
        alarm_hour = 0;
        alarm_min  = 0;
        alarm_sec  = 0;
        return;
    }

    /* Magic byte hợp lệ → đọc alarm đã lưu */
    eeprom_read(EEPROM_READ_ADDR, EEPROM_ALARM_HOUR_ADDR, &alarm_hour, 1);
    eeprom_read(EEPROM_READ_ADDR, EEPROM_ALARM_MIN_ADDR,  &alarm_min,  1);
    eeprom_read(EEPROM_READ_ADDR, EEPROM_ALARM_SEC_ADDR,  &alarm_sec,  1);

    /* Validate thêm để chắc chắn */
    if(alarm_hour >= 24) alarm_hour = 0;
    if(alarm_min  >= 60) alarm_min  = 0;
    if(alarm_sec  >= 60) alarm_sec  = 0;
}

/*****************************************************************************
* Function		: HardFault_Handler
*****************************************************************************/
void HardFault_Handler(void)
{
    NVIC_SystemReset();
}