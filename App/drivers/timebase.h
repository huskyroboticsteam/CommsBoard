/**
  * timebase.h - the clocks:
  *  - a microsecond clock: TIM2 free-running at 1 MHz, extended to 64 bits;
  *  - the RTC (wall-clock time), plus the backup registers that survive a reset.
  *
  * This header has no HAL types, so services can include it and be faked in PC tests.
  */
#ifndef TIMEBASE_H
#define TIMEBASE_H

#include <stdint.h>

void timebase_init(void);            /* start TIM2 */
uint64_t timebase_now_us(void);      /* microseconds since boot; safe in the main loop and interrupts */
uint32_t timebase_now_lo(void);      /* low 32 bits only: one register read, for interrupts */
uint32_t timebase_ms(void);          /* milliseconds since boot (wraps after 49 days): for timeouts */

/* Calendar time as the RTC holds it (UTC, years 2000-2099). */
typedef struct { uint16_t year; uint8_t month, day, hour, minute, second; } rtc_civil_t;

int  timebase_rtc_is_valid(void);    /* has the time been set since the RTC last lost power? */
void timebase_rtc_read(rtc_civil_t *c);
void timebase_rtc_write(const rtc_civil_t *c);   /* also marks the time valid */

/* RTC clock: the 32.768 kHz crystal (LSE) if it starts, else the internal LSI (~32 kHz,
 * a few % off), so a dead crystal costs accurate time instead of the whole board.
 * Called from MX_RTC_Init(): _select() before HAL_RTC_Init(), _finish() right after. */
int  timebase_rtc_clock_select(void);   /* 0 = ok */
int  timebase_rtc_clock_finish(void);   /* 0 = ok: prescalers match the chosen clock */
int  timebase_rtc_on_lse(void);         /* 1 = crystal, 0 = LSI fallback */

uint32_t timebase_boot_id_get(void); /* last boot ID, kept in a backup register */
void timebase_boot_id_set(uint32_t id);

#endif /* TIMEBASE_H */
