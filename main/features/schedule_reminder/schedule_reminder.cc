#include "schedule_reminder.h"
#include <esp_log.h>
#include <cJSON.h>
#include "settings.h"
#include <ctime>
#include <algorithm>

#define TAG "ScheduleReminder"

ScheduleReminder& ScheduleReminder::GetInstance() {
    static ScheduleReminder instance;
    return instance;
}

ScheduleReminder::ScheduleReminder()
    : check_timer_(nullptr), initialized_(false) {}

ScheduleReminder::~ScheduleReminder() {
    if (check_timer_) {
        esp_timer_stop(check_timer_);
        esp_timer_delete(check_timer_);
        check_timer_ = nullptr;
    }
}

bool ScheduleReminder::Initialize() {
    if (initialized_) {
        ESP_LOGW(TAG, "Schedule reminder already initialized");
        return true;
    }

    std::lock_guard<std::mutex> lock(schedules_mutex_);

    LoadSchedules();

    if (!SetupTimer()) {
        ESP_LOGE(TAG, "Failed to setup schedule timer");
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "Schedule reminder initialized successfully");
    return true;
}

void ScheduleReminder::Shutdown() {
    std::lock_guard<std::mutex> lock(schedules_mutex_);

    if (check_timer_) {
        esp_timer_stop(check_timer_);
        esp_timer_delete(check_timer_);
        check_timer_ = nullptr;
    }

    initialized_ = false;
    ESP_LOGI(TAG, "Schedule reminder shutdown");
}

bool ScheduleReminder::SetupTimer() {
    esp_timer_create_args_t timer_args = {
        .callback = TimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "schedule_check_timer",
        .skip_unhandled_events = true,
    };

    esp_err_t err = esp_timer_create(&timer_args, &check_timer_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create schedule timer: %s", esp_err_to_name(err));
        return false;
    }

    err = esp_timer_start_periodic(check_timer_, CONFIG_SCHEDULE_CHECK_INTERVAL * 1000000);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start schedule timer: %s", esp_err_to_name(err));
        esp_timer_delete(check_timer_);
        check_timer_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "Schedule timer started with interval: %d seconds", CONFIG_SCHEDULE_CHECK_INTERVAL);
    return true;
}

void ScheduleReminder::TimerCallback(void* arg) {
    ScheduleReminder* instance = static_cast<ScheduleReminder*>(arg);
    instance->CheckDueSchedules();
}

void ScheduleReminder::CheckDueSchedules() {
    if (!initialized_) {
        return;
    }

    time_t now = time(nullptr);

    if (now < 1609459200) {
        ESP_LOGW(TAG, "System time not set (now=%ld), skipping schedule check", (long)now);
        return;
    }

    std::vector<ScheduleItem> due_items;

    {
        std::lock_guard<std::mutex> lock(schedules_mutex_);
        bool schedules_updated = false;

        for (auto it = schedules_.begin(); it != schedules_.end();) {
            auto& item = *it;
            if (!item.enabled) {
                ++it;
                continue;
            }

            if (item.trigger_time <= now) {
                long diff = (long)now - (long)item.trigger_time;
                long thirty_days = 30L * 24L * 3600L;

                if (diff > thirty_days) {
                    ESP_LOGW(TAG, "Skipping schedule '%s': system time likely incorrect", item.title.c_str());
                    ++it;
                    continue;
                }

                ESP_LOGI(TAG, "Schedule triggered: %s", item.title.c_str());

                due_items.push_back(item);

                if (item.recurring && item.repeat_interval > 0) {
                    item.trigger_time += item.repeat_interval;
                    schedules_updated = true;
                    ++it;
                } else {
                    it = schedules_.erase(it);
                    schedules_updated = true;
                }
            } else {
                ++it;
            }
        }

        if (schedules_updated) {
            SaveSchedules();
        }
    }

    for (const auto& item : due_items) {
        if (reminder_callback_) {
            reminder_callback_(item);
        }
    }
}

ScheduleError ScheduleReminder::AddSchedule(const ScheduleItem& item) {
    if (!initialized_) {
        ESP_LOGE(TAG, "Schedule reminder not initialized");
        return ScheduleError::kNotInitialized;
    }

    if (item.id.empty()) {
        ESP_LOGE(TAG, "Cannot add schedule: empty ID");
        return ScheduleError::kInvalidTime;
    }

    time_t now = time(nullptr);

    if (now >= 1609459200) {
        time_t trigger = item.trigger_time;
        time_t now_val = now;

        if (trigger < 1577836800 || trigger > 2524608000) {
            ESP_LOGE(TAG, "Invalid trigger time: %ld (out of range)", (long)trigger);
            return ScheduleError::kInvalidTime;
        }

        if (trigger < now_val) {
            long diff = (long)now_val - (long)trigger;
            long thirty_days = 30L * 24L * 3600L;

            if (diff <= thirty_days) {
                ESP_LOGE(TAG, "Cannot add schedule: trigger time must be in the future");
                return ScheduleError::kInvalidTime;
            }
        }
    }

    std::lock_guard<std::mutex> lock(schedules_mutex_);

    if (schedules_.size() >= CONFIG_MAX_SCHEDULE_ITEMS) {
        ESP_LOGE(TAG, "Cannot add schedule: maximum items reached (%d)", CONFIG_MAX_SCHEDULE_ITEMS);
        return ScheduleError::kMaxItemsReached;
    }

    for (const auto& existing : schedules_) {
        if (existing.id == item.id) {
            ESP_LOGE(TAG, "Schedule with ID %s already exists", item.id.c_str());
            return ScheduleError::kDuplicateId;
        }
    }

    schedules_.push_back(item);

    if (!SaveSchedules()) {
        ESP_LOGE(TAG, "Failed to save schedules after adding");
        schedules_.pop_back();
        return ScheduleError::kStorageError;
    }

    ESP_LOGI(TAG, "Schedule added: %s (ID: %s)", item.title.c_str(), item.id.c_str());
    return ScheduleError::kSuccess;
}

ScheduleError ScheduleReminder::RemoveSchedule(const std::string& id) {
    if (!initialized_) {
        ESP_LOGE(TAG, "Schedule reminder not initialized");
        return ScheduleError::kNotInitialized;
    }

    std::lock_guard<std::mutex> lock(schedules_mutex_);

    auto it = std::find_if(schedules_.begin(), schedules_.end(),
                           [&id](const ScheduleItem& s) { return s.id == id; });

    if (it != schedules_.end()) {
        schedules_.erase(it);

        if (!SaveSchedules()) {
            ESP_LOGE(TAG, "Failed to save schedules after removal");
            return ScheduleError::kStorageError;
        }

        ESP_LOGI(TAG, "Schedule removed: %s", id.c_str());
        return ScheduleError::kSuccess;
    }

    ESP_LOGD(TAG, "Schedule not found for removal: %s", id.c_str());
    return ScheduleError::kNotFound;
}

ScheduleError ScheduleReminder::ClearAllSchedules() {
    if (!initialized_) {
        ESP_LOGE(TAG, "Schedule reminder not initialized");
        return ScheduleError::kNotInitialized;
    }

    std::lock_guard<std::mutex> lock(schedules_mutex_);

    size_t count = schedules_.size();
    schedules_.clear();

    if (!SaveSchedules()) {
        ESP_LOGE(TAG, "Failed to save schedules after clearing all");
        return ScheduleError::kStorageError;
    }

    ESP_LOGI(TAG, "All schedules cleared: %u schedules removed", (unsigned)count);
    return ScheduleError::kSuccess;
}

ScheduleError ScheduleReminder::UpdateSchedule(const std::string& id, const ScheduleItem& new_item) {
    if (!initialized_) {
        ESP_LOGE(TAG, "Schedule reminder not initialized");
        return ScheduleError::kNotInitialized;
    }

    std::lock_guard<std::mutex> lock(schedules_mutex_);

    for (auto& item : schedules_) {
        if (item.id == id) {
            item = new_item;

            if (!SaveSchedules()) {
                ESP_LOGE(TAG, "Failed to save schedules after update");
                return ScheduleError::kStorageError;
            }

            ESP_LOGI(TAG, "Schedule updated: %s", id.c_str());
            return ScheduleError::kSuccess;
        }
    }

    ESP_LOGW(TAG, "Schedule not found for update: %s", id.c_str());
    return ScheduleError::kNotFound;
}

std::vector<ScheduleItem> ScheduleReminder::GetSchedules() const {
    std::lock_guard<std::mutex> lock(schedules_mutex_);
    return schedules_;
}

ScheduleItem* ScheduleReminder::GetSchedule(const std::string& id) {
    std::lock_guard<std::mutex> lock(schedules_mutex_);

    for (auto& item : schedules_) {
        if (item.id == id) {
            return &item;
        }
    }
    return nullptr;
}

ScheduleItem* ScheduleReminder::GetNextSchedule() {
    std::lock_guard<std::mutex> lock(schedules_mutex_);

    time_t now = time(nullptr);
    ScheduleItem* next = nullptr;
    time_t next_time = 0;

    bool system_time_unreliable = (now < 1609459200);

    for (auto& item : schedules_) {
        if (!item.enabled) {
            continue;
        }

        if (!system_time_unreliable && item.trigger_time <= now) {
            long diff = (long)now - (long)item.trigger_time;
            long thirty_days = 30L * 24L * 3600L;
            if (diff <= thirty_days) {
                continue;
            }
        }

        if (next == nullptr || item.trigger_time < next_time) {
            next = &item;
            next_time = item.trigger_time;
        }
    }

    return next;
}

void ScheduleReminder::LoadSchedules() {
    Settings settings("schedule", true);
    std::string schedules_json = settings.GetString("schedules");

    if (schedules_json.empty()) {
        ESP_LOGI(TAG, "No saved schedules found");
        return;
    }

    cJSON* root = cJSON_Parse(schedules_json.c_str());
    if (!root) {
        ESP_LOGE(TAG, "Failed to parse schedules JSON, clearing corrupted data");
        settings.EraseKey("schedules");
        return;
    }

    cJSON* version = cJSON_GetObjectItem(root, "version");
    if (!version || version->valueint != 1) {
        ESP_LOGW(TAG, "Unsupported schedule data version, skipping load");
        cJSON_Delete(root);
        return;
    }

    cJSON* schedules_array = cJSON_GetObjectItem(root, "schedules");
    if (cJSON_IsArray(schedules_array)) {
        cJSON* schedule_item = nullptr;
        cJSON_ArrayForEach(schedule_item, schedules_array) {
            ScheduleItem item;

            cJSON* id = cJSON_GetObjectItem(schedule_item, "id");
            cJSON* title = cJSON_GetObjectItem(schedule_item, "title");
            cJSON* description = cJSON_GetObjectItem(schedule_item, "description");
            cJSON* trigger_time = cJSON_GetObjectItem(schedule_item, "trigger_time");
            cJSON* enabled = cJSON_GetObjectItem(schedule_item, "enabled");
            cJSON* recurring = cJSON_GetObjectItem(schedule_item, "recurring");
            cJSON* repeat_interval = cJSON_GetObjectItem(schedule_item, "repeat_interval");
            cJSON* created_at = cJSON_GetObjectItem(schedule_item, "created_at");

            if (id && cJSON_IsString(id)) {
                item.id = id->valuestring;
            }
            if (title && cJSON_IsString(title)) {
                item.title = title->valuestring;
            }
            if (description && cJSON_IsString(description)) {
                item.description = description->valuestring;
            }
            if (trigger_time && cJSON_IsNumber(trigger_time)) {
                item.trigger_time = static_cast<time_t>(cJSON_GetNumberValue(trigger_time));
            }
            if (enabled && cJSON_IsBool(enabled)) {
                item.enabled = cJSON_IsTrue(enabled);
            }
            if (recurring && cJSON_IsBool(recurring)) {
                item.recurring = cJSON_IsTrue(recurring);
            }
            if (repeat_interval && cJSON_IsNumber(repeat_interval)) {
                item.repeat_interval = repeat_interval->valueint;
            }
            if (created_at && cJSON_IsString(created_at)) {
                item.created_at = created_at->valuestring;
            }

            schedules_.push_back(item);
        }
    }

    cJSON_Delete(root);
    ESP_LOGI(TAG, "Loaded %u schedules", (unsigned)schedules_.size());
}

bool ScheduleReminder::SaveSchedules() {
    cJSON* root = cJSON_CreateObject();
    if (!root) {
        ESP_LOGE(TAG, "Failed to create JSON root object");
        return false;
    }

    cJSON* schedules_array = cJSON_CreateArray();
    if (!schedules_array) {
        ESP_LOGE(TAG, "Failed to create schedules array");
        cJSON_Delete(root);
        return false;
    }

    for (const auto& item : schedules_) {
        cJSON* schedule_obj = cJSON_CreateObject();
        if (!schedule_obj) {
            ESP_LOGE(TAG, "Failed to create schedule object");
            cJSON_Delete(root);
            return false;
        }

        cJSON_AddStringToObject(schedule_obj, "id", item.id.c_str());
        cJSON_AddStringToObject(schedule_obj, "title", item.title.c_str());
        cJSON_AddStringToObject(schedule_obj, "description", item.description.c_str());
        cJSON_AddNumberToObject(schedule_obj, "trigger_time", static_cast<double>(item.trigger_time));
        cJSON_AddBoolToObject(schedule_obj, "enabled", item.enabled);
        cJSON_AddBoolToObject(schedule_obj, "recurring", item.recurring);
        cJSON_AddNumberToObject(schedule_obj, "repeat_interval", item.repeat_interval);
        cJSON_AddStringToObject(schedule_obj, "created_at", item.created_at.c_str());

        cJSON_AddItemToArray(schedules_array, schedule_obj);
    }

    cJSON_AddItemToObject(root, "schedules", schedules_array);
    cJSON_AddNumberToObject(root, "version", 1);

    char* json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        ESP_LOGE(TAG, "Failed to serialize JSON");
        cJSON_Delete(root);
        return false;
    }

    Settings settings("schedule", true);
    settings.SetString("schedules", json_str);

    free(json_str);
    cJSON_Delete(root);

    ESP_LOGI(TAG, "Schedules saved successfully (%u items)", (unsigned)schedules_.size());
    return true;
}

void ScheduleReminder::SetReminderCallback(std::function<void(const ScheduleItem&)> callback) {
    reminder_callback_ = callback;
}
