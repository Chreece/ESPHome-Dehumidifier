// Category 3: End-to-End Simulations
//
// Simulates real-world usage patterns through the ESPHome public interface.
// Each test: boot → handshake → command(s) → MCU feedback → verify state.
//
// Tests:
//   3.1  Cold boot → handshake → status (covered by test_handshake 1.1)
//   3.2  Power cycle: OFF → ON → MCU acknowledges
//   3.3  Mode switch: Setpoint → Continuous → Smart → verify preset names
//   3.4  Fan ramp: Low → Medium → High → Low
//   3.5  Humidity change: set 35% → MCU confirms 35%
//   3.6  Push notification: MCU sends status while idle → UI updates
//   3.7  Concurrent changes: toggle power + mode + fan in one control() call
//   3.8  50-frame soak: feed many status frames → no memory growth, no drift

#include "fixtures.h"

// ── Helper: complete the V1 handshake, returns the device ─────────────────
static void complete_handshake(TestMideaDehum& dev) {
  dev.setup();
  run_scheduler();
  dev.rx_enqueue(V1_DEVICE_ACK, sizeof(V1_DEVICE_ACK));
  dev.loop();
  run_scheduler();
  dev.rx_enqueue(V1_A0_RESPONSE, sizeof(V1_A0_RESPONSE));
  dev.loop();
  run_scheduler();
  dev.rx_enqueue(V1_PING, sizeof(V1_PING));
  dev.loop();
  run_scheduler();
  // Feed an initial status so we have a known baseline
  dev.rx_enqueue(V1_STATUS, sizeof(V1_STATUS));
  dev.loop();
}

// ══════════════════════════════════════════════════════════════════════════
//  3.2  Power cycle: OFF → ON → MCU acknowledges ON
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_power_cycle() {
  TestMideaDehum dev;
  complete_handshake(dev);
  size_t tx_before = dev.uart_.tx_count();

  // User turns power ON
  dev.cmd_power(true);
  ASSERT(dev.pub_power(), "published power switches to ON");
  ASSERT(dev.uart_.tx_count() > tx_before, "command TX sent for power ON");

  // MCU responds with a status confirming power ON
  tx_before = dev.uart_.tx_count();
  dev.rx_enqueue(V1_STATUS_ON, sizeof(V1_STATUS_ON));
  dev.loop();
  dev.print_state();
  ASSERT(dev.pub_power(), "MCU confirms power ON");
  ASSERT_EQ(dev.raw_mode(), 1, "MCU reports mode=1 (setpoint)");
  ASSERT_EQ(dev.raw_setpoint(), 60, "MCU setpoint now 60%");

  // User turns power OFF
  tx_before = dev.uart_.tx_count();
  dev.cmd_power(false);
  ASSERT(!dev.pub_power(), "published power switches to OFF");

  // MCU confirms OFF
  dev.rx_enqueue(V1_STATUS, sizeof(V1_STATUS));
  dev.loop();
  ASSERT(!dev.pub_power(), "MCU confirms power OFF");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.3  Mode switch: Setpoint → Continuous → Smart
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_mode_switch() {
  TestMideaDehum dev;
  complete_handshake(dev);

  // Switch to Setpoint mode
  dev.cmd_mode(1);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Setpoint",
         "preset switches to Setpoint");

  // Switch to Continuous mode
  dev.cmd_mode(2);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Continuous",
         "preset switches to Continuous");

  // Switch to Smart (default)
  dev.cmd_mode(3);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Smart",
         "preset switches to Smart");

  // Switch to ClothesDrying
  dev.cmd_mode(4);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "ClothesDrying",
         "preset switches to ClothesDrying");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.4  Fan ramp: Low → Medium → High → Low
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_fan_ramp() {
  TestMideaDehum dev;
  complete_handshake(dev);

  dev.cmd_fan(esphome::climate::CLIMATE_FAN_LOW);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_MEDIUM, "Low request waits for actual feedback");
  report_fan_readback(dev, V1_STATUS_ON, 40);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_LOW, "fan LOW published");

  dev.cmd_fan(esphome::climate::CLIMATE_FAN_MEDIUM);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_LOW, "Medium request waits for actual feedback");
  report_fan_readback(dev, V1_STATUS_ON, 60);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_MEDIUM, "fan MEDIUM published");

  dev.cmd_fan(esphome::climate::CLIMATE_FAN_HIGH);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_MEDIUM, "High request waits for actual feedback");
  report_fan_readback(dev, V1_STATUS_ON, 80);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_HIGH, "fan HIGH published");

  dev.cmd_fan(esphome::climate::CLIMATE_FAN_LOW);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_HIGH, "Returning Low waits for actual feedback");
  report_fan_readback(dev, V1_STATUS_ON, 40);
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_LOW, "fan back to LOW");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.5  Humidity change: set 35% → MCU confirms via status response
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_humidity_change() {
  TestMideaDehum dev;
  complete_handshake(dev);

  // User sets humidity to 35%
  dev.cmd_humidity(35.0f);
  ASSERT_EQ((int)dev.pub_target_hum(), 35, "published target humidity 35%");

  // MCU responds with a status that has setpoint=35
  uint8_t status35[] = {
      0xAA, 0x23, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x0A, 0xC8,
      0x00, 0x03, 0x3C, 0x7F, 0x7F, 0x00, 0x23, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2D, 0x5F,
      0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  dev.rx_enqueue(status35, sizeof(status35));
  dev.loop();
  ASSERT_EQ(dev.raw_setpoint(), 35, "MCU confirms setpoint=35%");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.6  Push notification: MCU sends status while idle → UI updates
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_push_notification() {
  TestMideaDehum dev;
  complete_handshake(dev);

  // Baseline: OFF, mode 3, humidity 45
  ASSERT(!dev.pub_power(), "baseline: power OFF");
  ASSERT_EQ(dev.raw_humidity(), 45, "baseline: humidity 45%");

  // MCU pushes a status frame (e.g., user pressed the physical humidity+ button)
  // This should update state without any polling
  dev.rx_enqueue(V1_STATUS_ON, sizeof(V1_STATUS_ON));
  dev.loop();
  dev.print_state();

  ASSERT(dev.pub_power(), "push: power now ON (button press)");
  ASSERT_EQ(dev.raw_mode(), 1, "push: mode=1 (physically changed)");
  ASSERT_EQ(dev.raw_humidity(), 55, "push: humidity now 55%");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.7  Concurrent changes: power + mode + fan in one control() call
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_concurrent() {
  TestMideaDehum dev;
  complete_handshake(dev);

  // Turn ON, set mode=1(Setpoint), fan=HIGH in a single ClimateCall
  esphome::climate::ClimateCall call;
  call.mode_     = esphome::climate::CLIMATE_MODE_DRY;
  call.preset_   = "Setpoint";
  call.fan_mode_ = esphome::climate::CLIMATE_FAN_HIGH;
  dev.control(call);

  ASSERT(dev.pub_power(), "concurrent: power ON");
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_MEDIUM, "Concurrent request does not fabricate High readback");
  report_fan_readback(dev, V1_STATUS_ON, 80);
  ASSERT(dev.pub_fan() == (int)esphome::climate::CLIMATE_FAN_HIGH, "concurrent: fan HIGH");
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Setpoint",
         "concurrent: preset Setpoint");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.8  Soak test: 50 status frames → no drift, no crash
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_soak() {
  TestMideaDehum dev;
  complete_handshake(dev);

  for (int i = 0; i < 50; i++) {
    dev.rx_enqueue(V1_STATUS, sizeof(V1_STATUS));
    dev.loop();
  }

  // After 50 frames, state should still match V1_STATUS (OFF, mode=3, fan=60, etc.)
  ASSERT(!dev.pub_power(), "soak: power still OFF");
  ASSERT_EQ(dev.raw_mode(), 3, "soak: mode still 3");
  ASSERT_EQ(dev.raw_humidity(), 45, "soak: humidity still 45%");
  ASSERT(dev.uart_.tx_count() < 500, "soak: TX count bounded (no infinite loop)");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.9  Scheduler cascade: verify handshake timeouts chain without loops
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_scheduler_cascade() {
  TestMideaDehum dev;
  dev.setup();
  run_scheduler();  // drains startup delay

  // After setup, the dongle announce was sent (step 0)
  // The MCU ACK triggers a scheduler timeout (handshake_step_1, 200ms)
  // which queues another action. Verify the chain works.
  size_t initial_tx = dev.uart_.tx_count();

  dev.rx_enqueue(V1_DEVICE_ACK, sizeof(V1_DEVICE_ACK));
  dev.loop();
  // Before run_scheduler, the ACK has been processed but the timeout
  // hasn't fired yet
  run_scheduler();  // fires handshake_step_1 timeout → sends 0xA0 status

  ASSERT(dev.uart_.tx_count() > initial_tx, "scheduler cascade: additional TX after timeout");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.10  V2 50-frame soak: feed many V2 status frames → no drift, no crash
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_soak() {
  TestMideaDehum dev;
  complete_v2_handshake(dev);

  for (int i = 0; i < 50; i++) {
    dev.rx_enqueue(V2_STATUS, sizeof(V2_STATUS));
    dev.loop();
  }

  ASSERT(!dev.pub_power(), "V2 soak: power still OFF");
  ASSERT_EQ(dev.raw_mode(), 3, "V2 soak: mode still 3");
  ASSERT_EQ(dev.raw_humidity(), 45, "V2 soak: humidity still 45%%");
  ASSERT(dev.uart_.tx_count() < 500, "V2 soak: TX count bounded (no infinite loop)");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.11  V2 Power cycle: OFF → ON → MCU acknowledges
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_power_cycle() {
  TestMideaDehum dev;
  complete_v2_handshake(dev);
  size_t tx_before = dev.uart_.tx_count();

  // User turns power ON
  dev.cmd_power(true);
  ASSERT(dev.pub_power(), "V2: published power switches to ON");
  ASSERT(dev.uart_.tx_count() > tx_before, "V2: command TX sent for power ON");

  // MCU responds with a status confirming power ON
  tx_before = dev.uart_.tx_count();
  dev.rx_enqueue(V2_STATUS_ON, sizeof(V2_STATUS_ON));
  dev.loop();
  ASSERT(dev.pub_power(), "V2: MCU confirms power ON");
  ASSERT_EQ(dev.raw_mode(), 1, "V2: MCU reports mode=1 (setpoint)");
  ASSERT_EQ(dev.raw_setpoint(), 60, "V2: MCU setpoint now 60%%");

  // User turns power OFF
  tx_before = dev.uart_.tx_count();
  dev.cmd_power(false);
  ASSERT(!dev.pub_power(), "V2: published power switches to OFF");

  // MCU confirms OFF
  dev.rx_enqueue(V2_STATUS, sizeof(V2_STATUS));
  dev.loop();
  ASSERT(!dev.pub_power(), "V2: MCU confirms power OFF");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.12  V2 Mode switch: Setpoint → Continuous → Smart → ClothesDrying
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_mode_switch() {
  TestMideaDehum dev;
  complete_v2_handshake(dev);

  dev.cmd_mode(1);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Setpoint",
         "V2: preset switches to Setpoint");

  dev.cmd_mode(2);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Continuous",
         "V2: preset switches to Continuous");

  dev.cmd_mode(3);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Smart",
         "V2: preset switches to Smart");

  dev.cmd_mode(4);
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "ClothesDrying",
         "V2: preset switches to ClothesDrying");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.13  V2 Push notification: unsolicited ON status updates state
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_push_notification() {
  TestMideaDehum dev;
  complete_v2_handshake(dev);

  // Baseline: OFF, mode 3, humidity 45
  ASSERT(!dev.pub_power(), "V2 baseline: power OFF");

  // MCU pushes an ON status (physical button press on the appliance)
  dev.rx_enqueue(V2_STATUS_ON, sizeof(V2_STATUS_ON));
  dev.loop();

  ASSERT(dev.pub_power(), "V2 push: power now ON (button press)");
  ASSERT_EQ(dev.raw_mode(), 1, "V2 push: mode=1 (physically changed)");
  ASSERT_EQ(dev.raw_humidity(), 55, "V2 push: humidity now 55%%");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.14  V2 Concurrent changes: power + mode + fan in one control() call
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_concurrent() {
  TestMideaDehum dev;
  complete_v2_handshake(dev);

  esphome::climate::ClimateCall call;
  call.mode_     = esphome::climate::CLIMATE_MODE_DRY;
  call.preset_   = "Setpoint";
  call.fan_mode_ = esphome::climate::CLIMATE_FAN_HIGH;
  dev.control(call);

  ASSERT(dev.pub_power(), "V2 concurrent: power ON");
  ASSERT_EQ(dev.pub_fan(), (int)esphome::climate::CLIMATE_FAN_LOW, "V2 concurrent request retains actual Low feedback");
  report_fan_readback(dev, V2_STATUS_ON, 80);
  ASSERT(dev.pub_fan() == (int)esphome::climate::CLIMATE_FAN_HIGH, "V2 concurrent: fan HIGH");
  ASSERT(dev.pub_preset() && std::string(dev.pub_preset()) == "Setpoint",
         "V2 concurrent: preset Setpoint");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.15  Adaptive status query — handshake negotiation flows into polls
//        Verifies that after a V1 handshake the status query is sent via
//        sendMessage() (not a pre-built frame) and that polled responses
//        are correctly parsed.  Regression test for issue #45.
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_adaptive_query() {
  TestMideaDehum dev;
  dev.setup();
  run_scheduler();

  // Complete V1 handshake normally
  dev.rx_enqueue(V1_DEVICE_ACK, sizeof(V1_DEVICE_ACK));
  dev.loop();
  run_scheduler();
  dev.rx_enqueue(V1_A0_RESPONSE, sizeof(V1_A0_RESPONSE));
  dev.loop();
  run_scheduler();
  dev.rx_enqueue(V1_PING, sizeof(V1_PING));
  dev.loop();
  run_scheduler();

  // Handshake done — post_handshake_init schedules getStatus() in 1500ms
  ASSERT(dev.is_handshake_done(), "handshake done before poll");
  ASSERT(dev.is_device_info_known(), "device info known before poll");

  // The V1 ACK has data[8]=0x00, so mcu_protocol_version_ should be 0x00
  ASSERT_EQ((int)dev.get_mcu_protocol_version(), 0, "V1: mcu_protocol_version_ = 0");

  // Verify getStatus() sends a frame through sendMessage (not pre-built).
  // The TX should be a sendMessage frame: 10B header + 20B payload + CRC + checksum = 32B.
  // Key discriminators: data[9]=0x03 (msgType), data[10]=0x41 (payload marker).
  // sendMessage() writes msgType into the header at data[9] and copies the payload
  // from data[10], so the payload must NOT repeat the leading 0x03.
  size_t tx_before = dev.uart_.tx_count();
  dev.getStatus();  // direct call — bypasses loop() timer
  ASSERT(dev.uart_.tx_count() > tx_before, "adaptive query: TX frame sent");

  const auto& f = dev.uart_.tx_at(dev.uart_.tx_count() - 1);
  ASSERT_EQ(f.data[9], 0x03, "adaptive query: msgType=0x03");
  ASSERT_EQ(f.data[10], 0x41, "adaptive query: payload marker=0x41");
  // Agreement version (byte 8) should be 0x00 (from ACK's data[8])
  ASSERT_EQ(f.data[8], 0x00, "adaptive query: agreement version from ACK (0x00)");

  // Now verify the poll response is parsed
  dev.rx_enqueue(V1_STATUS, sizeof(V1_STATUS));
  dev.loop();
  ASSERT_EQ(dev.raw_humidity(), 45, "adaptive query: poll response parsed");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.16  Adaptive V2 status query — V2 handshake → query uses 0x08
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v2_adaptive_query() {
  TestMideaDehum dev;
  dev.set_protocol_version(2);
  dev.set_handshake_enabled(true);
  dev.setup();
  run_scheduler();

  // Inject V2 handshake frames directly
  dev.inject(V2_DEVICE_ACK, sizeof(V2_DEVICE_ACK));
  dev.inject(V2_E1_QUERY, sizeof(V2_E1_QUERY));
  dev.inject(V2_A0_RESPONSE, sizeof(V2_A0_RESPONSE));
  dev.inject(V2_STATUS, sizeof(V2_STATUS));
  dev.loop();
  run_scheduler();

  ASSERT(dev.is_device_info_known(), "V2: device info known");
  // V2 ACK has data[8]=0x08, so mcu_protocol_version_ should be 0x08
  ASSERT_EQ((int)dev.get_mcu_protocol_version(), 8, "V2: mcu_protocol_version_ = 8");

  // getStatus() should use agreement version 0x08 in the header
  size_t tx_before = dev.uart_.tx_count();
  dev.getStatus();
  ASSERT(dev.uart_.tx_count() > tx_before, "V2 adaptive query: TX sent");

  const auto& f = dev.uart_.tx_at(dev.uart_.tx_count() - 1);
  ASSERT_EQ(f.data[9], 0x03, "V2 adaptive query: msgType=0x03");
  // Agreement version (byte 8) should be 0x08 (from ACK's data[8])
  ASSERT_EQ(f.data[8], 0x08, "V2 adaptive query: agreement version = 0x08");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.17  Push-on-change while polling — MCU sends unsolicited status
//        (e.g. physical button press) between poll cycles.  State must
//        update without a corresponding poll query.
//        Regression test for issue #45 (josch88 report).
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_push_during_polling() {
  TestMideaDehum dev;
  complete_handshake(dev);

  // Baseline after handshake: OFF, mode=3, humidity=45
  ASSERT(!dev.pub_power(), "baseline: power OFF");
  ASSERT_EQ(dev.raw_humidity(), 45, "baseline: humidity 45%%");

  // Simulate polling being active — inject a poll response first
  dev.rx_enqueue(V1_STATUS, sizeof(V1_STATUS));
  dev.loop();
  ASSERT_EQ(dev.raw_humidity(), 45, "poll response: humidity unchanged");

  // Now inject a push-on-change status (user pressed physical humidity+ button)
  // V1's is_status_response only checks data[10]==0xC8, and V1_STATUS_ON has
  // data[10]=0xC8, so it IS recognized as status.
  // For V2/V1.3 push-on-change (data[9]=0x02, data[10]=0xC8), the V2 protocol
  // also recognizes it.
  dev.rx_enqueue(V1_3_PUSH_STATUS, sizeof(V1_3_PUSH_STATUS));
  dev.loop();
  dev.print_state();

  ASSERT(dev.raw_power(), "push during polling: power now ON");
  ASSERT_EQ(dev.raw_mode(), 1, "push during polling: mode changed to 1");
  ASSERT_EQ(dev.raw_humidity(), 55, "push during polling: humidity now 55%%");
  ASSERT_EQ(dev.raw_setpoint(), 60, "push during polling: setpoint now 60%%");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.18  V1.3 push-on-change during polling — V1.3-specific agreement version
// ══════════════════════════════════════════════════════════════════════════

static void test_e2e_v1_3_push_during_polling() {
  TestMideaDehum dev;
  dev.setup();
  run_scheduler();

  // Use the V1.3 flow: ACK → seed-status-as-ping
  dev.rx_enqueue(V1_3_DEVICE_ACK, sizeof(V1_3_DEVICE_ACK));
  dev.loop();
  run_scheduler();

  dev.rx_enqueue(V1_3_SEED_STATUS, sizeof(V1_3_SEED_STATUS));
  dev.loop();
  run_scheduler();
  ASSERT(dev.is_handshake_done(), "V1.3: handshake done");

  // Baseline after seed-status-ping: state still defaults (seed not parsed)
  // Feed poll response to establish baseline
  dev.rx_enqueue(V1_3_POLL_STATUS, sizeof(V1_3_POLL_STATUS));
  dev.loop();
  ASSERT(dev.raw_power(), "V1.3 baseline: power ON");
  ASSERT_EQ(dev.raw_humidity(), 41, "V1.3 baseline: humidity 41%%");

  // Now inject V1.3 push-on-change (physical button press)
  dev.rx_enqueue(V1_3_PUSH_STATUS, sizeof(V1_3_PUSH_STATUS));
  dev.loop();
  dev.print_state();

  ASSERT_EQ(dev.raw_mode(), 1, "V1.3 push: mode changed to 1 (Setpoint)");
  ASSERT_EQ(dev.raw_humidity(), 55, "V1.3 push: humidity now 55%%");
  ASSERT_EQ(dev.raw_setpoint(), 60, "V1.3 push: setpoint now 60%%");
}

// Replay an ON / Continuous report with 41% measured and 50% stored.
static void test_continuous_humidity_feedback() {
  using namespace esphome::climate;
  for (uint8_t version : {1, 2}) {
    TestMideaDehum dev;
    dev.set_protocol_version(version);
    esphome::midea_dehum::MideaTargetHumidityNumber number;
    number.state = NAN;
    dev.set_target_humidity_number(&number);
    ASSERT(std::isnan(number.state), "target number waits for the first report");

    uint8_t frame[sizeof(V1_3_POLL_STATUS)];
    memcpy(frame, V1_3_POLL_STATUS, sizeof(frame));
    if (version == 2) frame[8] = 0x08;
    auto report = [&]() { dev.inject(frame, sizeof(frame)); };
    report();
    ASSERT_EQ(dev.action, CLIMATE_ACTION_DRYING, "Continuous at 41% with a stored 50% target");
    ASSERT_EQ(number.state, 50, "number shows the appliance target");

    tx_clear(dev);
    dev.cmd_humidity(30);
    ASSERT_EQ(dev.uart_.tx_count(), size_t(0), "30% is outside the writable range");
    ASSERT_EQ(dev.pub_target_hum(), 50, "invalid request preserves 50%");

    esphome::number::Number& control = number;
    control.control(35);
    ASSERT_EQ(dev.uart_.tx_count(), size_t(1), "number sends one target command");
    if (dev.uart_.tx_count() == 1) {
      const auto* payload = cmd_payload(dev.uart_.tx_at(0));
      ASSERT_EQ(payload[2], 2, "target edit preserves Continuous");
      ASSERT_EQ(payload[7], 35, "minimum target reaches the command frame");
    }
    ASSERT_EQ(dev.pub_target_hum(), 50, "climate waits for device confirmation");
    ASSERT_EQ(number.state, 50, "number waits for device confirmation");
    report();
    ASSERT_EQ(dev.raw_setpoint(), 50, "unchanged readback reconciles ignored request");
    ASSERT_EQ(dev.action, CLIMATE_ACTION_DRYING, "unchanged readback keeps drying demand");

    dev.cmd_humidity(35);
    frame[17] = 35;
    report();
    ASSERT_EQ(dev.pub_target_hum(), 35, "accepted target is published");
    ASSERT_EQ(number.state, 35, "number publishes the accepted target");

    frame[20] |= 0x80;
    report();
    ASSERT_EQ(dev.action, CLIMATE_ACTION_IDLE, "defrost alone pauses drying");
    frame[20] &= 0x7F;
    report();
    ASSERT_EQ(dev.action, CLIMATE_ACTION_DRYING, "clearing defrost resumes drying demand");
    for (uint8_t error : {37, 38}) {
      frame[31] = error;
      report();
      ASSERT_EQ(dev.action, CLIMATE_ACTION_IDLE, "bucket protection alone pauses drying");
      frame[31] = 0;
      report();
      ASSERT_EQ(dev.action, CLIMATE_ACTION_DRYING, "clearing bucket protection resumes drying demand");
    }
    frame[11] = 0;
    report();
    ASSERT_EQ(dev.action, CLIMATE_ACTION_OFF, "powered off in Continuous");
    frame[11] = 1;
    frame[12] = 1;
    frame[17] = 50;
    report();
    ASSERT_EQ(dev.action, CLIMATE_ACTION_IDLE, "Setpoint idles below target");
    dev.cmd_humidity(35);
    ASSERT_EQ(dev.action, CLIMATE_ACTION_DRYING, "Setpoint calls for drying above target");
  }
}

// ══════════════════════════════════════════════════════════════════════════
//  Runner
// ══════════════════════════════════════════════════════════════════════════

#ifndef TEST_COMBINED
int main() {
  printf("Category 3: End-to-End Simulations\n");
  printf("==================================\n");

  int total = 0;
  total += run_test("3.2  Power cycle", test_e2e_power_cycle);
  total += run_test("3.3  Mode switch", test_e2e_mode_switch);
  total += run_test("3.4  Fan ramp", test_e2e_fan_ramp);
  total += run_test("3.5  Humidity change", test_e2e_humidity_change);
  total += run_test("3.6  Push notification", test_e2e_push_notification);
  total += run_test("3.7  Concurrent changes", test_e2e_concurrent);
  total += run_test("3.8  50-frame soak", test_e2e_soak);
  total += run_test("3.9  Scheduler cascade", test_e2e_scheduler_cascade);
  total += run_test("3.10 V2 50-frame soak", test_e2e_v2_soak);
  total += run_test("Continuous humidity feedback", test_continuous_humidity_feedback);

  if (total == 0) {
    printf("\n✓ All E2E tests passed!\n");
  } else {
    printf("\n✗ %d E2E test(s) failed\n", total);
  }
  return total > 0 ? 1 : 0;
}
#endif
