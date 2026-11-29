// Appliance fan profiles, deliberately independent of V1/V2 framing.
#include "midea_dehum.h"

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome {
namespace midea_dehum {

static const char* const TAG = "midea_dehum.fan";
static constexpr uint32_t FAN_STARTUP_LIMIT_MS = 8000;
static constexpr uint32_t FAN_QUERY_INTERVAL_MS = 1500;
static constexpr uint8_t FAN_QUERY_ATTEMPTS = 3;

static bool recognized_fan_profile(uint8_t profile) {
  return profile == 2 || profile == 3 || profile == 7;
}

uint8_t MideaDehumComponent::get_fan_profile() const {
  if (this->fan_speed_count_ == 2) return 3;
  if (this->fan_speed_count_ == 3) return 7;
  return this->detected_fan_profile_;
}

uint8_t MideaDehumComponent::fan_mode_mask_() const {
  const uint8_t profile = this->get_fan_profile();
  if (profile == 2) return 8;  // Auto
  uint8_t mask = 1 | 4;       // Low, High
  if (profile == 0 || profile == 7) mask |= 2;  // Medium
  if (this->fan_speed_count_ == 0 && !this->fan_profile_from_capabilities_ &&
      this->auto_fan_speed_ != 0) mask |= 8;
  return mask;
}

bool MideaDehumComponent::fan_mode_supported_(climate::ClimateFanMode mode) const {
  const uint8_t modes = this->fan_mode_mask_();
  switch (mode) {
    case climate::CLIMATE_FAN_LOW: return (modes & 1) != 0;
    case climate::CLIMATE_FAN_MEDIUM: return (modes & 2) != 0;
    case climate::CLIMATE_FAN_HIGH: return (modes & 4) != 0;
    case climate::CLIMATE_FAN_AUTO: return (modes & 8) != 0;
    default: return false;
  }
}

void MideaDehumComponent::setup_fan_discovery_() {
  this->fan_setup_started_ms_ = millis();
  if (this->fan_preference_key_ != 0) {
    this->fan_preference_ =
        global_preferences->make_preference<FanPreferenceData>(this->fan_preference_key_, true);
    this->fan_preference_ready_ = true;
    FanPreferenceData saved;
    if (this->fan_preference_.load(&saved) && saved.version == 1 &&
        (recognized_fan_profile(saved.profile) ||
         (saved.profile == 0 && (saved.auto_speed == 101 || saved.auto_speed == 102))) &&
        (saved.auto_speed == 0 || saved.auto_speed == 101 || saved.auto_speed == 102) &&
        saved.from_capabilities <= 1) {
      this->saved_fan_preference_ = saved;
      this->detected_fan_profile_ = saved.profile;
      this->auto_fan_speed_ = saved.auto_speed;
      this->fan_profile_from_capabilities_ = saved.from_capabilities != 0;
      ESP_LOGI(TAG, "Restored fan profile %u; will query the appliance again", saved.profile);
    }
  }
  if (this->fan_speed_count_ != 0)
    ESP_LOGI(TAG, "Fan speeds explicitly configured: %u", this->fan_speed_count_);
}

void MideaDehumComponent::dump_config() {
  const uint8_t profile = this->get_fan_profile();
  const char* source = this->fan_speed_count_ != 0 ? "YAML override" :
                       this->capability_fan_profile_ != 0 ? "MCU capabilities" :
                       this->detected_fan_profile_ != 0 ? "cached/observed" : "unresolved";
  ESP_LOGCONFIG(TAG, "Fan profile: %u (%s), supported-mode mask: 0x%02X", profile, source,
                this->fan_mode_mask_());
  if (this->reported_fan_speed_ != 0xFF)
    ESP_LOGCONFIG(TAG, "  Last MCU fan value: %u", this->reported_fan_speed_);
  if (this->auto_fan_speed_ != 0)
    ESP_LOGCONFIG(TAG, "  Confirmed Auto command value: %u", this->auto_fan_speed_);
}

// Native API climate options are listed only when the client connects. This
// bounded setup gate lets UART discovery run before the API listener starts.
// ESPHome services already-initialized components, scheduler and WDT while
// waiting in can_proceed(). Wi-Fi is initialized before this component.
bool MideaDehumComponent::can_proceed() {
  if (this->fan_startup_ready_) return true;
  if (this->fan_speed_count_ != 0 || this->fan_discovery_finished_ ||
      millis() - this->fan_setup_started_ms_ >= FAN_STARTUP_LIMIT_MS) {
    this->fan_startup_ready_ = true;
    if (this->get_fan_profile() == 0)
      ESP_LOGW(TAG, "Fan capabilities unresolved; allowing Low/Medium/High requests without "
                    "assuming a two-speed appliance. MCU readback remains authoritative");
    return true;
  }
  return false;
}

void MideaDehumComponent::update_fan_discovery_() {
  // Do not inject capability traffic into an unfinished handshake. Keep
  // polling/status recovery independent of capability discovery.
  if (this->first_run_ || this->fan_discovery_finished_) return;
  const uint32_t now = millis();
  if (this->fan_query_attempts_ != 0 &&
      now - this->fan_last_query_ms_ < FAN_QUERY_INTERVAL_MS) return;
  if (this->fan_query_attempts_ >= FAN_QUERY_ATTEMPTS) {
    this->fan_discovery_finished_ = true;
    ESP_LOGD(TAG, "Fan capability query window finished (profile %u)", this->get_fan_profile());
    return;
  }
  ++this->fan_query_attempts_;
  this->fan_last_query_ms_ = now;
  ESP_LOGD(TAG, "Querying fan capabilities (%u/%u)", this->fan_query_attempts_, FAN_QUERY_ATTEMPTS);
  this->getDeviceCapabilities(this->fan_query_attempts_ == FAN_QUERY_ATTEMPTS);
#ifdef USE_MIDEA_DEHUM_CAPABILITIES
  if (this->fan_query_attempts_ == 1)
    App.scheduler.set_timeout(this, "get_capabilities_more", 200,
                              [this]() { this->getDeviceCapabilitiesMore(); });
#endif
}

void MideaDehumComponent::log_fan_metadata_change_(uint8_t old_mask) const {
  if (this->fan_startup_ready_ && old_mask != this->fan_mode_mask_())
    ESP_LOGW(TAG, "Fan options changed after startup. Reload this device's ESPHome integration "
                  "in Home Assistant to refresh fan_modes; the profile is saved for future boots");
}

void MideaDehumComponent::apply_fan_profile_(uint8_t profile, bool from_capabilities) {
  if (!recognized_fan_profile(profile)) return;
  if (from_capabilities) {
    // Additional pages/duplicates cannot flap metadata. A fresh reply on the
    // next boot may replace any cached profile, including an observed one.
    if (this->capability_fan_profile_ != 0 && this->capability_fan_profile_ != profile) {
      if (!this->fan_profile_conflict_logged_) {
        ESP_LOGW(TAG, "Conflicting fan capability profiles %u and %u; retaining the first response",
                 this->capability_fan_profile_, profile);
        this->fan_profile_conflict_logged_ = true;
      }
      return;
    }
    this->capability_fan_profile_ = profile;
    this->fan_discovery_finished_ = true;
  }
  const uint8_t old_modes = this->fan_mode_mask_();
  const bool changed = this->detected_fan_profile_ != profile;
  this->detected_fan_profile_ = profile;
  this->fan_profile_from_capabilities_ = from_capabilities;
  if (changed || from_capabilities) {
    const char* modes = profile == 2 ? "Auto" : profile == 3 ? "Low, High" : "Low, Medium, High";
    ESP_LOGI(TAG, "Fan profile %u (%s): %s%s", profile,
             from_capabilities ? "device capabilities" : "confirmed MCU status", modes,
             this->fan_speed_count_ != 0 ? " (YAML override remains active)" : "");
  }
  this->save_fan_profile_();
  this->log_fan_metadata_change_(old_modes);
}

void MideaDehumComponent::save_fan_profile_() {
  if (!this->fan_preference_ready_ ||
      (this->detected_fan_profile_ == 0 && this->auto_fan_speed_ == 0)) return;
  const FanPreferenceData next{1, this->detected_fan_profile_, this->auto_fan_speed_,
                               static_cast<uint8_t>(this->fan_profile_from_capabilities_)};
  if (next.version == this->saved_fan_preference_.version &&
      next.profile == this->saved_fan_preference_.profile &&
      next.auto_speed == this->saved_fan_preference_.auto_speed &&
      next.from_capabilities == this->saved_fan_preference_.from_capabilities) return;
  if (this->fan_preference_.save(&next)) {
    this->saved_fan_preference_ = next;
  } else {
    ESP_LOGW(TAG, "Could not save the discovered fan profile");
  }
}

bool MideaDehumComponent::valid_data_frame_(const uint8_t* data, size_t length) {
  if (length < 13 || length > 256 || data[0] != 0xAA ||
      size_t(data[1]) + 1 != length || data[2] != 0xA1) return false;
  uint8_t sum = 0;
  for (size_t i = 1; i < length; ++i) sum += data[i];
  if (sum != 0) return false;
  // Dallas/Maxim CRC8 over the body, excluding its CRC and frame checksum.
  uint8_t crc = 0;
  for (size_t i = 10; i < length - 2; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
      crc = (crc & 1) != 0 ? (crc >> 1) ^ 0x8C : crc >> 1;
  }
  return crc == data[length - 2];
}

void MideaDehumComponent::observe_fan_status_(const uint8_t* data, size_t length) {
  // Only normal polled responses are positive learning evidence. In
  // particular a 37-byte outgoing C8 water-reset echo is NOT a status poll.
  if (length != 36 || data[9] != 0x03 || data[10] != 0xC8 ||
      !this->valid_data_frame_(data, length)) return;
  const uint8_t speed = data[13] & 0x7F;
  const uint8_t mode = data[12] & 0x0F;
  const bool manual_running = (data[11] & 1) != 0 && (mode == 1 || mode == 2) &&
                              (data[19] & 0x20) == 0 && (data[20] & 0x80) == 0 && data[31] == 0;
  const uint8_t candidate = speed == 101 || speed == 102 ? speed :
                            speed == 60 && manual_running ? 60 : 0;
  if (candidate == 0) {
    this->observed_fan_candidate_ = 0;
    this->observed_fan_confirmations_ = 0;
    return;
  }
  if (candidate != this->observed_fan_candidate_) {
    this->observed_fan_candidate_ = candidate;
    this->observed_fan_confirmations_ = 0;
  }
  if (this->observed_fan_confirmations_ < 3) ++this->observed_fan_confirmations_;
  if (this->observed_fan_confirmations_ != 3) return;
  if (candidate == 60) {
    // A cache belongs to this ESP configuration, not a verified appliance
    // identity. Fresh positive evidence may expand it, but cannot override
    // an explicit configuration or a capability reply from this boot.
    if (this->fan_speed_count_ == 0 && this->capability_fan_profile_ == 0 &&
        (this->detected_fan_profile_ != 7 || this->fan_profile_from_capabilities_))
      this->apply_fan_profile_(7, false);
  } else {
    const uint8_t old_modes = this->fan_mode_mask_();
    const bool changed = this->auto_fan_speed_ != candidate;
    this->auto_fan_speed_ = candidate;
    if (this->capability_fan_profile_ == 0)
      this->fan_profile_from_capabilities_ = false;
    if (changed) ESP_LOGI(TAG, "Confirmed Auto fan code %u from MCU status", candidate);
    this->save_fan_profile_();
    this->log_fan_metadata_change_(old_modes);
  }
}

}  // namespace midea_dehum
}  // namespace esphome
