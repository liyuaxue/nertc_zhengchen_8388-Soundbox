#include "music_rgb_lighting_prefs.h"

#include "application.h"

#include <esp_log.h>
#include <esp_random.h>
#include <mutex>
#include <nvs.h>

namespace MusicRgbLightingPrefs {
namespace {

static const char* TAG = "MusicRgbPrefs";

constexpr const char* kNvsNs = "light";
constexpr const char* kRandomKey = "m_rgb_rand";
constexpr const char* kLockModeKey = "m_rgb_lock";

std::mutex g_mu;
bool g_loaded = false;
bool g_random_per_track = true;
rgb_lighting_mode_t g_locked_mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;

static const rgb_lighting_mode_t kMusicModes[] = {
    RGB_LIGHTING_MODE_COMET_COLUMNS,
    RGB_LIGHTING_MODE_PUSH_STRIPES_UP,
    RGB_LIGHTING_MODE_RAINBOW_FLOW,
    RGB_LIGHTING_MODE_THEATER_CHASE,
    RGB_LIGHTING_MODE_BREATHE,
    RGB_LIGHTING_MODE_SPARKLE,
    RGB_LIGHTING_MODE_BOUNCE,
    RGB_LIGHTING_MODE_FIRE,
    RGB_LIGHTING_MODE_COMET_RAINBOW,
    RGB_LIGHTING_MODE_LARSON,
    RGB_LIGHTING_MODE_CONFETTI,
    RGB_LIGHTING_MODE_BEAT_PULSE,
};

static bool IsKnownMusicMode(rgb_lighting_mode_t m) {
    for (rgb_lighting_mode_t k : kMusicModes) {
        if (k == m) {
            return true;
        }
    }
    return false;
}

static rgb_lighting_mode_t SanitizeLockedMode(rgb_lighting_mode_t m) {
    if (m >= RGB_LIGHTING_MODE_COUNT || !IsKnownMusicMode(m)) {
        return RGB_LIGHTING_MODE_RAINBOW_FLOW;
    }
    return m;
}

static void LoadUnlocked() {
    nvs_handle_t h{};
    esp_err_t err = nvs_open(kNvsNs, NVS_READONLY, &h);
    if (err != ESP_OK) {
        g_random_per_track = true;
        g_locked_mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_open(%s) ro: %s", kNvsNs, esp_err_to_name(err));
        }
        return;
    }

    uint8_t u8v = 0;
    err = nvs_get_u8(h, kRandomKey, &u8v);
    if (err == ESP_OK) {
        g_random_per_track = (u8v != 0);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        g_random_per_track = true;
    } else if (err == ESP_ERR_NVS_TYPE_MISMATCH) {
        int32_t i32 = 0;
        if (nvs_get_i32(h, kRandomKey, &i32) == ESP_OK) {
            g_random_per_track = (i32 != 0);
        } else {
            g_random_per_track = true;
        }
    } else {
        ESP_LOGW(TAG, "nvs_get_u8(%s): %s", kRandomKey, esp_err_to_name(err));
        g_random_per_track = true;
    }

    int32_t stored = static_cast<int32_t>(RGB_LIGHTING_MODE_RAINBOW_FLOW);
    err = nvs_get_i32(h, kLockModeKey, &stored);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_get_i32(%s): %s", kLockModeKey, esp_err_to_name(err));
        }
        g_locked_mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;
    } else if (stored < 0 || stored >= static_cast<int32_t>(RGB_LIGHTING_MODE_COUNT)) {
        g_locked_mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;
    } else {
        g_locked_mode = SanitizeLockedMode(static_cast<rgb_lighting_mode_t>(stored));
    }

    nvs_close(h);
}

static esp_err_t PersistSnapshotToNvs(bool random, rgb_lighting_mode_t locked) {
    nvs_handle_t h{};
    esp_err_t err = nvs_open(kNvsNs, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, kRandomKey, random ? 1 : 0);
    if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }
    err = nvs_set_i32(h, kLockModeKey, static_cast<int32_t>(locked));
    if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void PostPersistFromPrefsState() {
    Application::GetInstance().Schedule([]() {
        bool rnd = true;
        rgb_lighting_mode_t mode = RGB_LIGHTING_MODE_RAINBOW_FLOW;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            rnd = g_random_per_track;
            mode = g_locked_mode;
        }
        esp_err_t e = PersistSnapshotToNvs(rnd, mode);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "NVS persist failed: %s", esp_err_to_name(e));
        }
    });
}

}  // namespace

void EnsureLoaded() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_loaded) {
        return;
    }
    LoadUnlocked();
    g_loaded = true;
}

bool IsRandomPerTrackEnabled() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_loaded) {
        LoadUnlocked();
        g_loaded = true;
    }
    return g_random_per_track;
}

void SetRandomPerTrackEnabled(bool on) {
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_loaded) {
            LoadUnlocked();
            g_loaded = true;
        }
        g_random_per_track = on;
    }
    PostPersistFromPrefsState();
}

rgb_lighting_mode_t GetLockedMode() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_loaded) {
        LoadUnlocked();
        g_loaded = true;
    }
    return g_locked_mode;
}

void SetLockedMode(rgb_lighting_mode_t mode) {
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_loaded) {
            LoadUnlocked();
            g_loaded = true;
        }
        g_locked_mode = SanitizeLockedMode(mode);
        g_random_per_track = false;
    }
    PostPersistFromPrefsState();
}

rgb_lighting_mode_t PickMusicPlaybackMode() {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_loaded) {
        LoadUnlocked();
        g_loaded = true;
    }
    if (g_random_per_track) {
        const size_t count = sizeof(kMusicModes) / sizeof(kMusicModes[0]);
        const size_t idx = static_cast<size_t>(esp_random()) % count;
        return kMusicModes[idx];
    }
    return g_locked_mode;
}

}  // namespace MusicRgbLightingPrefs
