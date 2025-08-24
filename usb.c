/*
 * The MIT License (MIT)
 *
 * Copyright (c) 2019 Ha Thach (tinyusb.org)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#include "bsp/board_api.h"
#include "tusb.h"

#include "cdc_device.h"
#include "tusb_fifo.h"

/* Blink pattern
 * - 250 ms  : device not mounted
 * - 1000 ms : device mounted
 * - 2500 ms : device is suspended
 */
enum {
  BLINK_NOT_MOUNTED = 250,
  BLINK_MOUNTED = 1000,
  BLINK_SUSPENDED = 2500,
};

enum result {
  LED_ON,
  LED_OFF,
  FAILURE,
};

static uint32_t blink_interval_ms = BLINK_NOT_MOUNTED;

static void led_blinking_task(void);
static void cdc_task(void);

static bool search_and_replace_stx(char *buffer, uint32_t *count);
static void move_data(char *dst, char *src, uint32_t count);
static enum result parse(char *buffer, int total);

int main(void) {
  board_init();

  // init device stack on configured roothub port
  tusb_rhport_init_t dev_init = {
    .role = TUSB_ROLE_DEVICE,
    .speed = TUSB_SPEED_AUTO
  };
  tusb_init(BOARD_TUD_RHPORT, &dev_init);

  if (board_init_after_tusb) {
    board_init_after_tusb();
  }

  while (1) {
    tud_task(); // tinyusb device task
    cdc_task();
  }
}

// Invoked when device is mounted
void tud_mount_cb(void) {
  blink_interval_ms = BLINK_MOUNTED;
}

// Invoked when device is unmounted
void tud_umount_cb(void) {
  blink_interval_ms = BLINK_NOT_MOUNTED;
}

//--------------------------------------------------------------------+
// USB CDC
//--------------------------------------------------------------------+

// Led 1 CR を受信すると LED On
// Led 0 CR を受信すると LED Off

// 文字列の先頭は大文字の 'L' でなければならない

const char START_OF_TEXT = 'L';

const int COMMAND_LENGTH = 6;

uint8_t buf[2][64];

int wp[2] = {0};
int total[2] = {0};

const char* led_on = "Led On";
const char* led_off = "Led Off";

static void cdc_task(void) {
  uint8_t itf;
  char buffer[64];
  for (itf = 0; itf < CFG_TUD_CDC; itf++) {
    while (tud_cdc_n_available(itf)) {

      uint32_t count = tud_cdc_n_read(itf, buffer, sizeof(buffer));

      // さすがに tud_cdc_n_read() はそのまま使いたい
      // もし途中に'L'の文字があった場合でも、'L'の文字から受信するし始めるように調整する
      bool b = search_and_replace_stx(buffer, &count);

      if (b) {
        move_data(&buf[itf][0], buffer, count); // 先頭 or 仕切り直し
      } else {
        move_data(&buf[itf][wp[itf]], buffer, count);
      }

      if (buf[itf][0] != START_OF_TEXT) {
        wp[itf] = 0;
        continue;
      }
      wp[itf] += count;
      total[itf] += count;
      if (6 <= total[itf]) {
        enum result r = parse(&buf[itf][0], total[itf]);
        if (r == LED_ON) {
          board_led_write(1);
          tud_cdc_n_write_str(itf, led_on);
        } else if (r == LED_OFF) {
          board_led_write(0);
          tud_cdc_n_write_str(itf, led_off);
        }
        tud_cdc_n_write_flush(itf);

        wp[itf] = 0;
        total[itf] = 0;
      }
    }
  }
}

// もしバッファの途中に先頭を示す文字'L'を見つけたら、やり直しする
static bool search_and_replace_stx(char *buffer, uint32_t *count) {
  char buf2[64];
  
  for (int i = 0; i < *count; i++) {
    if (i == 0) {
      if (buffer[0] == START_OF_TEXT) {
        if (*count < COMMAND_LENGTH) {
          if (buffer[--*count] == '\r') {
              *count--;   // 文中の改行コードは捨てる
          }
        }
        return true;
      }
    } else {
      if (buffer[i] == START_OF_TEXT) {
        for (int j = 0; j < *count - i; j++) {
          buf2[j] = buffer[i + j];
        }
        *count = *count - i;
        for (int k = 0; k < *count; k++) {
          buffer[k] = buf2[k];
          if (buffer[k] == '\r') {
            if (k < COMMAND_LENGTH) {
              *count = k;   // 文中の改行コードは捨てる
            }
            return true;
          }
        }
        return true;
      }
    }
  }
  return false;
}

// 単純コピー
static void move_data(char *dst, char *src, uint32_t count) {
  for (int i = 0; i < count; i++) {
    dst[i] = src[i];
  }
}

// 解析
static enum result parse(char *buffer, int total) {
  if (buffer[0] != START_OF_TEXT) {
    return FAILURE;
  }
  buffer[5] = '\0';
  if (strcmp("Led 1", buffer) == 0) {
    return LED_ON;
  } else {
    if (strcmp("Led 0", buffer) == 0) {
      return LED_OFF;
    }
  }
  return FAILURE;
}

// Invoked when cdc when line state changed e.g connected/disconnected
// Use to reset to DFU when disconnect with 1200 bps
void tud_cdc_line_state_cb(uint8_t instance, bool dtr, bool rts) {
  (void)rts;

  // DTR = false is counted as disconnected
  if (!dtr) {
    // touch1200 only with first CDC instance (Serial)
    if (instance == 0) {
      cdc_line_coding_t coding;
      tud_cdc_get_line_coding(&coding);
      if (coding.bit_rate == 1200) {
        if (board_reset_to_bootloader) {
          board_reset_to_bootloader();
        }
      }
    }
  }
}
