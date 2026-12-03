/**
  * config.h - every tunable number in the firmware (architecture v2, section 10).
  * Measurements from the dev board should only ever change this file.
  */
#ifndef CONFIG_H
#define CONFIG_H

#include "board.h"

/* ---- CAN ---- */
/* The rover bus rate is NOT confirmed yet: the Jetson bring-up scripts use 125 kbit/s and
 * drive-swerve uses 1.25 Mbit/s. A node at the wrong rate that is allowed to drive the bus
 * sends error frames and can disturb every other board, so until the rate is agreed the real
 * board only listens (CAN_LISTEN_ONLY). */
#define CAN_BITRATE_BPS           1000000   /* set to the agreed rover bus rate */
#define CAN_BITRATE_CONFIRMED     0         /* set to 1 once CAN_BITRATE_BPS is checked against the rover bus */
#ifdef BOARD_NUCLEO
#define CAN_LOOPBACK              1         /* internal loopback: no transceiver or second node needed */
#define CAN_LISTEN_ONLY           0
#else
#define CAN_LOOPBACK              0         /* the real bus. Never loopback on the rover: nothing would reach it */
/* Bus monitoring mode: the controller never drives the bus (no ACK, no error frames, no
 * transmit), so a wrong CAN_BITRATE_BPS can only spoil this board's own log. Logging needs
 * nothing more. Set to 0 only when the rate is confirmed and the board must transmit
 * (chapter 7). Note: on a bus with only the Jetson and this board, nobody ACKs the Jetson. */
#define CAN_LISTEN_ONLY           1
#endif
#if !CAN_LOOPBACK && !CAN_LISTEN_ONLY && !CAN_BITRATE_CONFIRMED
#error "CAN_BITRATE_BPS is not confirmed against the rover bus: keep CAN_LISTEN_ONLY 1, or confirm the rate"
#endif
#define CAN_TX_QUEUE_LEN          32
#define CAN_RX_RING_FRAMES        512
#define CAN_BUSOFF_RESTART_MS     100

/* ---- Logging ---- */
#define LOG_RING_RECORDS          3072      /* 48 KB of 16 B records; resize from measured SD stalls */
#define JSON_STAGING_BYTES        4096      /* multiple of 512 */
#define LOG_FLUSH_INTERVAL_MS     1000      /* max data lost on a power cut */
#define TIME_RECORD_INTERVAL_MS   1000
#ifdef BOARD_NUCLEO
/* The dev card is 2 GB, so the spec sizes (1 GB per part, 2 GB free) can never fit.
 * Small parts also exercise the "next part" path every couple of minutes. */
#define LOG_PREALLOC_MB           16
#define LOG_MIN_FREE_MB           64
#else
#define LOG_PREALLOC_MB           1024      /* per file part */
#define LOG_MIN_FREE_MB           2048
#endif

/* ---- RTC ---- */
#define RTC_LSE_START_MS          5000      /* how long the 32.768 kHz crystal gets to start (as the HAL) */

/* ---- SD card ---- */
#define SD_SPI_INIT_HZ            332000    /* APB2 85 MHz / 256; must be 400 kHz or less */
#define SD_SPI_FAST_HZ            21250000  /* APB2 85 MHz / 4 */
#define SD_WRITE_TIMEOUT_MS       500
#define SD_MAX_RECOVERIES         3         /* tries before FAULT */
#define SD_FAULT_RETRY_MS         10000
#define SD_INSERT_DEBOUNCE_MS     200       /* card-detect pin must hold a new level this long */
#define SD_NO_CARD_RETRY_MS       1000      /* no card-detect pin: how often to look for a card */

/* ---- Power-fail ---- */
/* COMP1 compares PA1 (the input rail through a divider) against VREFINT (1.212 V typ).
 * The trip point is fixed by the divider, so the schematic must use
 * ratio = 1.212 V / PF_TRIP_INPUT_MV: about 0.269 for 4.5 V (e.g. 27k over 10k).
 * On the Nucleo PA1 (A1) floats, so power-fail detection is off unless A1 is wired:
 * jumper A1 to 3V3 and build with -DPF_ENABLED=1; pulling A1 to GND then acts as a power cut. */
#ifndef PF_ENABLED
#ifdef BOARD_NUCLEO
#define PF_ENABLED                0
#else
#define PF_ENABLED                1
#endif
#endif
#define PF_TRIP_INPUT_MV          4500      /* input voltage that triggers shutdown (set by the divider) */
#define PF_RECOVER_MS             1000      /* power must be back this long before logging restarts */

/* ---- Status, watchdog ---- */
#define STATS_PRINT_MS            5000
#define WATCHDOG_TIMEOUT_MS       2000      /* set by the IWDG prescaler/reload in CubeMX */

/* ---- Test aids ---- */
/* Fake CAN frames sent per millisecond in loopback (0 = off). 2 = 2,000 frames/s, 8 = 8,000. */
#define TEST_GEN_FRAMES_PER_MS    0

#endif /* CONFIG_H */
