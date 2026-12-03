/* board.c - board bring-up that CubeMX does not generate. See board.h. */
#include "board.h"
#include "config.h"
#include "comp.h"
#include "iwdg.h"

#define STACK_FILL       0xA5u
#define STACK_FILL_WORD  0xA5A5A5A5u
#define STACK_SCAN_WORDS 128u          /* per board_stack_scan_step(): 512 bytes, ~40 us at -O0 */

/* From the linker script: the end of our variables, and the space reserved for a heap.
 * Above those, everything up to the top of RAM is stack, which grows downwards.
 * Rounded up to a word so the scan can compare whole words. */
extern uint8_t _end, _Min_Heap_Size;
#define STACK_BOTTOM ((uint32_t *)(((uintptr_t)&_end + (uintptr_t)&_Min_Heap_Size + 3u) & ~(uintptr_t)3u))

static const char *reset_cause = "?";

void board_init(void)
{
  uint32_t csr = RCC->CSR;
  uint32_t *p, *sp = (uint32_t *)(__get_MSP() - 64u);

  /* Paint the unused stack so board_stack_free() can tell how deep it ever got. */
  for (p = STACK_BOTTOM; p < sp; p++) *p = STACK_FILL_WORD;

  /* Why did we reset? Most specific cause first; then clear the flags for next time. */
  if (csr & RCC_CSR_IWDGRSTF)      reset_cause = "IWDG";
  else if (csr & RCC_CSR_WWDGRSTF) reset_cause = "WWDG";
  else if (csr & RCC_CSR_SFTRSTF)  reset_cause = "SW";
  else if (csr & RCC_CSR_LPWRRSTF) reset_cause = "LPWR";
  else if (csr & RCC_CSR_OBLRSTF)  reset_cause = "OBL";
  else if (csr & RCC_CSR_BORRSTF)  reset_cause = "POR";
  else if (csr & RCC_CSR_PINRSTF)  reset_cause = "PIN";
  __HAL_RCC_CLEAR_RESET_FLAGS();

  /* Let the watchdog pause while the CPU is halted in the debugger. */
  __HAL_DBGMCU_FREEZE_IWDG();

  HAL_NVIC_SetPriority(COMP1_2_3_IRQn,     BOARD_IRQ_PRIO_POWERFAIL, 0);
  HAL_NVIC_SetPriority(FDCAN2_IT0_IRQn,    BOARD_IRQ_PRIO_CAN, 0);
  HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, BOARD_IRQ_PRIO_SD_DMA, 0);   /* SPI1 RX */
  HAL_NVIC_SetPriority(DMA1_Channel2_IRQn, BOARD_IRQ_PRIO_SD_DMA, 0);   /* SPI1 TX */
  HAL_NVIC_SetPriority(TIM2_IRQn,          BOARD_IRQ_PRIO_US_TIMER, 0);
  HAL_NVIC_SetPriority(DMA1_Channel3_IRQn, BOARD_IRQ_PRIO_DBG_UART, 0); /* USART2 TX */
  HAL_NVIC_SetPriority(USART2_IRQn,        BOARD_IRQ_PRIO_DBG_UART, 0);

#if BOARD_HAS_CARD_DETECT
  {
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    gpio.Pin = BOARD_SD_CD_PIN;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(BOARD_SD_CD_PORT, &gpio);
  }
#endif
}

/* ---- Stack use ----
 * The deepest the stack ever got is the lowest byte above STACK_BOTTOM that is no longer
 * the fill pattern. Scanning all ~55 KB at once took ~4.6 ms (at -O0) and held up the CAN
 * job every time the stats line was printed, so the scan is spread over many calls. */
static const uint32_t *scan_at;        /* next word to look at; 0 = start a new pass */
static uint32_t stack_free_bytes;      /* result of the last finished pass */

void board_stack_scan_step(void)
{
  const uint32_t *top = (const uint32_t *)__get_MSP();   /* never scan into the live stack */
  const uint8_t *b;
  uint32_t n;

  if (!scan_at) scan_at = STACK_BOTTOM;
  for (n = 0; n < STACK_SCAN_WORDS; n++, scan_at++) {
    if (scan_at < top && *scan_at == STACK_FILL_WORD) continue;
    b = (const uint8_t *)scan_at;      /* the first touched byte is somewhere in this word */
    while (b < (const uint8_t *)(scan_at + 1) && *b == STACK_FILL) b++;
    stack_free_bytes = (uint32_t)(b - (const uint8_t *)STACK_BOTTOM);
    scan_at = 0;                       /* pass finished: start over next time */
    return;
  }
}

uint32_t board_stack_free(void)
{
  return stack_free_bytes;
}

/* ---- Card detect ---- */
int board_card_present(void)
{
#if BOARD_HAS_CARD_DETECT
  return HAL_GPIO_ReadPin(BOARD_SD_CD_PORT, BOARD_SD_CD_PIN) == BOARD_SD_CD_PRESENT_LEVEL;
#else
  return 1;
#endif
}

/* ---- Power-fail ---- */
static volatile uint8_t pf_pending;

void board_powerfail_init(void)
{
#if PF_ENABLED
  if (HAL_COMP_Start(&hcomp1) != HAL_OK) return;
  /* Right after start-up the output is not valid yet (the VREFINT scaler is still
   * starting; on the Nucleo it read high, then fell). Let it settle, then take the real
   * level, which also overrides any trip the settling edge caused. */
  HAL_Delay(2);
  /* Already low (a brown-out, or a supply that is still rising): treat it as a trip, so
   * nothing is written to the card until the rail has been good for a while. */
  pf_pending = !board_power_good();
#endif
}

int board_power_good(void)
{
#if PF_ENABLED
  /* Non-inverted output: high while PA1 is above VREFINT. */
  return HAL_COMP_GetOutputLevel(&hcomp1) == COMP_OUTPUT_LEVEL_HIGH;
#else
  return 1;
#endif
}

int board_powerfail_pending(void)
{
  return pf_pending;
}

void board_powerfail_clear(void)
{
  pf_pending = 0;
}

void board_powerfail_simulate(void)
{
  pf_pending = 1;
}

/* COMP1 output fell (the rail dropped below the trip point). Priority 5, the most urgent
 * interrupt in the firmware. Only a flag: the logger may be in the middle of a FatFs call,
 * and it is the only code allowed to touch the card. */
void HAL_COMP_TriggerCallback(COMP_HandleTypeDef *hcomp)
{
  if (hcomp == &hcomp1) pf_pending = 1;
}

const char *board_reset_cause(void)
{
  return reset_cause;
}

void board_watchdog_kick(void)
{
  HAL_IWDG_Refresh(&hiwdg);
}

void board_fatal(void)
{
  __disable_irq();
  led_set(LED_FAULT, 1);
  for (;;) { }
}
