// settings_nvs.cpp - see settings_nvs.h.
//
// Every value is stored as an NVS blob under the setting's own key (at most 15 characters, which
// the registry enforces). A blob has no 4000-byte limit like an NVS string, so long Text values
// (the label prompt template) need no special case. NVS commits each write atomically.
#include "settings_nvs.h"

#include <nvs.h>
#include <nvs_flash.h>

#include "app.h"

namespace settings {

namespace {

constexpr const char *NAMESPACE = "ard";

class NvsStore : public Store {
public:
  explicit NvsStore(nvs_handle_t h) : h_(h) {}
  bool load(const std::string &key, std::string &value) override {
    size_t n = 0;
    if (nvs_get_blob(h_, key.c_str(), nullptr, &n) != ESP_OK) return false;
    value.assign(n, '\0');
    if (n && nvs_get_blob(h_, key.c_str(), &value[0], &n) != ESP_OK) return false;
    value.resize(n);
    return true;
  }
  bool save(const std::string &key, const std::string &value) override {
    return nvs_set_blob(h_, key.c_str(), value.data(), value.size()) == ESP_OK && nvs_commit(h_) == ESP_OK;
  }
  bool erase(const std::string &key) override {
    const esp_err_t e = nvs_erase_key(h_, key.c_str());
    if (e == ESP_ERR_NVS_NOT_FOUND) return true;
    return e == ESP_OK && nvs_commit(h_) == ESP_OK;
  }

private:
  nvs_handle_t h_;
};

NvsStore *store;

}  // namespace

Registry &registry() {
  static Registry r;
  return r;
}

bool begin() {
  if (store) return true;
  esp_err_t e = nvs_flash_init();
  if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    CONSOLE.printf("  ! settings: NVS unusable (%s): erased, settings back to defaults\n", esp_err_to_name(e));
    nvs_flash_erase();
    e = nvs_flash_init();
  }
  nvs_handle_t h;
  if (e != ESP_OK || (e = nvs_open(NAMESPACE, NVS_READWRITE, &h)) != ESP_OK) {
    CONSOLE.printf("  ! settings: NVS failed (%s): settings won't be saved\n", esp_err_to_name(e));
    return false;
  }
  store = new NvsStore(h);
  registry().setStore(store);
  return true;
}

}  // namespace settings
