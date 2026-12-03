/**
  * logger.c - the only code that touches FatFs and the SD card.
  *
  * Each call to logger_poll() does one step: it takes binary records from the log ring,
  * formats each as one JSON line, packs whole lines into 512-byte blocks in a staging
  * buffer, and writes the buffer when it is full or once a second.
  *
  * There are two staging buffers. While one is being written to the card, the SD driver
  * keeps calling our wait hook, and the hook formats the records that arrive meanwhile
  * into the other one. So formatting uses the time the card would otherwise make us wait.
  *
  * A card write can take a long time. While the SD driver waits on the card it calls
  * app_yield(), which keeps CAN routing running. If the card is missing, slow or broken,
  * the ring fills, and can_task drops and counts.
  *
  *   INIT ----> OPEN ----> LOGGING --(part full)--> OPEN
  *     |          |           |
  *     |          +--> CARD_FULL (no room for a new part)
  *     +-- fails 3 times --> FAULT --(every 10 s)--> INIT
  *     +-- nothing answers (no card-detect pin) --> NO_CARD --(every 1 s)--> INIT
  *
  *   any state --(card-detect pin: card out)--> NO_CARD --(card in, debounced)--> INIT
  *   any state --(power-fail)--> SHUTDOWN --(power good for PF_RECOVER_MS)--> INIT
  *
  * Card removal: with a card-detect pin, the debounced pin decides. Without one (the
  * Nucleo), a card that does not answer at all at start-up is "no card", not a fault.
  * The open file is abandoned without writing (the card is gone); what was staged is
  * lost. The next part starts with "recover", then "card_out" and "card_in" lines.
  *
  * Power-fail: the comparator interrupt only sets a flag. The logger notices it between
  * steps, never in the middle of a FatFs call, formats what fits into the staging buffer,
  * adds a "powerfail" line, writes it, closes the file and then leaves the card alone.
  * Records still in the ring after that are lost with the power. The time this takes is
  * kept in stats.shutdown_us: the hold-up time the hardware has to give us.
  */
#include "app_main.h"
#include "board.h"
#include "config.h"
#include "jsonl.h"
#include "sd_spi.h"
#include "storage.h"
#include "timebase.h"
#include "timekeeping.h"
#include <string.h>

#if __has_include("version.h")
#include "version.h"      /* written by tools/gen_version.sh before each build */
#endif
#ifndef FW_GIT_HASH
#define FW_GIT_HASH "unknown"
#endif

#define RETRY_DELAY_MS  200     /* between card start-up tries */

/* Records carry only the low 32 bits of the microsecond clock, so a record's age can be
 * worked out only while it is under 2^31 us (35.8 minutes) old. While nothing is being
 * written (no card, card fault, card full), records older than this are thrown away and
 * counted, well before their timestamps would turn ambiguous. */
#define STALE_AGE_US    (30u * 60u * 1000000u)

static char stage_buf[2][JSON_STAGING_BYTES];
static jsonl_stage_t stages[2];
static jsonl_stage_t *fill = &stages[0];   /* the buffer lines are being added to */
static int writing;                        /* the other buffer is on its way to the card right now */
static logger_stats_t stats;
static uint32_t seq;            /* "n" of the next line; runs on across parts */
static uint64_t part_bytes;     /* written to the current part, header included */
static uint32_t last_flush_ms;
static uint32_t boot_rtc;       /* RTC time when this boot started logging */
static int boot_rtc_ok;
static int recovering;          /* the next part opens after a fault, a card change or a power-fail */
static int init_tries;          /* failed card start-ups in a row */
static uint32_t wait_start_ms;  /* when the current retry delay, fault or wait for a card began */
static uint32_t stale_pending;  /* stale records thrown away and not yet reported in the log */

/* Card presence */
static int card_mounted;        /* a card has been mounted since we last lost one */
static int from_no_card;        /* the next successful mount is a card coming back */
static int cd_stable = 1;       /* debounced card-detect pin: 1 = card in (always 1 without a pin) */
#if BOARD_HAS_CARD_DETECT
static int cd_raw;
static uint32_t cd_change_ms;
#endif
static int card_out_pending, card_in_pending;   /* events not yet written, with their times */
static uint64_t card_out_us, card_in_us;

/* Power-fail */
static int pf_good_seen;        /* SHUTDOWN: power has been good since pf_good_ms */
static uint32_t pf_good_ms;

/* Debounce the card-detect pin. Cheap (one pin read), so it also runs from the SD wait
 * hook, which lets a card pulled mid-write be noticed during that write. */
static void cd_update(void)
{
#if BOARD_HAS_CARD_DETECT
  int raw = board_card_present();
  uint32_t now = timebase_ms();

  if (raw != cd_raw) {
    cd_raw = raw;
    cd_change_ms = now;
  } else if (raw != cd_stable && now - cd_change_ms >= SD_INSERT_DEBOUNCE_MS) {
    cd_stable = raw;
  }
#endif
}

/* The SD driver calls this whenever the card answers: we are alive. */
static void sd_progress(void)
{
  wdg_checkin();
}

void logger_get_stats(logger_stats_t *out)
{
  *out = stats;
}

static void enter_fault(void)
{
  storage_close();
  stages[0].len = stages[1].len = 0;    /* whatever was staged is lost with the card */
  writing = 0;
  stats.state = LOGGER_FAULT;
  stats.faults++;
  recovering = 1;
  wait_start_ms = timebase_ms();
}

/* No card in the socket. Anything open is abandoned: the card is gone, so writing to
 * it (even closing the file) would only time out. */
static void enter_no_card(void)
{
  storage_abandon();
  stages[0].len = stages[1].len = 0;
  writing = 0;
  if (card_mounted) {           /* we had a card: that is a removal, worth a line in the log */
    card_mounted = 0;
    stats.card_removals++;
    if (!card_out_pending) {
      card_out_pending = 1;
      card_out_us = timebase_now_us();
    }
    recovering = 1;
  }
  from_no_card = 1;
  stats.state = LOGGER_NO_CARD;
  wait_start_ms = timebase_ms();
}

/* A card operation failed. If the socket says the card is out, it was pulled: that is
 * not a card fault. */
static void op_failed(void)
{
  if (!board_card_present()) enter_no_card();
  else enter_fault();
}

/* Turn waiting records into JSON lines in the fill buffer. Stops when the ring is empty
 * or the buffer is full (returns 1), leaving the record that did not fit in the ring.
 * Only touches the ring and RAM, never the card, so the SD wait hook may call it. */
static int format_records(void)
{
  char line[JSONL_MAX_LINE];
  const log_rec_t *rec;
  uint64_t now = timebase_now_us();
  uint32_t n = 0;
  size_t len;

  while ((rec = ringbuf_peek(&log_ring)) != 0) {
    if ((++n & 0xFF) == 0) now = timebase_now_us();     /* keep "now" fresh during long drains */
    len = jsonl_format(line, stats.boot_id, seq, tk_extend_us(now, rec->t_us), rec);
    if (!jsonl_stage_add(fill, line, len)) return 1;
    ringbuf_drop(&log_ring);
    seq++;
    stats.lines++;
    if (writing) stats.lines_during_write++;
  }
  return 0;
}

/* The SD driver calls this over and over while it waits on the card. */
static void sd_wait(void)
{
  app_yield();                      /* CAN routing and status must not wait for the card */
  cd_update();
  if (writing) format_records();    /* fill the second buffer while the first is written */
}

/* Write the fill buffer to the card. Returns 0 on success.
 * With use_wait set, records that arrive during the write are formatted into the other
 * buffer, which then becomes the fill buffer. */
static int flush(int use_wait)
{
  jsonl_stage_t *out = fill;
  int res;

  last_flush_ms = timebase_ms();
  if (out->len == 0) return 0;
  jsonl_stage_pad(out);
  fill = (out == &stages[0]) ? &stages[1] : &stages[0];   /* empty: its own write finished earlier */
  writing = use_wait;
  led_set(LED_SD, 1);
  res = storage_write(out->buf, (uint32_t)out->len);
  led_set(LED_SD, 0);
  writing = 0;
  /* Chapter 6: a write slower than SD_WRITE_TIMEOUT_MS goes to RECOVER instead. */
  if (res != 0) return -1;
  stats.bytes += out->len;
  part_bytes += out->len;
  out->len = 0;
  return 0;
}

/* Add one of the logger's own lines. 0 = added, -1 = the fill buffer is full. */
static int put_line(const char *line, size_t len)
{
  return jsonl_stage_add(fill, line, len) ? 0 : -1;
}

/* A record the logger writes itself (not from the ring), stamped t_us. The line is only
 * counted once it is in the buffer, so a caller may flush and try again. */
static int put_own_at(log_rec_t *rec, uint64_t t_us)
{
  char line[JSONL_MAX_LINE];

  rec->t_us = (uint32_t)t_us;
  if (put_line(line, jsonl_format(line, stats.boot_id, seq, t_us, rec)) != 0) return -1;
  seq++;
  stats.lines++;
  return 0;
}

static int put_own(log_rec_t *rec)
{
  return put_own_at(rec, timebase_now_us());
}

static int put_sys_at(uint8_t event, uint64_t t_us)
{
  log_rec_t rec;

  logrec_sys(&rec, 0, event);
  return put_own_at(&rec, t_us);
}

static int put_sys(uint8_t event)
{
  return put_sys_at(event, timebase_now_us());
}

/* Throw away records too old to timestamp (see STALE_AGE_US). Only runs while the
 * logger is not draining the ring, so it never races the normal reader: it IS the reader. */
static void drop_stale(void)
{
  const log_rec_t *oldest;
  uint32_t now = timebase_now_lo();

  /* Signed age: a record stamped just after "now" was read is fresh, not ancient. */
  while ((oldest = ringbuf_peek(&log_ring)) != 0 && (int32_t)(now - oldest->t_us) > (int32_t)STALE_AGE_US) {
    ringbuf_drop(&log_ring);
    stale_pending++;
    stats.stale_dropped++;
  }
}

/* INIT: start the card, mount it, work out the boot ID and check free space. */
static void do_init(void)
{
  uint32_t free_mb, card_max, id;
  int res;

  if (init_tries && timebase_ms() - wait_start_ms < RETRY_DELAY_MS) return;   /* between tries */
  res = storage_mount(&free_mb, &card_max);
#if !BOARD_HAS_CARD_DETECT
  if (res == STORAGE_NO_CARD) {         /* nothing answered: no card, not a broken one */
    init_tries = 0;
    enter_no_card();
    return;
  }
#endif
  if (res != 0) {
    wait_start_ms = timebase_ms();
    if (++init_tries >= SD_MAX_RECOVERIES) { init_tries = 0; op_failed(); }
    return;
  }
  init_tries = 0;
  card_mounted = 1;
  if (from_no_card) {           /* a card arrived after we had none */
    from_no_card = 0;
    card_in_pending = 1;
    card_in_us = timebase_now_us();
  }

  if (stats.boot_id == 0) {
    /* Once per boot: 1 + the larger of the backup register and the highest ID on the
     * card, so it survives both a dead RTC battery and a swapped card. */
    id = timebase_boot_id_get();
    if (card_max > id) id = card_max;
    stats.boot_id = id + 1;
    timebase_boot_id_set(stats.boot_id);
    boot_rtc_ok = timebase_rtc_is_valid();
    boot_rtc = boot_rtc_ok ? tk_rtc_unix() : 0;
  }
  stats.state = (free_mb < LOG_MIN_FREE_MB) ? LOGGER_CARD_FULL : LOGGER_OPEN;
}

/* OPEN: create and preallocate the next part, with its header block. */
static void do_open(void)
{
  jsonl_hdr_t hdr = { FW_GIT_HASH, BOARD_NAME, stats.boot_id, board_reset_cause(),
                      boot_rtc, boot_rtc_ok, CAN_BITRATE_BPS, CAN_LOOPBACK };

  if (stats.part >= 99) {                   /* file names only have two digits for the part */
    stats.state = LOGGER_CARD_FULL;         /* stop here; retrying could never succeed */
    return;
  }
  /* Both buffers are empty here, so the fill buffer doubles as scratch for the header block. */
  fill->len = jsonl_format_header(fill->buf, fill->cap, &hdr);
  jsonl_stage_pad(fill);
  stats.part++;                             /* used up even if the open fails: a retry never reuses a name */
  if (storage_open_part(stats.boot_id, stats.part, LOG_PREALLOC_MB, fill->buf) != 0) {
    fill->len = 0;
    op_failed();
    return;
  }
  stats.bytes += fill->len;
  part_bytes = fill->len;
  fill->len = 0;
  last_flush_ms = timebase_ms();
  stats.state = LOGGER_LOGGING;
  /* The buffer is empty, so these few lines always fit. */
  if (put_sys(recovering ? LOGREC_EV_RECOVER : LOGREC_EV_START) != 0) { enter_fault(); return; }
  recovering = 0;
  if (card_out_pending) {
    if (put_sys_at(LOGREC_EV_CARD_OUT, card_out_us) != 0) { enter_fault(); return; }
    card_out_pending = 0;
  }
  if (card_in_pending) {
    if (put_sys_at(LOGREC_EV_CARD_IN, card_in_us) != 0) { enter_fault(); return; }
    card_in_pending = 0;
  }
  if (stale_pending) {          /* say how many records were thrown away while we were down */
    log_rec_t rec;

    logrec_drop(&rec, 0, stale_pending);
    if (put_own(&rec) != 0) { enter_fault(); return; }
    stale_pending = 0;
  }
}

/* Power is failing. Save what can be saved quickly, then leave the card alone. */
static void enter_shutdown(void)
{
  uint32_t t0 = timebase_now_lo();
  int ok = 1;

  if (stats.state == LOGGER_LOGGING) {
    format_records();                       /* the last buffer: whatever fits in it */
    if (put_sys(LOGREC_EV_POWERFAIL) != 0) {  /* full: write it, then the line goes in the other */
      ok = flush(0) == 0 && put_sys(LOGREC_EV_POWERFAIL) == 0;
    }
    ok = ok && flush(0) == 0;
  }
  if (ok) storage_close();                  /* updates the directory entry, then FatFs is idle */
  else storage_abandon();                   /* the card is not taking writes: do not wait on it */
  stages[0].len = stages[1].len = 0;
  writing = 0;
  stats.shutdown_us = timebase_now_lo() - t0;
  stats.powerfails++;
  stats.state = LOGGER_SHUTDOWN;
  recovering = 1;
  pf_good_seen = 0;
  led_set(LED_SD, 0);
}

/* SHUTDOWN: wait until power has been good for PF_RECOVER_MS (a dip that came back),
 * then start the card again and carry on in a new part. */
static void do_shutdown(void)
{
  uint32_t now = timebase_ms();

  if (!board_power_good()) {
    pf_good_seen = 0;
    return;
  }
  if (!pf_good_seen) {
    pf_good_seen = 1;
    pf_good_ms = now;
    return;
  }
  if (now - pf_good_ms < PF_RECOVER_MS) return;
  /* Clear first, then look again: a trip that lands between the check above and the
   * clear would otherwise be forgotten while the rail is falling. */
  board_powerfail_clear();                  /* a new trip after this sends us back here */
  if (!board_power_good()) {
    board_powerfail_simulate();             /* still a trip: stay down */
    pf_good_seen = 0;
    return;
  }
  init_tries = 0;
  stats.state = LOGGER_INIT;
}

/* LOGGING: drain the ring into JSON lines; write full buffers, and at least once a second. */
static void do_logging(void)
{
  const uint64_t part_size = (uint64_t)LOG_PREALLOC_MB * 1024 * 1024;
  int full;

  for (;;) {
    if (board_powerfail_pending() || !cd_stable) return;   /* logger_poll() deals with it */
    full = format_records();

    /* This part is nearly full: finish it and start the next one. Nothing is formatted
     * during this last write, so both buffers are empty when the next part opens. */
    if (part_bytes + fill->len + 2 * JSON_STAGING_BYTES > part_size) {
      if (flush(0) != 0) { op_failed(); return; }
      storage_close();
      stats.state = LOGGER_OPEN;
      return;
    }
    if (!full) break;
    if (flush(1) != 0) { op_failed(); return; }       /* the wait hook fills the other buffer meanwhile */
  }
  if (timebase_ms() - last_flush_ms >= LOG_FLUSH_INTERVAL_MS && flush(1) != 0) op_failed();
}

void logger_init(void)
{
  static const SD_Hooks hooks = { sd_wait, sd_progress };

  SD_SetHooks(&hooks);
  jsonl_stage_init(&stages[0], stage_buf[0], sizeof stage_buf[0]);
  jsonl_stage_init(&stages[1], stage_buf[1], sizeof stage_buf[1]);
#if BOARD_HAS_CARD_DETECT
  cd_stable = cd_raw = board_card_present();    /* at start-up the pin is taken as it is */
  cd_change_ms = timebase_ms();
#endif
  stats.state = LOGGER_INIT;
}

void logger_poll(void)
{
  cd_update();

  /* Power-fail and card removal win over whatever the logger was doing. Both are only
   * acted on here, between steps, never inside a FatFs call. */
  if (stats.state != LOGGER_SHUTDOWN && board_powerfail_pending()) enter_shutdown();
  else if (!cd_stable && stats.state != LOGGER_NO_CARD && stats.state != LOGGER_SHUTDOWN) enter_no_card();

  if (stats.state != LOGGER_LOGGING) drop_stale();

  switch (stats.state) {
  case LOGGER_INIT:
    do_init();
    break;
  case LOGGER_OPEN:
    do_open();
    break;
  case LOGGER_LOGGING:
    do_logging();
    break;
  case LOGGER_FAULT:
    /* Nothing is read from the ring, so it fills and can_task counts what is lost. */
    if (timebase_ms() - wait_start_ms >= SD_FAULT_RETRY_MS) stats.state = LOGGER_INIT;
    break;
  case LOGGER_CARD_FULL:
    break;                      /* stays here: old files are never deleted automatically */
  case LOGGER_NO_CARD:
#if BOARD_HAS_CARD_DETECT
    if (cd_stable) stats.state = LOGGER_INIT;                 /* the pin says a card is in */
#else
    if (timebase_ms() - wait_start_ms >= SD_NO_CARD_RETRY_MS) stats.state = LOGGER_INIT;   /* look again */
#endif
    break;
  case LOGGER_SHUTDOWN:
    do_shutdown();
    break;
  }
}
