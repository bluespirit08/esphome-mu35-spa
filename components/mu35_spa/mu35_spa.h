#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// mu35_spa — man-in-the-middle controller for MU-35 spa boards with a KS-01 panel
//
// The ESP sits in the (cut) red wire between the KS-01 panel and the MU-35
// main board. Every byte from the panel is forwarded by an IRAM interrupt
// straight into the TX FIFO (latency ~1 byte, 10 417 baud 8N1). While forwarding,
// a few bits are rewritten to apply the state requested by Home Assistant.
//
//   R0: 0x02 Jet 1, 0x04 Jet 2, 0x08 Jet 3, 0x10 Bubble, 0x20 circulation pump
//   R1: 0x01 light on, 0x04 colour cycle, 0x02 ozone
//   R4: setpoint in °C
//
// Principle "last change wins": the ESP keeps a desired state. A change made on
// the panel is adopted, a change from Home Assistant as well. The MU-35 always
// receives the desired state.
//
// Safety logic running on the ESP (independent of Home Assistant):
//   - heat demand reported on the green wire -> circulation pump forced on,
//     plus a run-on time (the MU-35 does NOT start the pump by itself)
//   - ozone only while the circulation pump runs, never with a jet, max time
//   - jet max time
//   - standalone mode: if the panel is silent for > 1.5 s, the ESP sends its own
//     telegrams every 185 ms (panel unplugged / broken / ESP rebooted)
//
// Uses UART1 directly - the YAML may contain only ONE `uart:` bus (gets UART0).
// ═══════════════════════════════════════════════════════════════════════════
#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "driver/uart.h"
#include "hal/uart_ll.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "soc/interrupts.h"
#include "freertos/FreeRTOS.h"
#include <string>
#include <cmath>

namespace esphome {
namespace mu35_spa {

static const char *const TAG = "mu35_spa";
static const uart_port_t SPA_UART = UART_NUM_1;
static const uint32_t RING = 1024;           // power of two
static const uint32_t FRAME_GAP_US = 3000;   // > 3 ms silence = new telegram
static const uint8_t M_R0 = 0x3E;            // controlled R0 bits (jets, bubble, pump)
static const uint8_t M_R1 = 0x07;            // controlled R1 bits (light, ozone)
static const uint8_t JETS = 0x0E;
static const uint8_t PUMP = 0x20;
static const uint8_t OZONE = 0x02;
static const uint8_t SETPOINT_MIN = 5, SETPOINT_MAX = 40;  // panel allows 7..40, MU-35 accepts 5
static const uint32_t STANDALONE_TIMEOUT_US = 1500000;    // panel silent this long -> standalone
static const uint32_t STANDALONE_PERIOD_US = 185000;      // telegram period, same as panel
static const uint8_t STANDALONE_SETPOINT = 10;            // if no panel was ever seen

class Mu35Spa : public Component {
 public:
  // ── configuration ──────────────────────────────────────────────────────────
  void set_pins(int rx, int tx) {
    rx_pin_ = rx;
    tx_pin_ = tx;
  }
  void set_baud(uint32_t b) { baud_ = b; }
  void set_ozone_max_min(uint32_t m) { ozone_max_ms_ = m * 60000UL; }
  void set_jet_max_min(uint32_t m) { jet_max_ms_ = m * 60000UL; }
  void set_pump_overrun_min(uint32_t m) { pump_overrun_ms_ = m * 60000UL; }

  // ── control (call from lambdas) ────────────────────────────────────────────
  void set_r0_bit(uint8_t bit, bool on) {
    portENTER_CRITICAL(&mux_);
    des_r0_ = on ? (uint8_t) (des_r0_ | bit) : (uint8_t) (des_r0_ & (uint8_t) ~bit);
    portEXIT_CRITICAL(&mux_);
    ESP_LOGW(TAG, "HA: R0 bit 0x%02X -> %s", bit, on ? "ON" : "OFF");
  }
  void set_r1_bits(uint8_t mask, uint8_t val) {
    portENTER_CRITICAL(&mux_);
    des_r1_ = (uint8_t) ((des_r1_ & (uint8_t) ~mask) | (val & mask));
    portEXIT_CRITICAL(&mux_);
    ESP_LOGW(TAG, "HA: R1 mask 0x%02X -> 0x%02X", mask, val & mask);
  }
  void set_setpoint(float c) {
    int v = (int) (c + 0.5f);
    if (v < SETPOINT_MIN)
      v = SETPOINT_MIN;
    if (v > SETPOINT_MAX)
      v = SETPOINT_MAX;
    portENTER_CRITICAL(&mux_);
    des_r4_ = (uint8_t) v;
    cmd_pending_ = true;  // next telegram is a command frame (R0 bit7 = 0, R2 = 00), like the panel
    portEXIT_CRITICAL(&mux_);
    ESP_LOGW(TAG, "HA: setpoint -> %d C", v);
  }
  // Power: like the panel - one transition frame (off: R0=00, on: R0=61, both R2=00),
  // then 80 (off) or E1/C1 (on) permanently.
  void set_power(bool on) {
    portENTER_CRITICAL(&mux_);
    des_pwr_ = on;
    portEXIT_CRITICAL(&mux_);
    ESP_LOGW(TAG, "HA: power -> %s", on ? "ON" : "OFF");
  }
  // Heat demand from the green wire ((G9 & 0x90) == 0x80). The MU-35 switches the
  // heater relay but NOT the circulation pump -> force pump bit while demanded,
  // plus run-on afterwards. Edge-triggered.
  void set_heat_demand(bool on) {
    if (on == heat_demand_)
      return;
    ESP_LOGW(TAG, "Heat demand %s", on ? "ON -> circulation pump forced" : "OFF -> pump run-on");
    heat_demand_ = on;
    if (on)
      pump_force_ = true;
    else if (pump_force_)
      pump_until_ms_ = millis() + pump_overrun_ms_;
  }

  // ── state (for template entities) ──────────────────────────────────────────
  bool pump_running() const { return running_ && (pump_force_ || (synced_ && (des_r0_ & PUMP))); }
  bool get_power() const { return have_pwr_ && des_pwr_; }
  bool get_r0_bit(uint8_t bit) const { return synced_ && (des_r0_ & bit); }
  bool get_r1_bit(uint8_t bit) const { return synced_ && (des_r1_ & bit); }
  // 0 = off, 1 = colour cycle, 2 = fixed colour
  int get_light() const {
    if (!synced_ || !(des_r1_ & 0x01))
      return 0;
    return (des_r1_ & 0x04) ? 1 : 2;
  }
  float get_setpoint() const { return synced_ ? (float) des_r4_ : NAN; }
  bool is_running() const { return running_; }
  bool is_standalone() const { return standalone_on_; }

  float get_setup_priority() const override { return setup_priority::BUS; }

  void setup() override {
    uart_config_t cfg = {};
    cfg.baud_rate = baud_;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_param_config(SPA_UART, &cfg) != ESP_OK ||
        uart_set_pin(SPA_UART, tx_pin_, rx_pin_, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
      ESP_LOGE(TAG, "UART1 configuration failed");
      mark_failed();
      return;
    }
    uart_dev_t *hw = UART_LL_GET_HW(1);
    uart_ll_disable_intr_mask(hw, UART_LL_INTR_MASK);
    uart_ll_rxfifo_rst(hw);
    uart_ll_txfifo_rst(hw);
    uart_ll_set_rxfifo_full_thr(hw, 1);  // interrupt after EVERY byte
    uart_ll_clr_intsts_mask(hw, UART_LL_INTR_MASK);
    esp_err_t e = esp_intr_alloc(ETS_UART1_INTR_SOURCE, ESP_INTR_FLAG_IRAM, &Mu35Spa::isr_, this, &intr_);
    if (e != ESP_OK) {
      ESP_LOGE(TAG, "esp_intr_alloc failed: %d", (int) e);
      mark_failed();
      return;
    }
    uart_ll_ena_intr_mask(hw, UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_OVF | UART_INTR_FRAM_ERR);
    ESP_LOGI(TAG, "Mirror: GPIO%d (panel) -> GPIO%d (MU-35), %u baud 8N1", rx_pin_, tx_pin_, (unsigned) baud_);
  }

  void loop() override {
    // Drain ring buffer, group into telegrams (end = 3 ms silence), log changes.
    const uint32_t head = head_;
    while (tail_ != head) {
      const uint32_t i = tail_ & (RING - 1);
      const uint8_t b = buf_[i];
      const uint32_t t = ts_[i];
      tail_++;
      if (cur_n_ > 0 && (t - cur_last_) > FRAME_GAP_US)
        flush_();
      if (cur_n_ == 0)
        cur_t0_ = t;
      if (cur_n_ < sizeof(cur_))
        cur_[cur_n_] = b;
      cur_n_++;
      cur_last_ = t;
    }
    // pump run-on after heat demand
    if (pump_force_ && !heat_demand_ && (int32_t) (millis() - pump_until_ms_) >= 0) {
      pump_force_ = false;
      ESP_LOGW(TAG, "Pump run-on finished");
    }
    // ozone max time
    if (des_r1_ & OZONE) {
      if (ozone_since_ms_ == 0)
        ozone_since_ms_ = millis();
      if (millis() - ozone_since_ms_ > ozone_max_ms_) {
        set_r1_bits(OZONE, 0);
        ESP_LOGW(TAG, "Ozone time limit reached -> off");
      }
    } else {
      ozone_since_ms_ = 0;
    }
    // jet max time (also when switched on from HA - the panel doesn't know)
    if (des_r0_ & JETS) {
      if (jet_since_ms_ == 0)
        jet_since_ms_ = millis();
      if (millis() - jet_since_ms_ > jet_max_ms_) {
        set_r0_bit(JETS, false);
        ESP_LOGW(TAG, "Jet time limit reached -> off");
      }
    } else {
      jet_since_ms_ = 0;
    }
    const uint32_t now = (uint32_t) esp_timer_get_time();
    standalone_(now);
    if (cur_n_ > 0 && (now - cur_last_) > FRAME_GAP_US)
      flush_();
    if (now - stat_last_ > 60000000) {
      stat_last_ = now;
      const uint32_t by = fwd_bytes_ - st_bytes0_, fe = frm_err_ - st_frm0_;
      ESP_LOGI(TAG, "Stats: %u bytes, framing errors %u (%u%%), modified %u | %s | desired PWR %d R0 0x%02X R1 0x%02X R4 %u",
               (unsigned) by, (unsigned) fe, (unsigned) (by ? fe * 100 / by : 0), (unsigned) injected_,
               standalone_on_ ? "STANDALONE" : "panel", (int) des_pwr_, des_r0_, des_r1_, (unsigned) des_r4_);
      st_bytes0_ = fwd_bytes_;
      st_frm0_ = frm_err_;
    }
  }

 protected:
  static void IRAM_ATTR isr_(void *arg) {
    Mu35Spa *self = static_cast<Mu35Spa *>(arg);
    uart_dev_t *hw = UART_LL_GET_HW(1);
    const uint32_t st = uart_ll_get_intsts_mask(hw);
    uint32_t n = uart_ll_get_rxfifo_len(hw);
    if (n > 0) {
      uint8_t tmp[32];
      if (n > sizeof(tmp))
        n = sizeof(tmp);
      uart_ll_read_rxfifo(hw, tmp, n);
      // start of telegram = first byte after > 3 ms silence -> byte index
      const uint32_t now_us = (uint32_t) esp_timer_get_time();
      if (now_us - self->last_rx_us_ > FRAME_GAP_US)
        self->idx_ = 0;
      if (now_us - self->last_rx_us_ > STANDALONE_TIMEOUT_US && self->have_pwr_)
        self->rs_pwr_ = self->rs_r0_ = self->rs_r1_ = self->rs_r4_ = true;  // panel is back
      self->last_rx_us_ = now_us;
      portENTER_CRITICAL_ISR(&self->mux_);
      for (uint32_t k = 0; k < n; k++) {
        const uint8_t o = self->process_(self->idx_, tmp[k]);
        if (o != tmp[k])
          self->injected_++;
        tmp[k] = o;
        if (self->idx_ < 255)
          self->idx_++;
      }
      portEXIT_CRITICAL_ISR(&self->mux_);
      uart_ll_write_txfifo(hw, tmp, n);
      self->fwd_bytes_ += n;
      const uint32_t t = (uint32_t) esp_timer_get_time();
      for (uint32_t k = 0; k < n; k++) {
        if (self->head_ - self->tail_ >= RING)
          continue;
        const uint32_t i = self->head_ & (RING - 1);
        self->buf_[i] = tmp[k];
        self->ts_[i] = t;
        self->head_++;
      }
    }
    if (st & UART_INTR_FRAM_ERR)
      self->frm_err_++;
    if (st & UART_INTR_RXFIFO_OVF)
      uart_ll_rxfifo_rst(hw);
    uart_ll_clr_intsts_mask(hw, st);
  }

  // Standalone mode: panel silent > 1.5 s (unplugged, broken, or never seen after an
  // ESP reboot) -> the ESP generates a telegram every 185 ms. It acts as a virtual
  // panel that never changes anything: R0/R1/R4 = last panel state (or start values),
  // R2 0A, R3 26, R5 00, R6 = (R1 & F8) | 03, trailer 55 55 AA AA. It runs through
  // the SAME process_() logic as real panel bytes, so desired state, power
  // transitions, command frames and safety rules apply unchanged.
  void standalone_(uint32_t now) {
    // Signed arithmetic: the ISR may update last_rx_us_ AFTER 'now' was read.
    const int32_t silent = (int32_t) (now - last_rx_us_);
    const bool gone = silent > (int32_t) STANDALONE_TIMEOUT_US && now > 3000000;
    if (gone != standalone_on_) {
      standalone_on_ = gone;
      ESP_LOGW(TAG, gone ? "STANDALONE: no panel -> ESP sends telegrams" : "Panel back -> forwarding only");
    }
    if (!gone || (now - standalone_last_us_) < STANDALONE_PERIOD_US)
      return;
    standalone_last_us_ = now;
    uint8_t in[11], out[11];
    portENTER_CRITICAL(&mux_);
    if ((int32_t) ((uint32_t) esp_timer_get_time() - last_rx_us_) < (int32_t) STANDALONE_TIMEOUT_US) {
      portEXIT_CRITICAL(&mux_);  // panel just spoke -> don't interleave
      return;
    }
    if (!have_pwr_) {  // never saw a panel: safe start values, spa ON (frost protection)
      have_pwr_ = true;
      des_pwr_ = true;
      last_p_pwr_ = true;
      out_on_ = false;  // -> first telegram is the power-on frame 61
    }
    if (!have_r0_) {
      have_r0_ = true;
      des_r0_ = last_p_r0_ = 0;
    }
    if (!have_r1_) {
      have_r1_ = true;
      des_r1_ = last_p_r1_ = 0;
    }
    if (!have_r4_) {
      have_r4_ = true;
      des_r4_ = last_p_r4_ = STANDALONE_SETPOINT;
    }
    synced_ = true;
    in[0] = last_p_pwr_ ? (uint8_t) (0xC1 | last_p_r0_) : 0x80;
    in[1] = (uint8_t) (0x18 | last_p_r1_);
    in[2] = 0x0A;
    in[3] = 0x26;
    in[4] = last_p_r4_;
    in[5] = 0x00;
    in[7] = 0x55;
    in[8] = 0x55;
    in[9] = 0xAA;
    in[10] = 0xAA;
    for (uint8_t k = 0; k < 11; k++) {
      if (k == 6)
        in[6] = (uint8_t) ((out[1] & 0xF8) | 0x03);
      out[k] = process_(k, in[k]);
    }
    uart_ll_write_txfifo(UART_LL_GET_HW(1), out, 11);
    const uint32_t t = (uint32_t) esp_timer_get_time();
    for (uint8_t k = 0; k < 11; k++) {  // for the RED log
      if (head_ - tail_ >= RING)
        break;
      const uint32_t i = head_ & (RING - 1);
      buf_[i] = out[k];
      ts_[i] = t;
      head_++;
    }
    portEXIT_CRITICAL(&mux_);
  }

  // Process one byte of the red telegram (in ISR context, mux held).
  uint8_t IRAM_ATTR process_(uint8_t idx, uint8_t b) {
    switch (idx) {
      case 0: {
        cmd_frame_ = false;
        force_off_ = false;
        const bool p_on = (b & 0x41) == 0x41;  // panel: on (E1/C1/61)
        const bool p_off = (b & 0x01) == 0;     // panel: off (80/00); init 01/81 = neither
        if (!p_on && !p_off) {                  // init frames: never touch
          frame_ok_ = false;
          if (have_pwr_)  // panel cold start: do NOT adopt its start values (HA leads)
            rs_pwr_ = rs_r0_ = rs_r1_ = rs_r4_ = true;
          return b;
        }
        if (rs_pwr_) {  // resync: remember panel state without treating it as a change
          last_p_pwr_ = p_on;
          rs_pwr_ = false;
        }
        if (!have_pwr_) {
          des_pwr_ = p_on;
          out_on_ = p_on;
          have_pwr_ = true;
        } else if (p_on != last_p_pwr_) {
          des_pwr_ = p_on;  // power pressed on the panel -> adopt
        }
        last_p_pwr_ = p_on;
        if ((b & 0xC1) == 0xC1)
          pump_bit_ = b & PUMP;
        const bool trans = (des_pwr_ != out_on_);
        out_on_ = des_pwr_;
        running_ = des_pwr_;
        if (!des_pwr_) {
          frame_ok_ = false;
          if (p_off && !trans)
            return b;  // panel off, desired off -> 1:1
          force_off_ = true;
          cmd_frame_ = trans;
          return trans ? 0x00 : 0x80;  // HA forces OFF
        }
        frame_ok_ = true;
        const uint8_t base = p_on ? b : (uint8_t) (0xC1 | pump_bit_);  // HA forces ON
        const uint8_t p = base & M_R0;
        if (rs_r0_) {
          last_p_r0_ = p;
          rs_r0_ = false;
        }
        if (have_r0_) {
          const uint8_t ch = (uint8_t) (p ^ last_p_r0_);  // changed on panel -> adopt
          des_r0_ = (uint8_t) ((des_r0_ & (uint8_t) ~ch) | (p & ch));
        } else {
          des_r0_ = p;
          have_r0_ = true;
        }
        last_p_r0_ = p;
        uint8_t out = (uint8_t) ((base & (uint8_t) ~M_R0) | des_r0_);
        if (pump_force_)
          out |= PUMP;  // heat demand -> circulation pump
        out_r0_ = out;
        if (cmd_pending_ || trans) {
          cmd_pending_ = false;
          cmd_frame_ = true;
          out &= 0x7F;  // command / power-on frame like the panel (E1 -> 61)
        }
        return out;
      }
      case 1: {
        if (force_off_)
          return (uint8_t) (b & (uint8_t) ~M_R1);  // off: no light, no ozone
        if (!frame_ok_)
          return b;
        const uint8_t p = b & M_R1;
        if (rs_r1_) {
          last_p_r1_ = p;
          rs_r1_ = false;
        }
        if (have_r1_) {
          const uint8_t ch = (uint8_t) (p ^ last_p_r1_);
          des_r1_ = (uint8_t) ((des_r1_ & (uint8_t) ~ch) | (p & ch));
        } else {
          des_r1_ = p;
          have_r1_ = true;
        }
        last_p_r1_ = p;
        // ozone never together with a jet, and only while the circulation pump runs
        if ((out_r0_ & JETS) || !(out_r0_ & PUMP))
          des_r1_ &= (uint8_t) ~OZONE;
        return (uint8_t) ((b & (uint8_t) ~M_R1) | des_r1_);
      }
      case 2:
        return cmd_frame_ ? 0x00 : b;
      case 4: {
        if (!frame_ok_)
          return b;
        if (rs_r4_) {
          if (!cmd_frame_)
            last_p_r4_ = b;
          rs_r4_ = false;
        }
        if (!have_r4_) {
          if (!cmd_frame_)
            des_r4_ = b;
          have_r4_ = true;
        } else if (b != last_p_r4_) {
          des_r4_ = b;  // setpoint changed on the panel -> adopt
        }
        last_p_r4_ = b;
        synced_ = have_r0_ && have_r1_ && have_r4_;
        return des_r4_;
      }
      default:
        return b;
    }
  }

  // log each telegram that differs from the previous one
  void flush_() {
    const uint16_t n = cur_n_ > sizeof(cur_) ? sizeof(cur_) : cur_n_;
    bool same = (n == last_n_);
    for (uint16_t k = 0; k < n && same; k++)
      same = (cur_[k] == last_[k]);
    const uint32_t gap = prev_t0_ ? (cur_t0_ - prev_t0_) : 0;
    prev_t0_ = cur_t0_;
    if (same) {
      same_cnt_++;
    } else {
      std::string hex;
      char t[4];
      for (uint16_t k = 0; k < n; k++) {
        snprintf(t, sizeof(t), "%02X ", cur_[k]);
        hex += t;
      }
      ESP_LOGI(TAG, "RED gap=%.1fms [%u] (%u same before): %s", gap / 1000.0f, (unsigned) cur_n_,
               (unsigned) same_cnt_, hex.c_str());
      same_cnt_ = 0;
      last_n_ = n;
      for (uint16_t k = 0; k < n; k++)
        last_[k] = cur_[k];
    }
    cur_n_ = 0;
  }

  int rx_pin_{20};
  int tx_pin_{21};
  uint32_t baud_{10417};
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  intr_handle_t intr_{nullptr};

  // desired / panel state (shared with ISR)
  volatile uint32_t last_rx_us_{0};
  volatile uint32_t injected_{0};
  volatile uint8_t idx_{255};
  volatile bool frame_ok_{false}, cmd_frame_{false}, cmd_pending_{false}, force_off_{false};
  volatile bool have_pwr_{false}, des_pwr_{false}, last_p_pwr_{false}, out_on_{false};
  volatile uint8_t pump_bit_{PUMP};
  volatile bool have_r0_{false}, have_r1_{false}, have_r4_{false}, synced_{false}, running_{false};
  volatile uint8_t des_r0_{0}, des_r1_{0}, des_r4_{0}, last_p_r0_{0}, last_p_r1_{0}, last_p_r4_{0}, out_r0_{0};
  volatile bool rs_pwr_{false}, rs_r0_{false}, rs_r1_{false}, rs_r4_{false};  // resync after panel restart/return

  // safety logic
  volatile bool heat_demand_{false}, pump_force_{false};
  uint32_t pump_until_ms_{0}, pump_overrun_ms_{2UL * 60000UL};
  uint32_t ozone_since_ms_{0}, ozone_max_ms_{30UL * 60000UL};
  uint32_t jet_since_ms_{0}, jet_max_ms_{59UL * 60000UL};
  bool standalone_on_{false};
  uint32_t standalone_last_us_{0};

  // statistics / log ring buffer (written by ISR)
  volatile uint32_t head_{0}, fwd_bytes_{0}, frm_err_{0};
  uint8_t buf_[RING];
  uint32_t ts_[RING];
  volatile uint32_t tail_{0};
  uint8_t cur_[64];
  uint16_t cur_n_{0};
  uint32_t cur_t0_{0}, cur_last_{0}, prev_t0_{0};
  uint8_t last_[64];
  uint16_t last_n_{0};
  uint32_t same_cnt_{0}, stat_last_{0}, st_bytes0_{0}, st_frm0_{0};
};

}  // namespace mu35_spa
}  // namespace esphome
