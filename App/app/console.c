/**
  * console.c - line commands on the debug UART (ST-LINK virtual COM port, 115200 8N1).
  *
  *   help                          list the commands
  *   time                          show the RTC time
  *   time 2026-12-02 18:30:00      set the RTC (UTC; a 'T' instead of the space and a
  *                                 trailing 'Z' are accepted too)
  *   time 1796236200               set the RTC from Unix seconds
  *   pf                            act as if the power-fail comparator tripped (bench test)
  *
  * tools/settime.py sets the time from the PC's clock.
  *
  * Setting the time writes a "tset" line to the log (old and new Unix seconds), so a
  * reader can see the jump in "rtc". Runs from status_poll(): never touches the card.
  */
#include "app_main.h"
#include "board.h"
#include "config.h"
#include "dbg_uart.h"
#include "fmt.h"
#include "logrec.h"
#include "timebase.h"
#include "timekeeping.h"
#include <string.h>

#define LINE_MAX     64
#define UNIX_2000    946684800u     /* 2000-01-01 00:00:00, the RTC's first second */
#define UNIX_2100    4102444800u    /* 2100-01-01 00:00:00, one past its last */

static char line[LINE_MAX];
static size_t line_len;

static char *put2(char *p, uint32_t v)          /* two digits, zero-padded */
{
  *p++ = (char)('0' + v / 10 % 10);
  *p++ = (char)('0' + v % 10);
  return p;
}

static char *put_civil(char *p, uint32_t unix_s)
{
  rtc_civil_t c;

  tk_unix_to_civil(unix_s, &c);
  p = fmt_u32(p, c.year);   *p++ = '-';
  p = put2(p, c.month);     *p++ = '-';
  p = put2(p, c.day);       *p++ = ' ';
  p = put2(p, c.hour);      *p++ = ':';
  p = put2(p, c.minute);    *p++ = ':';
  p = put2(p, c.second);
  return p;
}

/* Read exactly n digits. Returns the new position, or 0 if they are not all digits. */
static const char *get_digits(const char *s, int n, uint32_t *out)
{
  uint32_t v = 0;

  while (n--) {
    if (*s < '0' || *s > '9') return 0;
    v = v * 10 + (uint32_t)(*s++ - '0');
  }
  *out = v;
  return s;
}

/* "YYYY-MM-DD HH:MM:SS" (or with 'T', optional 'Z'), or plain Unix seconds.
 * Returns 0 and the Unix time, or -1 if it is not a valid time from 2000 to 2099. */
static int parse_time(const char *s, uint32_t *unix_s)
{
  rtc_civil_t c, back;
  uint32_t y, mo, d, h, mi, se, v = 0;
  size_t n = strlen(s), i;

  for (i = 0; i < n && s[i] >= '0' && s[i] <= '9'; i++) {}
  if (i == n) {                               /* all digits: Unix seconds */
    if (n == 0 || n > 10) return -1;
    for (i = 0; i < n; i++) {
      if (v > (UNIX_2100 - 9u) / 10u) return -1;
      v = v * 10 + (uint32_t)(s[i] - '0');
    }
    if (v < UNIX_2000 || v >= UNIX_2100) return -1;
    *unix_s = v;
    return 0;
  }

  if (!(s = get_digits(s, 4, &y)) || *s++ != '-' || !(s = get_digits(s, 2, &mo)) || *s++ != '-'
      || !(s = get_digits(s, 2, &d)) || (*s != ' ' && *s != 'T') || !(s = get_digits(s + 1, 2, &h))
      || *s++ != ':' || !(s = get_digits(s, 2, &mi)) || *s++ != ':' || !(s = get_digits(s, 2, &se))) return -1;
  if (*s == 'Z') s++;
  if (*s != '\0') return -1;
  if (y < 2000 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 59) return -1;

  c.year = (uint16_t)y; c.month = (uint8_t)mo; c.day = (uint8_t)d;
  c.hour = (uint8_t)h;  c.minute = (uint8_t)mi; c.second = (uint8_t)se;
  *unix_s = tk_civil_to_unix(&c);
  tk_unix_to_civil(*unix_s, &back);           /* catches 31 April, 29 February 2027, ... */
  return (back.month == c.month && back.day == c.day) ? 0 : -1;
}

static void cmd_show_time(void)
{
  char out[112], *p = out;

  p = fmt_str(p, "time: ");
  if (timebase_rtc_is_valid()) {
    uint32_t now = tk_rtc_unix();
    p = put_civil(p, now);
    p = fmt_str(p, " UTC (unix ");
    p = fmt_u32(p, now);
    p = fmt_str(p, ")");
  } else {
    p = fmt_str(p, "not set (use: time YYYY-MM-DD HH:MM:SS)");
  }
  p = fmt_str(p, timebase_rtc_on_lse() ? ", RTC on the 32.768 kHz crystal\r\n" : ", RTC on LSI (drifts a few %)\r\n");
  dbg_write(out, (size_t)(p - out));
}

static void cmd_set_time(const char *arg)
{
  char out[112], *p = out;
  uint32_t new_s, old_s;
  log_rec_t rec;

  if (parse_time(arg, &new_s) != 0) {
    dbg_puts("time: expected YYYY-MM-DD HH:MM:SS (UTC, 2000-2099) or Unix seconds\r\n");
    return;
  }
  old_s = timebase_rtc_is_valid() ? tk_rtc_unix() : 0;
  tk_rtc_set_unix(new_s);
  logrec_tset(&rec, timebase_now_lo(), old_s, new_s);

  p = fmt_str(p, "time set: ");
  p = put_civil(p, new_s);
  p = fmt_str(p, " UTC");
  if (old_s) {
    p = fmt_str(p, " (was ");
    p = put_civil(p, old_s);
    p = fmt_str(p, ")");
  }
  p = fmt_str(p, can_task_log(&rec) ? "\r\n" : "; log ring full, tset line lost\r\n");
  dbg_write(out, (size_t)(p - out));
}

static void cmd_pf(void)
{
  board_powerfail_simulate();
  dbg_puts(PF_ENABLED ? "pf: simulated power failure; logging resumes once the rail has been good for a while\r\n"
                      : "pf: simulated power failure (comparator off in this build); logging resumes shortly\r\n");
}

static void run(char *cmd)
{
  char *arg;

  while (*cmd == ' ') cmd++;
  arg = strchr(cmd, ' ');
  if (arg) {
    *arg++ = '\0';
    while (*arg == ' ') arg++;
  }

  if (strcmp(cmd, "time") == 0) {
    if (arg && *arg) cmd_set_time(arg);
    else cmd_show_time();
  } else if (strcmp(cmd, "pf") == 0) {
    cmd_pf();
  } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
    dbg_puts("commands:\r\n"
             "  time                      show the RTC time\r\n"
             "  time YYYY-MM-DD HH:MM:SS  set the RTC (UTC)\r\n"
             "  time <unix seconds>       set the RTC\r\n"
             "  pf                        simulate a power failure\r\n");
  } else if (*cmd) {
    dbg_puts("unknown command (try: help)\r\n");
  }
}

void console_poll(void)
{
  int c;
  char ch;

  while ((c = dbg_getc()) >= 0) {
    if (c == '\r' || c == '\n') {
      if (line_len) {
        dbg_puts("\r\n");
        line[line_len] = '\0';
        line_len = 0;
        run(line);
      }
      continue;
    }
    if (c == '\b' || c == 0x7F) {             /* backspace / delete */
      if (line_len) {
        line_len--;
        dbg_puts("\b \b");
      }
      continue;
    }
    if (c < 0x20 || c > 0x7E || line_len >= LINE_MAX - 1) continue;
    ch = (char)c;
    line[line_len++] = ch;
    dbg_write(&ch, 1);                        /* echo, for terminals without local echo */
  }
}
