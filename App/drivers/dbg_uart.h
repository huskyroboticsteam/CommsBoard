/**
  * dbg_uart.h - debug text over USART2 (the ST-LINK virtual COM port on the Nucleo).
  * Out: text goes into a buffer and is sent by DMA in the background, so printing never
  * blocks. If the buffer is full, the extra text is thrown away.
  * In: each received byte is taken by the USART interrupt into a small buffer; bytes
  * that arrive while it is full are thrown away.
  */
#ifndef DBG_UART_H
#define DBG_UART_H

#include <stddef.h>

void dbg_init(void);                 /* also starts receiving */
void dbg_write(const char *text, size_t len);
void dbg_puts(const char *text);     /* printf() also ends up here, through __io_putchar */
int dbg_getc(void);                  /* next received byte, or -1 if none (main loop only) */

#endif /* DBG_UART_H */
