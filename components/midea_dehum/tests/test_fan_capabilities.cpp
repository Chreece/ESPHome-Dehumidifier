#include "fixtures.h"

#include <algorithm>
#include <array>
#include <initializer_list>

// Actual CCDF polled responses, including their original CRC/checksum.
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

// Captured MAD50PS1QWT-A capability response, documented in protocol_v2.md.
// Its Fan group is 10 02 01 03: Low/High, independently of transport version.
static const uint8_t CUBE_FAN_CAPABILITIES[] = {
    0xAA, 0x21, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x03, 0xB5, 0x05,
    0x10, 0x02, 0x01, 0x03, 0x17, 0x02, 0x01, 0x02, 0x1D, 0x02, 0x01, 0x01,
    0x20, 0x02, 0x01, 0x01, 0x2D, 0x02, 0x01, 0x04, 0xC4, 0x0A};

// Bitwise CRC is deliberately independent of the production lookup table.
static uint8_t fan_test_crc8(const uint8_t* data, size_t length) {
  uint8_t crc = 0;
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ ((crc & 1) ? 0x8C : 0);
  }
  return crc;
}

static void fan_test_reseal(std::vector<uint8_t>& frame) {
  frame[1] = frame.size() - 1;
  frame[frame.size() - 2] = fan_test_crc8(frame.data() + 10, frame.size() - 12);
  uint8_t sum = 0;
  for (size_t i = 1; i < frame.size() - 1; ++i) sum += frame[i];
  frame.back() = static_cast<uint8_t>(-sum);
}

static bool fan_test_valid_frame(const std::vector<uint8_t>& frame) {
  if (frame.size() < 12 || frame[0] != 0xAA || frame[1] != frame.size() - 1) return false;
  uint8_t sum = 0;
  for (size_t i = 1; i < frame.size(); ++i) sum += frame[i];
  return sum == 0 && frame[frame.size() - 2] == fan_test_crc8(frame.data() + 10, frame.size() - 12);
}

static std::vector<uint8_t> fan_test_caps(uint8_t profile) {
  std::vector<uint8_t> frame = {
      0xAA, 0, 0xA1, 0, 0, 0, 0, 0, 0x08, 0x03,
      0xB5, 0x01, 0x10, 0x02, 0x01, profile, 0, 0};
  fan_test_reseal(frame);
  return frame;
}

static std::vector<uint8_t> fan_test_status(uint8_t raw = 60) {
  std::vector<uint8_t> frame(std::begin(CCDF_FAN_MEDIUM), std::end(CCDF_FAN_MEDIUM));
  frame[13] = raw;
  fan_test_reseal(frame);
  return frame;
}

static void fan_test_feed(TestMideaDehum& dev, const std::vector<uint8_t>& frame) {
  dev.rx_enqueue(frame.data(), frame.size());
  dev.loop();
}

template<size_t N>
static void fan_test_feed(TestMideaDehum& dev, const uint8_t (&frame)[N]) {
  dev.rx_enqueue(frame, N);
  dev.loop();
}

static std::vector<std::vector<uint8_t>> fan_test_commands(const TestMideaDehum& dev) {
  std::vector<std::vector<uint8_t>> commands;
  for (const auto& frame : dev.uart_.tx_frames) {
    if (frame.data.size() > 17 && frame.data[9] == 0x02 && frame.data[10] == 0x48)
      commands.push_back(frame.data);
  }
  return commands;
}

static std::vector<std::vector<uint8_t>> fan_test_queries(const TestMideaDehum& dev, bool include_more = false) {
  std::vector<std::vector<uint8_t>> queries;
  for (const auto& frame : dev.uart_.tx_frames)
    if (frame.data.size() > 12 && frame.data[9] == 0x03 && frame.data[10] == 0xB5 &&
        (include_more || frame.data[12] == 0))
      queries.push_back(frame.data);
  return queries;
}

static uint32_t fan_test_next_key = 0xFAD00000;
static void fan_test_setup(TestMideaDehum& dev, uint8_t version = 2,
                           uint8_t count = 0, uint32_t preference_key = 0) {
  dev.set_protocol_version(version);
  dev.set_fan_speed_count(count);
  dev.set_fan_preference_key(preference_key ? preference_key : ++fan_test_next_key);
  dev.set_handshake_enabled(false);
  dev.setup();
}

static void fan_test_tick(TestMideaDehum& dev, uint32_t elapsed) {
  for (uint32_t left = elapsed; left > 0;) {
    uint32_t step = std::min<uint32_t>(left, 100);
    advance_time(step);
    dev.loop();
    (void) dev.can_proceed();
    left -= step;
  }
}

static bool fan_test_has_mode(const esphome::climate::ClimateTraits& traits,
                             esphome::climate::ClimateFanMode mode) {
  return std::find(traits.fan_modes_.begin(), traits.fan_modes_.end(), mode) != traits.fan_modes_.end();
}

static void fan_test_expect_modes(TestMideaDehum& dev, uint8_t profile) {
  using namespace esphome::climate;
  auto traits = dev.traits();
  ASSERT_EQ(fan_test_has_mode(traits, CLIMATE_FAN_AUTO), profile == 2, "Auto appears only for Auto-only profile");
  ASSERT_EQ(fan_test_has_mode(traits, CLIMATE_FAN_LOW), profile != 2, "Low follows resolved profile");
  ASSERT_EQ(fan_test_has_mode(traits, CLIMATE_FAN_MEDIUM), profile == 0 || profile == 7,
            "Unknown remains generic; known three-speed advertises Medium");
  ASSERT_EQ(fan_test_has_mode(traits, CLIMATE_FAN_HIGH), profile != 2, "High follows resolved profile");
  ASSERT_EQ(traits.fan_modes_.size(), size_t(profile == 2 ? 1 : profile == 3 ? 2 : 3),
            "No unsupported or duplicate fan modes advertised");
}

static void fan_test_expect_write(TestMideaDehum& dev, uint8_t wire) {
  auto frames = fan_test_commands(dev);
  ASSERT_EQ(frames.size(), size_t(1), "Exactly one state command transmitted");
  if (frames.size() != 1) return;
  ASSERT_EQ(frames[0][13], wire, "Requested fan has a distinct wire encoding");
  ASSERT_EQ(frames[0][11] & 1, 1, "Fan change preserves power");
  ASSERT_EQ(frames[0][12], 2, "Fan change preserves Continuous mode");
  ASSERT(fan_test_valid_frame(frames[0]), "Fan command CRC and checksum are valid");
}

static void test_fan_profiles_independent_of_transport() {
  for (uint8_t version : {uint8_t(0), uint8_t(1), uint8_t(2)}) {
    for (uint8_t profile : {uint8_t(2), uint8_t(3), uint8_t(7)}) {
      reset_scheduler();
      TestMideaDehum dev;
      fan_test_setup(dev, version);
      ASSERT_EQ(dev.get_fan_profile(), 0, "Unconfigured profile begins unknown, not two-speed");
      ASSERT(dev.supports_medium_fan(), "Unknown firmware keeps generic Medium command support");
      fan_test_expect_modes(dev, 0);
      const auto before = dev.get_state();
      fan_test_feed(dev, profile == 3
          ? std::vector<uint8_t>(std::begin(CUBE_FAN_CAPABILITIES), std::end(CUBE_FAN_CAPABILITIES))
          : fan_test_caps(profile));
      ASSERT_EQ(dev.get_detected_fan_profile(), profile, "B5 exact profile recognized");
      ASSERT_EQ(dev.get_fan_profile(), profile, "Effective profile follows physical B5 capability");
      fan_test_expect_modes(dev, profile);
      ASSERT(dev.can_proceed(), "Fresh recognized capabilities release startup gate");
      ASSERT_EQ(dev.raw_fan(), before.fanSpeed, "Discovery does not change device fan setting");
      ASSERT_EQ(dev.raw_setpoint(), before.humiditySetpoint, "Discovery preserves humidity setpoint");
      ASSERT_EQ(dev.raw_power(), before.powerOn, "Discovery preserves power");
      ASSERT(fan_test_commands(dev).empty(), "Discovery never sweeps or writes appliance settings");
    }
  }
}

static void test_fan_override_and_b5_precedence() {
  for (uint8_t count : {uint8_t(2), uint8_t(3)}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev, 2, count);
    const uint8_t expected = count == 2 ? 3 : 7;
    ASSERT(dev.can_proceed(), "Explicit override does not hold startup");
    fan_test_feed(dev, fan_test_caps(count == 2 ? 7 : 3));
    ASSERT_EQ(dev.get_fan_profile(), expected, "Explicit override wins over contradictory B5");
    fan_test_expect_modes(dev, expected);
  }
  reset_scheduler();
  TestMideaDehum dev;
  fan_test_setup(dev);
  for (int i = 0; i < 3; ++i) fan_test_feed(dev, CCDF_FAN_MEDIUM);
  ASSERT_EQ(dev.get_fan_profile(), 7, "Repeated physical Medium establishes observed profile");
  fan_test_feed(dev, fan_test_caps(3));
  ASSERT_EQ(dev.get_fan_profile(), 3, "Fresh authoritative B5 overrides passive observation");
  fan_test_feed(dev, fan_test_caps(7));
  ASSERT_EQ(dev.get_fan_profile(), 3, "Conflicting later B5 cannot flap first recognized profile");
  fan_test_feed(dev, fan_test_caps(3));
  ASSERT_EQ(dev.get_fan_profile(), 3, "Repeated matching B5 is idempotent");
}

static void test_fan_feedback_and_distinct_commands() {
  using namespace esphome::climate;
  for (uint8_t version : {uint8_t(1), uint8_t(2)}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev, version);
    fan_test_feed(dev, fan_test_caps(7));
    fan_test_feed(dev, CCDF_FAN_HIGH);
    const ClimateFanMode modes[] = {CLIMATE_FAN_LOW, CLIMATE_FAN_MEDIUM, CLIMATE_FAN_HIGH};
    const uint8_t raw[] = {40, 60, 80};
    int observed = CLIMATE_FAN_HIGH;
    for (size_t i = 0; i < 3; ++i) {
      tx_clear(dev);
      ClimateCall call;
      call.fan_mode_ = modes[i];
      dev.control(call);
      fan_test_expect_write(dev, raw[i] | (version == 2 ? 0x80 : 0));
      ASSERT_EQ(dev.pub_fan(), observed, "Requested fan is not published before physical acknowledgement");
      ASSERT_EQ(dev.raw_setpoint(), 35, "Fan command preserves reported humidity target");
      fan_test_feed(dev, fan_test_status(raw[i]));
      ASSERT_EQ(dev.pub_fan(), int(modes[i]), "Physical readback publishes exact fan level");
      observed = modes[i];
    }
  }
}

static void test_fan_unknown_and_unsupported_selection() {
  using namespace esphome::climate;
  TestMideaDehum dev;
  fan_test_setup(dev);
  ASSERT_EQ(dev.pub_fan(), -1, "No physical status means no invented fan state");
  fan_test_feed(dev, CCDF_FAN_LOW);
  ClimateCall call;
  call.fan_mode_ = CLIMATE_FAN_MEDIUM;
  tx_clear(dev);
  dev.control(call);
  fan_test_expect_write(dev, 0xBC);
  ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Optimistic requested Medium is not capability evidence");
  ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_LOW), "Unknown device still reports actual Low until readback");
  for (int i = 0; i < 3; ++i) fan_test_feed(dev, CCDF_FAN_LOW);
  ASSERT_EQ(dev.get_fan_profile(), 0, "Missing Medium does not imply two speeds");
  fan_test_feed(dev, fan_test_caps(3));
  tx_clear(dev);
  dev.control(call);
  ASSERT(fan_test_commands(dev).empty(), "Confirmed two-speed Medium request is ignored, not changed to High");
  ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_LOW), "Unsupported request leaves feedback unchanged");
  fan_test_feed(dev, CCDF_FAN_MEDIUM);
  ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_MEDIUM), "Raw Medium is reported honestly even with contradictory capabilities");
  ASSERT_EQ(dev.get_fan_profile(), 3, "Physical anomaly does not override authoritative B5");
}

static void test_fan_startup_pending_request() {
  using namespace esphome::climate;
  for (uint8_t profile : {uint8_t(3), uint8_t(7)}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    ClimateCall call;
    call.fan_mode_ = CLIMATE_FAN_MEDIUM;
    dev.control(call);
    ASSERT(fan_test_commands(dev).empty(), "Startup fan waits for actual MCU state");
    ASSERT_EQ(dev.pub_fan(), -1, "Startup request is not fake physical feedback");
    fan_test_feed(dev, fan_test_caps(profile));
    tx_clear(dev);
    fan_test_feed(dev, CCDF_FAN_LOW);
    if (profile == 7) fan_test_expect_write(dev, 0xBC);
    else ASSERT(fan_test_commands(dev).empty(), "Queued unsupported Medium is discarded when B5 resolves two speeds");
    ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_LOW), "First physical status stays visible while request awaits acknowledgement");
    ASSERT_EQ(dev.raw_setpoint(), 35, "Deferred command preserves real target rather than default50");
  }
}

static void test_fan_other_commands_preserve_raw_medium() {
  for (uint8_t profile : {uint8_t(0), uint8_t(3), uint8_t(7)}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    if (profile) fan_test_feed(dev, fan_test_caps(profile));
    fan_test_feed(dev, CCDF_FAN_MEDIUM);
    tx_clear(dev);
    esphome::climate::ClimateCall humidity;
    humidity.target_humidity_ = 55;
    dev.control(humidity);
    fan_test_expect_write(dev, 0xBC);
#ifdef USE_MIDEA_DEHUM_BEEP
    tx_clear(dev);
    dev.set_beep_state(!dev.get_beep_state());
    fan_test_expect_write(dev, 0xBC);
#endif
#ifdef USE_MIDEA_DEHUM_TIMER
    tx_clear(dev);
    dev.set_timer_hours(2, false);
    fan_test_expect_write(dev, 0xBC);
#endif
#ifdef USE_MIDEA_DEHUM_RESET_WATER_LEVEL
    tx_clear(dev);
    dev.sendResetWaterLevel();
    ASSERT_EQ(dev.uart_.tx_count(), size_t(1), "One reset command transmitted");
    if (dev.uart_.tx_count() == 1) {
      const auto& frame = dev.uart_.tx_at(0).data;
      ASSERT_EQ(frame[9], 3, "Water reset retains its own message type");
      ASSERT_EQ(frame[10], 0xC8, "Water reset retains its own marker");
      ASSERT_EQ(frame[13], 0xBC, "Water reset does not collapse physical Medium to High");
    }
#endif
  }
}

static void test_fan_rejected_startup_preserves_other_requests() {
  using namespace esphome::climate;
  for (int other = 0; other < 3; ++other) {
#ifndef USE_MIDEA_DEHUM_BEEP
    if (other == 1) continue;
#endif
#ifndef USE_MIDEA_DEHUM_TIMER
    if (other == 2) continue;
#endif
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    ClimateCall fan;
    fan.fan_mode_ = CLIMATE_FAN_MEDIUM;
    dev.control(fan);
    bool beep_requested = false;
    if (other == 0) {
      ClimateCall humidity;
      humidity.target_humidity_ = 55;
      dev.control(humidity);
    }
#ifdef USE_MIDEA_DEHUM_BEEP
    if (other == 1) {
      beep_requested = !dev.get_beep_state();
      dev.set_beep_state(beep_requested);
    }
#endif
#ifdef USE_MIDEA_DEHUM_TIMER
    if (other == 2) dev.set_timer_hours(2, false);
#endif
    fan_test_feed(dev, fan_test_caps(3));
    ASSERT(fan_test_commands(dev).empty(), "All startup requests still wait for real status");
    tx_clear(dev);
    fan_test_feed(dev, CCDF_FAN_LOW);
    fan_test_expect_write(dev, 0xA8);
    ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_LOW), "Rejecting queued Medium keeps physical Low visible");
    auto frames = fan_test_commands(dev);
    if (frames.size() != 1) continue;
    if (other == 0) ASSERT_EQ(frames[0][17], 55, "Queued humidity survives rejection of unsupported fan");
    if (other == 1) ASSERT_EQ((frames[0][11] & 0x40) != 0, beep_requested,
                              "Queued beep toggle survives rejection of unsupported fan");
    if (other == 2) ASSERT_EQ(frames[0][15], 0x88, "Queued2h timer follows real ON state after fan rejection");
  }
}

static void test_fan_passive_medium_learning() {
  using namespace esphome::climate;
  TestMideaDehum dev;
  fan_test_setup(dev);
  fan_test_feed(dev, CCDF_FAN_LOW);
  ClimateCall request;
  request.fan_mode_ = CLIMATE_FAN_MEDIUM;
  dev.control(request);
  tx_clear(dev);
  for (int i = 0; i < 2; ++i) {
    fan_test_feed(dev, CCDF_FAN_MEDIUM);
    ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Fewer than three physical reports do not establish a profile");
  }
  fan_test_feed(dev, CCDF_FAN_MEDIUM);
  ASSERT_EQ(dev.get_detected_fan_profile(), 7, "Three valid manual-mode polled Medium reports establish three speeds");
  ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_MEDIUM), "Learning preserves truthful physical feedback");
  ASSERT(fan_test_commands(dev).empty(), "Passive learning sends no control commands");
  for (int i = 0; i < 5; ++i) fan_test_feed(dev, CCDF_FAN_LOW);
  ASSERT_EQ(dev.get_fan_profile(), 7, "Subsequent Low reports do not downgrade learned capability");
}

static void test_fan_rejects_nonphysical_medium_evidence() {
  for (int kind = 0; kind < 10; ++kind) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    auto frame = fan_test_status();
    if (kind == 0) frame[13] = 61;
    if (kind == 1) frame[11] = 0;           // off
    if (kind == 2) frame[12] = 3;           // Smart
    if (kind == 3) frame[12] = 4;           // Clothes drying
    if (kind == 4) frame[19] |= 0x20;       // Sleep
    if (kind == 5) frame[20] |= 0x80;       // Defrost
    if (kind == 6) frame[31] = 38;          // Bucket full
    if (kind == 7) frame[9] = 2;            // push instead of polled response
    fan_test_reseal(frame);
    if (kind == 8) frame[frame.size() - 2] ^= 1;  // damaged payload CRC
    if (kind == 9) frame.back() ^= 1;            // damaged checksum
    for (int i = 0; i < 4; ++i) fan_test_feed(dev, frame);
    ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Nonqualifying or corrupt Medium must not establish capabilities");
  }

  reset_scheduler();
  TestMideaDehum dev;
  fan_test_setup(dev);
  fan_test_feed(dev, CCDF_FAN_LOW);
  tx_clear(dev);
  esphome::climate::ClimateCall call;
  call.fan_mode_ = esphome::climate::CLIMATE_FAN_MEDIUM;
  dev.control(call);
  auto frames = fan_test_commands(dev);
  if (!frames.empty()) for (int i = 0; i < 3; ++i) fan_test_feed(dev, frames[0]);
  ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Local set-state echo is not physical fan capability evidence");
#ifdef USE_MIDEA_DEHUM_RESET_WATER_LEVEL
  tx_clear(dev);
  dev.sendResetWaterLevel();
  if (dev.uart_.tx_count() == 1) {
    auto echo = dev.uart_.tx_at(0).data;
    for (int i = 0; i < 3; ++i) fan_test_feed(dev, echo);
  }
  ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Local03/C8 reset echo is not mistaken for a 36-byte poll");
#endif
}

static void test_fan_b5_validation() {
  for (int kind = 0; kind < 11; ++kind) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    auto frame = fan_test_caps(7);
    if (kind == 0) frame[12] = 0x11;       // another capability
    if (kind == 1) frame[13] = 0;          // wrong capability type
    if (kind == 2) frame[15] = 0xFF;       // unknown profile
    if (kind == 3) frame[14] = 2;          // value overlaps CRC trailer
    if (kind == 4) frame[11] = 2;          // advertised group count exceeds actual groups
    if (kind == 5) frame[9] = 2;          // wrong response kind
    if (kind == 6) frame[2] = 0xAC;        // wrong appliance family
    if (kind == 7) {
      frame = {0xAA, 0, 0xA1, 0, 0, 0, 0, 0, 8, 3,
               0xB5, 2, 0x10, 2, 1, 7, 0x17, 2, 2, 1, 0, 0};
    }                                    // valid first group, truncated second group
    fan_test_reseal(frame);
    if (kind == 8) frame[frame.size() - 2] ^= 1;
    if (kind == 9) frame.back() ^= 1;
    if (kind == 10) frame[1] -= 1;
    fan_test_feed(dev, frame);
    ASSERT_EQ(dev.get_detected_fan_profile(), 0, "Malformed, unrelated, or unknown B5 does not change capabilities");
    ASSERT_EQ(dev.get_fan_profile(), 0, "Invalid discovery keeps honest unknown fallback");
    ASSERT(fan_test_commands(dev).empty(), "Invalid capability packet sends no device control");
  }
  reset_scheduler();
  TestMideaDehum dev;
  fan_test_setup(dev);
  fan_test_feed(dev, fan_test_caps(7));
  auto unrelated = fan_test_caps(3);
  unrelated[12] = 0x17;
  fan_test_reseal(unrelated);
  fan_test_feed(dev, unrelated);
  ASSERT_EQ(dev.get_fan_profile(), 7, "Additional capability page without a fan does not erase profile");
}

static void test_fan_auto_encoding_and_feedback() {
  using namespace esphome::climate;
  for (uint8_t observed_auto : {uint8_t(101), uint8_t(102)}) {
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev);
    fan_test_feed(dev, fan_test_caps(2));
    fan_test_feed(dev, CCDF_FAN_LOW);
    if (observed_auto == 102) {
      for (int i = 0; i < 3; ++i) fan_test_feed(dev, fan_test_status(102));
      ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_AUTO), "Raw102 Auto readback is recognized");
      fan_test_feed(dev, CCDF_FAN_LOW);
    }
    tx_clear(dev);
    ClimateCall call;
    call.fan_mode_ = CLIMATE_FAN_AUTO;
    dev.control(call);
    fan_test_expect_write(dev, observed_auto | 0x80);
    ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_LOW), "Auto request waits for actual Auto feedback");
    fan_test_feed(dev, fan_test_status(observed_auto));
    ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_AUTO), "Raw101/102 publishes Auto, never High");
    tx_clear(dev);
    ClimateCall humidity;
    humidity.target_humidity_ = 55;
    dev.control(humidity);
    fan_test_expect_write(dev, observed_auto | 0x80);
    tx_clear(dev);
    call.fan_mode_ = CLIMATE_FAN_HIGH;
    dev.control(call);
    ASSERT(fan_test_commands(dev).empty(), "Auto-only device rejects unsupported High");
  }
}

static void test_fan_unknown_auto_observation_and_cache() {
  using namespace esphome::climate;
  constexpr uint32_t key = 0xCAFE5602;
  {
    TestMideaDehum dev;
    fan_test_setup(dev, 2, 0, key);
    auto automatic = fan_test_status(102);
    automatic[12] = 3;
    fan_test_reseal(automatic);
    for (int i = 0; i < 2; ++i) {
      fan_test_feed(dev, automatic);
      ASSERT(!fan_test_has_mode(dev.traits(), CLIMATE_FAN_AUTO), "Fewer than three Auto observations do not invent an Auto option");
    }
    fan_test_feed(dev, automatic);
    ASSERT_EQ(dev.get_fan_profile(), 0, "Observed Auto does not invent a full speed profile");
    ASSERT(fan_test_has_mode(dev.traits(), CLIMATE_FAN_AUTO), "Validated Auto observations add Auto to unresolved profile");
    ASSERT(fan_test_has_mode(dev.traits(), CLIMATE_FAN_MEDIUM), "Learning Auto does not remove unknown manual speeds");
    ASSERT_EQ(dev.traits().fan_modes_.size(), size_t(4), "Unknown plus observed Auto exposes four distinct options");
    ASSERT_EQ(dev.pub_fan(), int(CLIMATE_FAN_AUTO), "Smart-mode Auto readback is reported honestly");
    ASSERT(fan_test_commands(dev).empty(), "Auto observation never sends a fan sweep");
  }
  reset_scheduler();
  TestMideaDehum restored;
  fan_test_setup(restored, 2, 0, key);
  ASSERT_EQ(restored.get_fan_profile(), 0, "Cached Auto observation does not fabricate profile2");
  ASSERT(fan_test_has_mode(restored.traits(), CLIMATE_FAN_AUTO), "Learned Auto survives restart under the same device key");
  ASSERT(!restored.can_proceed(), "Cached Auto retains fresh per-boot capability check");
  fan_test_feed(restored, CCDF_FAN_LOW);
  tx_clear(restored);
  ClimateCall call;
  call.fan_mode_ = CLIMATE_FAN_AUTO;
  restored.control(call);
  fan_test_expect_write(restored, 0xE6);
}

static void test_fan_bounded_probe_and_startup_gate() {
  TestMideaDehum dev;
  fan_test_setup(dev);
  ASSERT_EQ(dev.get_setup_priority(), 220.0f, "Fan discovery starts before API connections");
  ASSERT(!dev.can_proceed(), "Unknown capabilities initially hold connection setup");
  fan_test_feed(dev, CCDF_FAN_LOW);
  fan_test_tick(dev, 8000);
  ASSERT(dev.can_proceed(), "Unresponsive capabilities cannot hold startup beyond8seconds");
  auto queries = fan_test_queries(dev);
  ASSERT_EQ(queries.size(), size_t(3), "Discovery uses only three bounded capability probes");
#ifdef USE_MIDEA_DEHUM_CAPABILITIES
  ASSERT_EQ(fan_test_queries(dev, true).size(), size_t(4), "Optional diagnostic adds only one existing extra-page query");
#else
  ASSERT_EQ(fan_test_queries(dev, true).size(), size_t(3), "Core discovery has no dependency on optional diagnostic page");
#endif
  if (queries.size() >= 3) {
    ASSERT_EQ(queries[0].size(), size_t(15), "First B5 query uses captured three-byte format");
    ASSERT_EQ(queries[0][10], 0xB5, "First query is B5");
    ASSERT_EQ(queries[0][11], 1, "First query subtype retained");
    ASSERT_EQ(queries[0][12], 0, "First query requests base capability page");
    ASSERT_EQ(queries[2].size(), size_t(16), "Final probe includes legacy four-byte request fallback");
    for (const auto& query : queries) ASSERT(fan_test_valid_frame(query), "Capability query has valid CRC/checksum");
  }
  fan_test_tick(dev, 20000);
  ASSERT_EQ(fan_test_queries(dev).size(), queries.size(), "No periodic capability traffic after bounded probe window");
  ASSERT_EQ(dev.get_fan_profile(), 0, "Probe timeout remains unknown, not false two-speed");
  ASSERT(fan_test_commands(dev).empty(), "Capability probes never cycle device fan");
}

static void test_fan_gate_without_status_and_time_wrap() {
  for (uint64_t start : {uint64_t(0), uint64_t(0xFFFFFFFF) - 2000}) {
    reset_scheduler();
    test_time_ms = start;
    TestMideaDehum dev;
    fan_test_setup(dev);
    ASSERT(!dev.can_proceed(), "Gate starts closed even near millis wrap");
    fan_test_tick(dev, 7999);
    ASSERT(!dev.can_proceed(), "No-response gate remains bounded from actual setup time");
    fan_test_tick(dev, 1);
    ASSERT(dev.can_proceed(), "At8seconds gate opens including millis wrap");
    ASSERT(fan_test_queries(dev).empty(), "No capability traffic before the first real device status");
    ASSERT_EQ(dev.get_fan_profile(), 0, "Missing MCU status creates no fabricated capability");
  }
}

static void test_fan_preference_lifecycle() {
  constexpr uint32_t key = 0xCAFE5601;
  {
    TestMideaDehum dev;
    fan_test_setup(dev, 2, 0, key);
    fan_test_feed(dev, fan_test_caps(3));
    for (int i = 0; i < 4; ++i) fan_test_feed(dev, fan_test_caps(3));
    ASSERT_EQ(esphome::global_preferences->make_count(key), size_t(1), "One preference object created for this device setup");
    ASSERT_EQ(esphome::global_preferences->save_count(key), size_t(1), "Repeated capabilities do not wear flash");
  }
  reset_scheduler();
  {
    TestMideaDehum dev;
    fan_test_setup(dev, 2, 0, key);
    ASSERT_EQ(dev.get_fan_profile(), 3, "Cached profile is available before API discovery");
    ASSERT(!dev.can_proceed(), "Cache does not suppress fresh per-boot discovery");
    fan_test_feed(dev, CCDF_FAN_LOW);
    fan_test_tick(dev, 100);
    ASSERT(!fan_test_queries(dev).empty(), "Cached profile still queries current appliance");
    fan_test_feed(dev, fan_test_caps(7));
    ASSERT_EQ(dev.get_fan_profile(), 7, "Fresh B5 replaces stale cached device profile");
    ASSERT(dev.can_proceed(), "Fresh cache validation releases connection gate");
    ASSERT_EQ(esphome::global_preferences->make_count(key), size_t(2), "One allocation per boot, not per load/save");
    ASSERT_EQ(esphome::global_preferences->save_count(key), size_t(2), "Changed profile is saved once");
  }
  reset_scheduler();
  TestMideaDehum other;
  fan_test_setup(other, 2, 0, key + 1);
  ASSERT_EQ(other.get_fan_profile(), 0, "Another device key cannot inherit cached fan profile");
}

static void test_fan_observed_medium_auto_union() {
  using namespace esphome::climate;
  for (bool auto_first : {false, true}) {
    reset_scheduler();
    const uint32_t key = 0xCAFE5700 + auto_first;
    {
      TestMideaDehum dev;
      fan_test_setup(dev, 2, 0, key);
      const uint8_t order[] = {uint8_t(auto_first ? 102 : 60), uint8_t(auto_first ? 60 : 102)};
      for (uint8_t raw : order)
        for (int i = 0; i < 3; ++i) fan_test_feed(dev, fan_test_status(raw));
      ASSERT_EQ(dev.get_fan_profile(), 7, "Observed Medium establishes three manual speeds");
      ASSERT(fan_test_has_mode(dev.traits(), CLIMATE_FAN_AUTO), "Observed Auto remains available regardless of learning order");
      ASSERT(fan_test_has_mode(dev.traits(), CLIMATE_FAN_MEDIUM), "Observing Auto does not erase observed Medium");
      ASSERT_EQ(dev.traits().fan_modes_.size(), size_t(4), "Independent positive observations are combined");
      ASSERT(fan_test_commands(dev).empty(), "Combining observations never probes fan outputs");
    }
    reset_scheduler();
    TestMideaDehum restored;
    fan_test_setup(restored, 2, 0, key);
    ASSERT_EQ(restored.get_fan_profile(), 7, "Observed manual capability survives restart");
    ASSERT(fan_test_has_mode(restored.traits(), CLIMATE_FAN_AUTO), "Observed Auto union survives restart");
    ASSERT_EQ(restored.traits().fan_modes_.size(), size_t(4), "Cached provenance retains both observed capabilities");
    fan_test_feed(restored, fan_test_caps(7));
    fan_test_expect_modes(restored, 7);
    ASSERT(!fan_test_has_mode(restored.traits(), CLIMATE_FAN_AUTO), "Fresh exhaustive B5 replaces a prior observational union");
  }
}

static void test_fan_fresh_status_can_expand_stale_cache() {
  for (uint8_t cached : {uint8_t(2), uint8_t(3)}) {
    reset_scheduler();
    const uint32_t key = 0xCAFE5800 + cached;
    {
      TestMideaDehum dev;
      fan_test_setup(dev, 2, 0, key);
      fan_test_feed(dev, fan_test_caps(cached));
    }
    reset_scheduler();
    TestMideaDehum dev;
    fan_test_setup(dev, 2, 0, key);
    ASSERT_EQ(dev.get_fan_profile(), cached, "Boot restores previous restrictive profile provisionally");
    for (int i = 0; i < 3; ++i) fan_test_feed(dev, CCDF_FAN_MEDIUM);
    ASSERT_EQ(dev.get_fan_profile(), 7, "Current physical Medium can expand a stale cache without fresh B5");
    ASSERT(fan_test_has_mode(dev.traits(), esphome::climate::CLIMATE_FAN_MEDIUM), "Current hardware evidence unlocks Medium");
    fan_test_feed(dev, fan_test_caps(cached));
    ASSERT_EQ(dev.get_fan_profile(), cached, "Fresh current-boot B5 outranks passive observation");
    for (int i = 0; i < 4; ++i) fan_test_feed(dev, CCDF_FAN_MEDIUM);
    ASSERT_EQ(dev.get_fan_profile(), cached, "Later physical anomaly cannot rewrite current authoritative B5");
    fan_test_expect_modes(dev, cached);
    ASSERT_EQ(esphome::global_preferences->save_count(key), size_t(3), "Cache, fresh observation, and fresh capability each persist once");
  }
}

static int run_fan_capability_tests() {
  int total = 0;
  total += run_test("FAN.1 Automatic profiles independent of protocol", test_fan_profiles_independent_of_transport);
  total += run_test("FAN.2 Override and discovery evidence precedence", test_fan_override_and_b5_precedence);
  total += run_test("FAN.3 Distinct commands and truthful feedback", test_fan_feedback_and_distinct_commands);
  total += run_test("FAN.4 Unknown fallback and unsupported requests", test_fan_unknown_and_unsupported_selection);
  total += run_test("FAN.5 Deferred fan request resolves against discovery", test_fan_startup_pending_request);
  total += run_test("FAN.6 Unrelated commands preserve Medium", test_fan_other_commands_preserve_raw_medium);
  total += run_test("FAN.7 Passive Medium evidence", test_fan_passive_medium_learning);
  total += run_test("FAN.8 Reject nonphysical capability evidence", test_fan_rejects_nonphysical_medium_evidence);
  total += run_test("FAN.9 Validate full B5 envelope and groups", test_fan_b5_validation);
  total += run_test("FAN.10 Auto encoding and physical feedback", test_fan_auto_encoding_and_feedback);
  total += run_test("FAN.11 Bounded read-only discovery probes", test_fan_bounded_probe_and_startup_gate);
  total += run_test("FAN.12 Bounded setup without MCU and millis wrap", test_fan_gate_without_status_and_time_wrap);
  total += run_test("FAN.13 Per-device cached profile lifecycle", test_fan_preference_lifecycle);
  total += run_test("FAN.14 Unknown profile plus observed Auto", test_fan_unknown_auto_observation_and_cache);
  total += run_test("FAN.15 Rejected startup fan preserves other requests", test_fan_rejected_startup_preserves_other_requests);
  total += run_test("FAN.16 Observed Medium and Auto union across restart", test_fan_observed_medium_auto_union);
  total += run_test("FAN.17 Current physical evidence expands stale cache", test_fan_fresh_status_can_expand_stale_cache);
  return total;
}

#ifndef TEST_COMBINED
int main() { return run_fan_capability_tests() > 0 ? 1 : 0; }
#endif
