/* timebase.c - microsecond clock (TIM2) and RTC access. See timebase.h. */
#include "timebase.h"
#include "board.h"
#include "tim.h"
#include "rtc.h"
#include "config.h"

#define RTC_VALID_MAGIC   0x32F2u
#define BKP_REG_VALID     RTC_BKP_DR0
#define BKP_REG_BOOT_ID   RTC_BKP_DR1

static volatile uint32_t overflows;   /* times TIM2 has wrapped: the upper 32 bits */

void timebase_init(void)
{
  HAL_TIM_Base_Start_IT(&BOARD_US_TIMER_HANDLE);
}

/* TIM2 wrapped (every 71.6 minutes). HAL calls this from the TIM2 interrupt. */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim == &BOARD_US_TIMER_HANDLE) overflows++;
}

uint32_t timebase_ms(void)
{
  return HAL_GetTick();
}

uint32_t timebase_now_lo(void)
{
  return BOARD_US_TIMER_HANDLE.Instance->CNT;
}

uint64_t timebase_now_us(void)
{
  TIM_TypeDef *tim = BOARD_US_TIMER_HANDLE.Instance;
  uint32_t hi, lo, wrapped;

  do {                              /* upper, lower, upper again: retry if a wrap slipped in between */
    hi = overflows;
    lo = tim->CNT;
    wrapped = tim->SR & TIM_SR_UIF;
  } while (hi != overflows);

  /* The counter wrapped but its interrupt has not run yet (we are in a more urgent
   * interrupt, or interrupts are masked): count that wrap ourselves. */
  if (wrapped && lo < 0x80000000u) hi++;
  return ((uint64_t)hi << 32) | lo;
}

/* ---- RTC clock ---- */
static uint8_t rtc_lse;

/* CubeMX no longer starts the LSE in SystemClock_Config(): there a crystal that would not
 * start made HAL_RCC_OscConfig() fail and Error_Handler() reset the board every 5 s, before
 * the debug UART was up, so a part needed only for timestamps stopped all logging.
 * Here it gets the same 5 s once, and on failure the RTC runs from LSI instead. */
int timebase_rtc_clock_select(void)
{
  RCC_PeriphCLKInitTypeDef clk = {0};

  HAL_PWR_EnableBkUpAccess();
  if (__HAL_RCC_GET_RTC_SOURCE() == RCC_RTCCLKSOURCE_LSE && __HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY)) {
    rtc_lse = 1;                          /* still running from before the reset: touch nothing */
  } else {
    __HAL_RCC_LSEDRIVE_CONFIG(RCC_LSEDRIVE_LOW);
    __HAL_RCC_LSE_CONFIG(RCC_LSE_ON);
    uint32_t t0 = HAL_GetTick();
    while (!__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) && HAL_GetTick() - t0 < RTC_LSE_START_MS) {}
    rtc_lse = __HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) ? 1 : 0;
    if (!rtc_lse) __HAL_RCC_LSE_CONFIG(RCC_LSE_OFF);   /* else the clock switch below waits for it again */
  }
  /* A different source than last boot resets the backup domain: the time and the boot ID
   * register are lost (the boot ID then comes from the card). LSI is already on for the IWDG. */
  clk.PeriphClockSelection = RCC_PERIPHCLK_RTC;
  clk.RTCClockSelection = rtc_lse ? RCC_RTCCLKSOURCE_LSE : RCC_RTCCLKSOURCE_LSI;
  if (HAL_RCCEx_PeriphCLKConfig(&clk) != HAL_OK) return -1;
  __HAL_RCC_RTC_ENABLE();
  __HAL_RCC_RTCAPB_CLK_ENABLE();
  /* HAL_RTC_Init() calls the generated HAL_RTC_MspInit() only in state RESET. That MSP
   * selects the clock CubeMX was told about, which would undo the choice above. */
  hrtc.State = HAL_RTC_STATE_READY;
  return 0;
}

/* 1 Hz calendar: clock / (AsynchPrediv + 1) / (SynchPrediv + 1). */
int timebase_rtc_clock_finish(void)
{
  uint32_t synch = rtc_lse ? 255u : 249u;  /* 32768 or 32000 Hz / 128 */

  if (hrtc.Init.AsynchPrediv == 127u && hrtc.Init.SynchPrediv == synch) return 0;
  hrtc.Init.AsynchPrediv = 127u;
  hrtc.Init.SynchPrediv = synch;
  return HAL_RTC_Init(&hrtc) == HAL_OK ? 0 : -1;
}

int timebase_rtc_on_lse(void)
{
  return rtc_lse;
}

int timebase_rtc_is_valid(void)
{
  return HAL_RTCEx_BKUPRead(&hrtc, BKP_REG_VALID) == RTC_VALID_MAGIC;
}

void timebase_rtc_read(rtc_civil_t *c)
{
  RTC_TimeTypeDef t;
  RTC_DateTypeDef d;

  HAL_RTC_GetTime(&hrtc, &t, RTC_FORMAT_BIN);
  HAL_RTC_GetDate(&hrtc, &d, RTC_FORMAT_BIN);   /* must follow GetTime: it unlocks the registers */
  c->year = (uint16_t)(2000 + d.Year);
  c->month = d.Month;
  c->day = d.Date;
  c->hour = t.Hours;
  c->minute = t.Minutes;
  c->second = t.Seconds;
}

void timebase_rtc_write(const rtc_civil_t *c)
{
  RTC_TimeTypeDef t = {0};
  RTC_DateTypeDef d = {0};

  t.Hours = c->hour;
  t.Minutes = c->minute;
  t.Seconds = c->second;
  d.Year = (uint8_t)(c->year - 2000);
  d.Month = c->month;
  d.Date = c->day;
  d.WeekDay = RTC_WEEKDAY_MONDAY;     /* not used */
  HAL_RTC_SetTime(&hrtc, &t, RTC_FORMAT_BIN);
  HAL_RTC_SetDate(&hrtc, &d, RTC_FORMAT_BIN);
  HAL_RTCEx_BKUPWrite(&hrtc, BKP_REG_VALID, RTC_VALID_MAGIC);
}

uint32_t timebase_boot_id_get(void)
{
  return HAL_RTCEx_BKUPRead(&hrtc, BKP_REG_BOOT_ID);
}

void timebase_boot_id_set(uint32_t id)
{
  HAL_RTCEx_BKUPWrite(&hrtc, BKP_REG_BOOT_ID, id);
}
