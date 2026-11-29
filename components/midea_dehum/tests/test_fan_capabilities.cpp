#include "fixtures.h"

#include <algorithm>

// Real CCDF poll responses: identical operating state, three physical fan
// levels. Keep these complete captures, including their CRC and checksum, so
// the regression exercises UART decoding rather than invented internal state.
static const uint8_t CCDF_FAN_LOW[] = {
    0xAA, 0x23, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x03, 0xC8, 0x01,
    0x02, 0x28, 0x7F, 0x7F, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x31, 0x5A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xC9, 0xC8};
static const uint8_t CCDF_FAN_MEDIUM[] = {
    0xAA, 0x23, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x03, 0xC8, 0x01,
    0x02, 0x3C, 0x7F, 0x7F, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x31, 0x5A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x74, 0x09};
static const uint8_t CCDF_FAN_HIGH[] = {
    0xAA, 0x23, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x03, 0xC8, 0x01,
    0x02, 0x50, 0x7F, 0x7F, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x31, 0x5A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x6C, 0xFD};

static void fan_cap_feed(TestMideaDehum& dev, const uint8_t* frame) {
  dev.rx_enqueue(frame, sizeof(CCDF_FAN_LOW));
  dev.loop();
}

static std::vector<std::vector<uint8_t>> fan_cap_commands(const TestMideaDehum& dev) {
  std::vector<std::vector<uint8_t>> commands;
  for (const auto& frame : dev.uart_.tx_frames) {
    if (frame.data.size() > 17 && frame.data[9] == 0x02 && frame.data[10] == 0x48)
      commands.push_back(frame.data);
  }
  return commands;
}

static void fan_cap_expect_command(TestMideaDehum& dev, uint8_t fan) {
  const auto commands = fan_cap_commands(dev);
  ASSERT_EQ(commands.size(), size_t(1), "one complete state command transmitted");
  if (commands.size() == 1) {
    ASSERT_EQ(commands[0][13], fan, "wire command contains requested fan encoding");
    ASSERT_EQ(commands[0][11] & 1, 1, "fan command preserves device power");
    ASSERT_EQ(commands[0][12], 2, "fan command preserves Continuous mode");
  }
}

static void fan_cap_setup(TestMideaDehum& dev, uint8_t version, uint8_t count) {
  dev.set_protocol_version(version);
  if (count != 0) dev.set_fan_speed_count(count);
  dev.set_handshake_enabled(false);
  dev.setup();
}

static void test_fan_cap_ccdf_feedback() {
  TestMideaDehum dev;
  fan_cap_setup(dev, 2, 3);
  const uint8_t* frames[] = {CCDF_FAN_LOW, CCDF_FAN_MEDIUM, CCDF_FAN_HIGH};
  const esphome::climate::ClimateFanMode expected[] = {
      esphome::climate::CLIMATE_FAN_LOW,
      esphome::climate::CLIMATE_FAN_MEDIUM,
      esphome::climate::CLIMATE_FAN_HIGH};
  for (size_t i = 0; i < 3; ++i) {
    fan_cap_feed(dev, frames[i]);
    ASSERT_EQ(dev.pub_fan(), int(expected[i]), "physical fan level is published without collapsing Medium");
    ASSERT_EQ(dev.raw_fan(), frames[i][13], "raw physical fan value survives decoding");
  }
}

static void test_fan_cap_three_speed_commands() {
  using namespace esphome::climate;
  for (uint8_t version : {1, 2}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_cap_setup(dev, version, 3);
    fan_cap_feed(dev, CCDF_FAN_HIGH);
    const ClimateFanMode modes[] = {CLIMATE_FAN_LOW, CLIMATE_FAN_MEDIUM, CLIMATE_FAN_HIGH};
    const uint8_t wire_v1[] = {0x28, 0x3C, 0x50};
    const uint8_t wire_v2[] = {0xA8, 0xBC, 0xD0};
    for (size_t i = 0; i < 3; ++i) {
      tx_clear(dev);
      ClimateCall call;
      call.fan_mode_ = modes[i];
      dev.control(call);
      fan_cap_expect_command(dev, version == 1 ? wire_v1[i] : wire_v2[i]);
      ASSERT_EQ(dev.pub_fan(), int(modes[i]), "published fan agrees with requested three-speed level");
      ASSERT_EQ(dev.raw_setpoint(), 35, "fan-only command preserves target humidity");
    }
  }
}

static void test_fan_cap_medium_preserved() {
  TestMideaDehum dev;
  fan_cap_setup(dev, 2, 3);
  fan_cap_feed(dev, CCDF_FAN_MEDIUM);

  tx_clear(dev);
  esphome::climate::ClimateCall humidity;
  humidity.target_humidity_ = 55;
  dev.control(humidity);
  fan_cap_expect_command(dev, 0xBC);
  ASSERT_EQ(dev.raw_setpoint(), 55, "humidity request applied while preserving Medium");

#ifdef USE_MIDEA_DEHUM_BEEP
  tx_clear(dev);
  dev.set_beep_state(!dev.get_beep_state());
  fan_cap_expect_command(dev, 0xBC);
#endif
#ifdef USE_MIDEA_DEHUM_TIMER
  tx_clear(dev);
  dev.set_timer_hours(2, false);
  fan_cap_expect_command(dev, 0xBC);
#endif
#ifdef USE_MIDEA_DEHUM_RESET_WATER_LEVEL
  tx_clear(dev);
  dev.sendResetWaterLevel();
  ASSERT_EQ(dev.uart_.tx_count(), size_t(1), "water-level reset sent exactly once");
  if (dev.uart_.tx_count() == 1) {
    const auto& frame = dev.uart_.tx_at(0).data;
    ASSERT_EQ(frame[9], 0x03, "reset retains its protocol message type");
    ASSERT_EQ(frame[10], 0xC8, "reset retains its command marker");
    ASSERT_EQ(frame[13], 0xBC, "water-level reset preserves physical Medium fan");
    ASSERT_EQ(frame[17], 55, "water-level reset preserves updated humidity target");
  }
#endif
}

static void test_fan_cap_startup_medium() {
  using namespace esphome::climate;
  for (uint8_t count : {2, 3}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_cap_setup(dev, 2, count);
    ClimateCall call;
    call.fan_mode_ = CLIMATE_FAN_MEDIUM;
    dev.control(call);
    ASSERT(fan_cap_commands(dev).empty(), "startup fan request waits for actual appliance state");
    fan_cap_feed(dev, CCDF_FAN_LOW);
    fan_cap_expect_command(dev, count == 3 ? 0xBC : 0xD0);
    ASSERT_EQ(dev.pub_fan(), int(count == 3 ? CLIMATE_FAN_MEDIUM : CLIMATE_FAN_HIGH),
              "deferred fan request follows the configured capability");
    ASSERT_EQ(dev.raw_setpoint(), 35, "startup command preserves real target instead of default 50%");
    fan_cap_feed(dev, count == 3 ? CCDF_FAN_MEDIUM : CCDF_FAN_HIGH);
    ASSERT_EQ(fan_cap_commands(dev).size(), size_t(1), "subsequent feedback does not replay startup command");
  }
}

static bool fan_cap_has_mode(const esphome::climate::ClimateTraits& traits,
                             esphome::climate::ClimateFanMode mode) {
  return std::find(traits.fan_modes_.begin(), traits.fan_modes_.end(), mode) != traits.fan_modes_.end();
}

static void test_fan_cap_traits() {
  using namespace esphome::climate;
  for (uint8_t version : {0, 1, 2}) {
    for (uint8_t count : {0, 2, 3}) {
      reset_scheduler();
      TestMideaDehum dev;
      dev.set_protocol_version(version);
      if (count != 0) dev.set_fan_speed_count(count);
      const auto check = [&]() {
        const auto traits = dev.traits();
        const bool medium = count == 3 || (count == 0 && version != 2);
        ASSERT(fan_cap_has_mode(traits, CLIMATE_FAN_LOW), "Low is advertised");
        ASSERT(fan_cap_has_mode(traits, CLIMATE_FAN_HIGH), "High is advertised");
        ASSERT_EQ(fan_cap_has_mode(traits, CLIMATE_FAN_MEDIUM), medium,
                  "explicit fan count overrides protocol; omitted count preserves legacy metadata");
        ASSERT_EQ(traits.fan_modes_.size(), size_t(medium ? 3 : 2), "advertised mode count is consistent");
      };
      check();
#ifdef MIDEA_PROTOCOL_AUTO
      if (version == 0) {
        dev.setup();
        advance_time(100);
        dev.inject(V2_DEVICE_ACK, sizeof(V2_DEVICE_ACK));
        ASSERT_EQ(dev.get_protocol_ptr()->version, 2, "auto-detect selected V2 transport");
        check();
        fan_cap_feed(dev, CCDF_FAN_LOW);
        tx_clear(dev);
        ClimateCall call;
        call.fan_mode_ = CLIMATE_FAN_MEDIUM;
        dev.control(call);
        fan_cap_expect_command(dev, count == 3 ? 0xBC : 0xD0);
      }
#endif
    }
  }
}

static void test_fan_cap_legacy_defaults() {
  using namespace esphome::climate;
  for (uint8_t version : {1, 2}) {
    for (uint8_t count : {0, 2}) {
      reset_scheduler();
      TestMideaDehum dev;
      fan_cap_setup(dev, version, count);
      fan_cap_feed(dev, CCDF_FAN_LOW);
      tx_clear(dev);
      ClimateCall call;
      call.fan_mode_ = CLIMATE_FAN_MEDIUM;
      dev.control(call);
      const bool has_medium = count == 0 && version == 1;
      fan_cap_expect_command(dev, version == 2 ? 0xD0 : (has_medium ? 0x3C : 0x50));
      ASSERT_EQ(dev.pub_fan(), int(has_medium ? CLIMATE_FAN_MEDIUM : CLIMATE_FAN_HIGH),
                "legacy and explicit two-speed devices retain their established command behavior");
      fan_cap_feed(dev, CCDF_FAN_MEDIUM);
      ASSERT_EQ(dev.pub_fan(), int(has_medium ? CLIMATE_FAN_MEDIUM : CLIMATE_FAN_HIGH),
                "unconfigured V2 retains its two-speed feedback interpretation");
    }
  }
}

static int run_fan_capability_tests() {
  int total = 0;
  total += run_test("FAN.1 Captured three-speed feedback", test_fan_cap_ccdf_feedback);
  total += run_test("FAN.2 Three-speed wire commands", test_fan_cap_three_speed_commands);
  total += run_test("FAN.3 Unrelated commands preserve Medium", test_fan_cap_medium_preserved);
  total += run_test("FAN.4 Deferred Medium fan", test_fan_cap_startup_medium);
  total += run_test("FAN.5 Fan traits independent of transport", test_fan_cap_traits);
  total += run_test("FAN.6 Existing installations retain defaults", test_fan_cap_legacy_defaults);
  return total;
}

#ifndef TEST_COMBINED
int main() { return run_fan_capability_tests() > 0 ? 1 : 0; }
#endif
