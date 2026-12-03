/**
  * board.h - the one file that knows which board this is: pins, peripherals and
  * interrupt priorities. Moving from the Nucleo to the real board changes this file
  * (and the CubeMX .ioc it mirrors) and nothing else.
  *
  * Pin labels (LED_HB_Pin, SD_CS_Pin, ...) come from CubeMX through main.h.
  */
#ifndef BOARD_H
#define BOARD_H

/* Which board this build is for. Pass -DBOARD_COMMS_V1 to the compiler for the real
 * board; with no flag it is the Nucleo dev board. */
#if !defined(BOARD_NUCLEO) && !defined(BOARD_COMMS_V1)
#define BOARD_NUCLEO
#endif

#include "main.h"

#if defined(BOARD_NUCLEO)
#define BOARD_NAME "NUCLEO"
#else
#define BOARD_NAME "COMMS_V1"
#endif

/* Peripheral handles (declared in the CubeMX-generated headers) */
#define BOARD_CAN_HANDLE      hfdcan2
#define BOARD_SD_SPI_HANDLE   hspi1
#define BOARD_DBG_UART_HANDLE huart2
#define BOARD_US_TIMER_HANDLE htim2    /* 32-bit, 1 MHz */

/* RAM that DMA cannot reach: the CCM SRAM, which the linker maps right after SRAM2. */
#define BOARD_CCM_START       0x20018000u

/* Interrupt priorities (architecture v2, section 3). Lower number = more urgent.
 * The same values are set in CubeMX; board_init() applies these so that this file
 * stays the one place to look. */
#define BOARD_IRQ_PRIO_POWERFAIL  5
#define BOARD_IRQ_PRIO_CAN        6
#define BOARD_IRQ_PRIO_SD_DMA     7
#define BOARD_IRQ_PRIO_CARDDETECT 8
#define BOARD_IRQ_PRIO_US_TIMER   9
#define BOARD_IRQ_PRIO_DBG_UART   10

/* Card detect: the socket's switch on PB0, with the pull-up on (CubeMX does not set this
 * pin up; board_init() does). The Nucleo has no socket switch wired by default, so there a
 * missing card is noticed by it not answering instead. Build with -DBOARD_HAS_CARD_DETECT=1
 * to use PB0 (A3) on the Nucleo too: tie A3 to GND for "card in". */
#ifndef BOARD_HAS_CARD_DETECT
#if defined(BOARD_NUCLEO)
#define BOARD_HAS_CARD_DETECT 0
#else
#define BOARD_HAS_CARD_DETECT 1
#endif
#endif
#define BOARD_SD_CD_PORT          GPIOB
#define BOARD_SD_CD_PIN           GPIO_PIN_0
#define BOARD_SD_CD_PRESENT_LEVEL GPIO_PIN_RESET   /* the switch shorts to GND with a card in */

/* LEDs */
typedef enum { LED_HB = 0, LED_CAN, LED_SD, LED_FAULT, LED_COUNT } led_t;
void led_set(led_t led, int on);
void led_toggle(led_t led);

void board_init(void);                   /* priorities, debug freeze, reset cause, card-detect pin */

/* Stack use. board_stack_scan_step() looks at a few hundred bytes per call (status_poll
 * calls it every 100 ms), so measuring never holds up the main loop; board_stack_free()
 * returns the result of the last finished pass (0 until the first pass, ~11 s). */
void board_stack_scan_step(void);
uint32_t board_stack_free(void);         /* bytes of the main stack that have never been used */

/* Card detect: 1 = the socket says a card is in (raw, not debounced). Always 1 without a
 * card-detect pin. */
int board_card_present(void);

/* Power-fail (COMP1). board_powerfail_init() starts the comparator when PF_ENABLED. Its
 * interrupt only sets a flag: whoever owns the card acts on it.
 *  board_power_good()       - 1 = the input rail is above the trip point right now
 *  board_powerfail_pending()- 1 = it dropped below the trip point since the last clear
 *  board_powerfail_clear()  - forget a trip (call once power is back)
 *  board_powerfail_simulate() - behave as if the comparator tripped (bench testing) */
void board_powerfail_init(void);
int board_power_good(void);
int board_powerfail_pending(void);
void board_powerfail_clear(void);
void board_powerfail_simulate(void);

/* Short critical sections: mask all interrupts, then put the mask back as it was. */
static inline uint32_t board_irq_lock(void)
{
  uint32_t primask = __get_PRIMASK();
  __disable_irq();
  return primask;
}
static inline void board_irq_unlock(uint32_t primask)
{
  __set_PRIMASK(primask);
}
const char *board_reset_cause(void);     /* "POR", "PIN", "IWDG", "SW", ... for the log header */
void board_watchdog_kick(void);
void board_fatal(void);                  /* fault LED on, stop; the watchdog then resets us */

#endif /* BOARD_H */
