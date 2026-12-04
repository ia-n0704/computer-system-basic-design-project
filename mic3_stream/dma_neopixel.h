#pragma once
#include <Adafruit_NeoPixel.h>
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"

// Keep Adafruit's pixel/color helpers, but send a complete frame through the S3 DMA.
// Arduino's normal NeoPixel backend uses one non-DMA RMT block and interrupt refill.
// A full-frame DMA buffer avoids stale/repeated symbols when other peripherals run.
class DmaNeoPixel final : public Adafruit_NeoPixel {
 public:
  DmaNeoPixel(uint16_t count, int16_t gpio, neoPixelType format)
      : Adafruit_NeoPixel(count, gpio, format) {}

  bool beginDma() {
    Adafruit_NeoPixel::begin();
    if (!pixels || numBytes > MAX_BYTES) return false;
    rmt_tx_channel_config_t cfg = {};
    cfg.gpio_num = static_cast<gpio_num_t>(pin);
    cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    cfg.resolution_hz = 10000000;
    cfg.mem_block_symbols = DMA_SYMBOLS;  // entire RGB/RGBW frame; S3 DMA requires <=2047
    cfg.trans_queue_depth = 1;
    cfg.intr_priority = 3;
    cfg.flags.with_dma = true;
    esp_err_t err = rmt_new_tx_channel(&cfg, &channel);
    if (err == ESP_OK) {
      rmt_copy_encoder_config_t enc = {};
      err = rmt_new_copy_encoder(&enc, &encoder);
    }
    if (err == ESP_OK) err = rmt_enable(channel);
    if (err != ESP_OK) {
      Serial.printf("!! LED DMA init failed: %s\n", esp_err_to_name(err));
      if (encoder) { rmt_del_encoder(encoder); encoder = nullptr; }
      if (channel) { rmt_del_channel(channel); channel = nullptr; }
      return false;
    }
    Serial.printf("[led] RMT DMA ready: GPIO%d, %u pixels, %u symbols\n", pin, numPixels(), unsigned(DMA_SYMBOLS));
    return true;
  }

  void show() {
    if (!channel || !encoder || !pixels || numBytes > MAX_BYTES) return;
    size_t n = 0;
    for (size_t b = 0; b < numBytes; ++b) {
      for (int bit = 7; bit >= 0; --bit) {
        const bool one = pixels[b] & (1u << bit);
        symbols[n].level0 = 1;
        symbols[n].duration0 = one ? 8 : 4;  // same 100ns-tick waveform as Adafruit backend
        symbols[n].level1 = 0;
        symbols[n].duration1 = one ? 4 : 8;
        ++n;
      }
    }
    symbols[n].level0 = symbols[n].level1 = 0;
    symbols[n].duration0 = symbols[n].duration1 = 1500;  // 300us low latch/reset
    ++n;
    rmt_transmit_config_t cfg = {};
    esp_err_t err = rmt_transmit(channel, encoder, symbols, n * sizeof(symbols[0]), &cfg);
    if (err == ESP_OK) err = rmt_tx_wait_all_done(channel, 100);
    if (err != ESP_OK) {
      Serial.printf("!! LED DMA send failed: %s\n", esp_err_to_name(err));
      // Stop before modifying this buffer again; never leave a pending transfer using it.
      rmt_disable(channel);
      rmt_enable(channel);
    }
  }

 private:
  static constexpr size_t MAX_BYTES = 41 * 4;
  static constexpr size_t DMA_SYMBOLS = 1536;
  static_assert(DMA_SYMBOLS >= MAX_BYTES * 8 + 1 && DMA_SYMBOLS <= 2046 && DMA_SYMBOLS % 2 == 0,
                "RMT DMA buffer must fit the complete frame and S3 descriptor limits");
  rmt_channel_handle_t channel = nullptr;
  rmt_encoder_handle_t encoder = nullptr;
  alignas(4) rmt_symbol_word_t symbols[MAX_BYTES * 8 + 1] = {};
};
