// Minimal ESPHome stubs for host-side unit testing.
// Provides just enough of the ESPHome API so midea_dehum_*.cpp can compile
// with a standard C++17 compiler (g++/clang++).
#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <optional>
#include <utility>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

// ── Logging ─────────────────────────────────────────────────────────────

#define ESP_LOGD(tag, fmt, ...) printf("[DEBUG %s] " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) printf("[INFO  %s] " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) printf("[WARN  %s] " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) printf("[ERROR %s] " fmt "\n", tag, ##__VA_ARGS__)
#define ESP_LOGCONFIG(tag, fmt, ...) printf("[CONFIG %s] " fmt "\n", tag, ##__VA_ARGS__)

// ESPHome compile-time log-level constants (from esphome/core/log.h).
// Used by #if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_DEBUG guards so that
// debug-only code (e.g. hex-string building) is compiled out in production.
#define ESPHOME_LOG_LEVEL_NONE         0
#define ESPHOME_LOG_LEVEL_ERROR        1
#define ESPHOME_LOG_LEVEL_WARN         2
#define ESPHOME_LOG_LEVEL_INFO         3
#define ESPHOME_LOG_LEVEL_CONFIG       4
#define ESPHOME_LOG_LEVEL_DEBUG        5
#define ESPHOME_LOG_LEVEL_VERBOSE      6
#define ESPHOME_LOG_LEVEL_VERY_VERBOSE 7
#define ESPHOME_LOG_LEVEL ESPHOME_LOG_LEVEL_VERBOSE

#define ESPHOME_VERSION_CODE VERSION_CODE(2026, 4, 0)
#define VERSION_CODE(major, minor, patch) ((major) << 16 | (minor) << 8 | (patch))

// ── Time and scheduling ─────────────────────────────────────────────────
// Reads do not advance time. Tests explicitly advance to callback deadlines.
inline uint64_t test_time_ms = 0;
inline uint32_t millis() { return static_cast<uint32_t>(test_time_ms); }

struct SchedulerEntry {
  const void* owner;
  std::string name;
  uint64_t trigger_ms;
  std::function<void()> fn;
};

inline std::vector<SchedulerEntry>& scheduler_queue() {
  static std::vector<SchedulerEntry> q;
  return q;
}

inline bool scheduler_cancel_timeout(const void* owner, const std::string& name) {
  auto& q = scheduler_queue();
  size_t before = q.size();
  q.erase(std::remove_if(q.begin(), q.end(), [&](const SchedulerEntry& e) {
    return e.owner == owner && e.name == name;
  }), q.end());
  return q.size() != before;
}

inline void scheduler_set_timeout(const void* owner, const std::string& name, uint32_t delay_ms,
                                  std::function<void()> fn) {
  scheduler_cancel_timeout(owner, name);
  scheduler_queue().push_back({owner, name, test_time_ms + delay_ms, std::move(fn)});
}

inline void advance_time(uint32_t duration_ms) {
  const uint64_t end = test_time_ms + duration_ms;
  unsigned iterations = 0;
  while (!scheduler_queue().empty()) {
    auto& q = scheduler_queue();
    auto next = std::min_element(q.begin(), q.end(), [](const SchedulerEntry& a, const SchedulerEntry& b) {
      return a.trigger_ms < b.trigger_ms;
    });
    if (next->trigger_ms > end) break;
    assert(++iterations < 100000 && "scheduler callback loop");
    test_time_ms = next->trigger_ms;
    auto fn = std::move(next->fn);
    q.erase(next);
    fn();
  }
  test_time_ms = end;
}

inline void reset_scheduler() {
  scheduler_queue().clear();
  test_time_ms = 0;
}

// Legacy helpers advance to the next deadline, not all future callbacks.
inline void run_scheduler_once() {
  if (scheduler_queue().empty()) return;
  auto next = std::min_element(scheduler_queue().begin(), scheduler_queue().end(),
                              [](const SchedulerEntry& a, const SchedulerEntry& b) {
    return a.trigger_ms < b.trigger_ms;
  });
  advance_time(static_cast<uint32_t>(next->trigger_ms - test_time_ms));
}
inline void run_scheduler() { run_scheduler_once(); }

// ── Namespace shims ─────────────────────────────────────────────────────

namespace esphome {

namespace setup_priority {
static constexpr float BEFORE_CONNECTION = 220.0f;
}

// —— Core ——
class Component {
public:
  virtual ~Component() {
    auto& q = scheduler_queue();
    q.erase(std::remove_if(q.begin(), q.end(), [this](const SchedulerEntry& e) {
      return e.owner == this;
    }), q.end());
  }
  virtual void setup() {}
  virtual void dump_config() {}
  virtual void loop() {}
  virtual float get_setup_priority() const { return 0; }
  virtual bool can_proceed() { return true; }
};

namespace scheduler {
inline void set_timeout(Component* owner, const std::string& name, uint32_t delay_ms,
                        std::function<void()> fn) {
  scheduler_set_timeout(owner, name, delay_ms, std::move(fn));
}
}  // namespace scheduler

inline void safe_reboot() {
  printf("[REBOOT]\n");
}

// —— Preferences ——
inline std::map<uint32_t, std::vector<uint8_t>> test_preference_values;
inline std::map<uint32_t, size_t> test_preference_saves;
inline std::map<uint32_t, size_t> test_preference_creations;

class ESPPreferenceObject {
public:
  ESPPreferenceObject() = default;
  explicit ESPPreferenceObject(uint32_t key) : key_(key), valid_(true) {}
  template <typename T> bool save(const T* value) {
    if (!valid_) return false;
    const auto* bytes = reinterpret_cast<const uint8_t*>(value);
    test_preference_values[key_] = std::vector<uint8_t>(bytes, bytes + sizeof(T));
    ++test_preference_saves[key_];
    return true;
  }
  template <typename T> bool load(T* value) const {
    if (!valid_) return false;
    const auto it = test_preference_values.find(key_);
    if (it == test_preference_values.end() || it->second.size() != sizeof(T)) return false;
    std::memcpy(value, it->second.data(), sizeof(T));
    return true;
  }
private:
  uint32_t key_{0};
  bool valid_{false};
};

class ESPPreferences {
public:
  template <typename T> ESPPreferenceObject make_preference(uint32_t key, bool = true) {
    ++test_preference_creations[key];
    return ESPPreferenceObject(key);
  }
  bool sync() { return true; }
  size_t save_count(uint32_t key) const { return test_preference_saves[key]; }
  size_t make_count(uint32_t key) const { return test_preference_creations[key]; }
  void reset() {
    test_preference_values.clear();
    test_preference_saves.clear();
    test_preference_creations.clear();
  }
};
inline ESPPreferences* global_preferences = new ESPPreferences();
inline void reset_test_preferences() { global_preferences->reset(); }

// —— Application ——
struct Application {
  // Provides the scheduler that the component code references as App.scheduler
  struct Scheduler {
    template <typename... Args>
    void set_timeout(Component* owner, const std::string& name, uint32_t delay_ms, Args&&... args) {
      std::function<void()> fn(std::forward<Args>(args)...);
      scheduler_set_timeout(owner, name, delay_ms, std::move(fn));
    }
    bool cancel_timeout(Component* owner, const std::string& name) {
      return scheduler_cancel_timeout(owner, name);
    }
  };
  Scheduler scheduler;
  void safe_reboot() { printf("[REBOOT]\n"); }
};
inline Application App;

// —— UART ——
namespace uart {

class UARTComponent {
public:
  virtual bool read_byte(uint8_t* out)                      = 0;
  virtual int available()                                   = 0;
  virtual void write_array(const uint8_t* data, size_t len) = 0;
};

class UARTDevice {
public:
  void set_uart_parent(UARTComponent* uart) { uart_parent_ = uart; }
  void write_array(const uint8_t* data, size_t len) {
    if (uart_parent_) uart_parent_->write_array(data, len);
  }

protected:
  UARTComponent* uart_parent_{nullptr};
};

}  // namespace uart

// —— Climate ——
namespace climate {

enum ClimateMode : uint8_t {
  CLIMATE_MODE_OFF = 0,
  CLIMATE_MODE_DRY = 3,
};

enum ClimateFanMode : uint8_t {
  CLIMATE_FAN_LOW    = 0,
  CLIMATE_FAN_MEDIUM = 1,
  CLIMATE_FAN_HIGH   = 2,
  CLIMATE_FAN_AUTO   = 3,
};

enum ClimateSwingMode : uint8_t {
  CLIMATE_SWING_OFF        = 0,
  CLIMATE_SWING_VERTICAL   = 1,
  CLIMATE_SWING_HORIZONTAL = 2,
  CLIMATE_SWING_BOTH       = 3,
};

struct ClimateSwingModeMask {
  std::vector<ClimateSwingMode> modes;
  void insert(ClimateSwingMode m) { modes.push_back(m); }
  auto begin() { return modes.begin(); }
  auto end() { return modes.end(); }
  auto size() const { return modes.size(); }
};

static constexpr uint32_t CLIMATE_SUPPORTS_CURRENT_TEMPERATURE = 1 << 0;
static constexpr uint32_t CLIMATE_SUPPORTS_CURRENT_HUMIDITY    = 1 << 1;
static constexpr uint32_t CLIMATE_SUPPORTS_TARGET_HUMIDITY     = 1 << 2;
static constexpr uint32_t CLIMATE_SUPPORTS_ACTION              = 1 << 3;

enum ClimateAction : uint8_t {
  CLIMATE_ACTION_OFF    = 0,
  CLIMATE_ACTION_IDLE   = 1,
  CLIMATE_ACTION_DRYING = 2,
};

class Climate;

struct ClimateCall {
  Climate* parent_{nullptr};
  void set_target_humidity(float h) { target_humidity_ = h; }
  void perform();
  std::optional<ClimateMode> mode_;
  std::optional<ClimateFanMode> fan_mode_;
  std::optional<float> target_humidity_;
  std::optional<ClimateSwingMode> swing_mode_;
  std::string preset_;

  std::optional<ClimateMode> get_mode() const { return mode_; }
  std::optional<ClimateFanMode> get_fan_mode() const { return fan_mode_; }
  std::optional<float> get_target_humidity() const { return target_humidity_; }
  std::optional<ClimateSwingMode> get_swing_mode() const { return swing_mode_; }
  std::string get_custom_preset() const { return preset_; }
};

struct ClimateTraits {
  std::vector<ClimateMode> supported_modes_;
  std::vector<ClimateFanMode> fan_modes_;
  ClimateSwingModeMask swing_modes_;
  float visual_min_humidity_{30};
  float visual_max_humidity_{80};
  uint32_t feature_flags_{0};

  void add_feature_flags(uint32_t f) { feature_flags_ |= f; }
  void add_supported_mode(ClimateMode m) { supported_modes_.push_back(m); }
  void add_supported_fan_mode(ClimateFanMode f) { fan_modes_.push_back(f); }
  void set_supported_swing_modes(const ClimateSwingModeMask& m) { swing_modes_ = m; }
  void set_visual_min_humidity(float h) { visual_min_humidity_ = h; }
  void set_visual_max_humidity(float h) { visual_max_humidity_ = h; }
  void set_supported_custom_presets(const std::vector<const char*>&) {}
};

// Using std::string for StringRef (ESPHome uses a custom StringRef but std::string works)
class Climate {
public:
  ClimateMode mode{CLIMATE_MODE_OFF};
  ClimateAction action{CLIMATE_ACTION_OFF};
  std::optional<ClimateFanMode> fan_mode;
  ClimateSwingMode swing_mode{CLIMATE_SWING_OFF};
  float current_temperature{0};
  float current_humidity{0};
  float target_humidity{50};
  std::string custom_preset_;
  const char* custom_preset_ptr_{nullptr};

  ClimateCall make_call() {
    ClimateCall call;
    call.parent_ = this;
    return call;
  }

  // These are called by the component code to publish state to HA
  void publish_state() {
    // no-op in tests — we read the fields directly
  }
  void set_custom_preset_(const char* preset) { custom_preset_ptr_ = preset; }

  void set_supported_custom_presets(const std::vector<const char*>&) {}

  virtual ClimateTraits traits()                = 0;
  virtual void control(const ClimateCall& call) = 0;
};

inline void ClimateCall::perform() { parent_->control(*this); }

}  // namespace climate

using StringRef = std::string;

// —— Binary sensor ——
namespace binary_sensor {
class BinarySensor {
public:
  bool state{false};
  void publish_state(bool s) { state = s; }
};
}  // namespace binary_sensor

// —— Sensor ——
namespace sensor {
class Sensor {
public:
  float state{0};
  void publish_state(float s) { state = s; }
};
}  // namespace sensor

// —— Switch ——
namespace switch_ {
class Switch {
public:
  bool state{false};
  virtual void write_state(bool s) { state = s; }
  void publish_state(bool s) { state = s; }
};
}  // namespace switch_

// —— Button ——
namespace button {
class Button {
public:
  virtual void press_action() = 0;
};
}  // namespace button

// —— Number ——
namespace number {
class Number {
public:
  float state{0};
  virtual void control(float value) { state = value; }
  void publish_state(float s) { state = s; }
};
}  // namespace number

// —— Text Sensor ——
namespace text_sensor {
class TextSensor {
public:
  std::string state;
  void publish_state(const std::string& s) { state = s; }
};
}  // namespace text_sensor

// —— Select ——
namespace select {
class Select {
public:
  std::string state;
  void publish_state(const char* s) { state = s; }
};
}  // namespace select

}  // namespace esphome
