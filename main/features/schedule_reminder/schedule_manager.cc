#include "schedule_manager.h"
#include <esp_log.h>
#include <esp_timer.h>
#include <ctime>
#include <cstdio>
#include <atomic>
#include <string>
#include <cJSON.h>

#define TAG "ScheduleManager"

namespace {

std::atomic<uint32_t> g_schedule_add_seq{0};

std::string MakeUniqueScheduleId() {
    const time_t t = time(nullptr);
    const uint32_t n = g_schedule_add_seq.fetch_add(1, std::memory_order_relaxed);
    char buf[40];
    snprintf(buf, sizeof(buf), "%lld_%u", static_cast<long long>(t), static_cast<unsigned int>(n));
    return std::string(buf);
}

/** 云端常对同一句「N 分钟后提醒」连续两次 tools/call（先占位标题再改标题）；合并为一条 */
constexpr int64_t kRelativeAddCoalesceWindowUs = 30 * 1000 * 1000;
int64_t g_last_relative_add_us = 0;
int g_last_relative_delay_minutes = -1;
std::string g_last_relative_coalesce_id;

}  // namespace

void ScheduleManager::RegisterMcpTools() {
    auto& mcp_server = McpServer::GetInstance();

    mcp_server.AddTool("self.schedule.add",
        "Add a new schedule reminder. "
        "Method 1 (simple): delay_minutes for relative time (e.g. 10 minutes -> delay_minutes=10). "
        "Method 2 (precise): target_hour (0-23), target_minute (0-59), target_day_offset (0=today, 1=tomorrow, 2=day after). "
        "If using Method 2, omit delay_minutes. "
        "Daily repeating alarm: set recurring=true; repeat_interval is seconds (86400 = every day at the same clock time). "
        "If recurring=true and repeat_interval omitted or 0, it defaults to 86400 (daily). "
        "For delay_minutes: if the model calls add again within ~8s with the same delay_minutes (refining title), "
        "the device replaces the previous relative reminder so only one alarm remains.",
        GetAddScheduleProperties(),
        AddScheduleTool);

    mcp_server.AddTool("self.schedule.list",
        "List all schedule reminders",
        PropertyList(),
        ListSchedulesTool);

    mcp_server.AddTool("self.schedule.remove",
        "Remove a schedule reminder by id",
        GetRemoveScheduleProperties(),
        RemoveScheduleTool);

    mcp_server.AddTool("self.schedule.clear_all",
        "Clear all schedule reminders",
        PropertyList(),
        ClearAllSchedulesTool);

    mcp_server.AddTool("self.schedule.update",
        "Update an existing schedule reminder",
        GetUpdateScheduleProperties(),
        UpdateScheduleTool);

    mcp_server.AddTool("self.schedule.start_countdown",
        "Countdown on clock UI (TWAY feature). Not implemented on this firmware; returns a message.",
        GetStartCountdownProperties(),
        StartCountdownTool);

    ESP_LOGI(TAG, "Schedule MCP tools registered");
}

PropertyList ScheduleManager::GetAddScheduleProperties() {
    PropertyList props;
    props.AddProperty(Property("title", kPropertyTypeString));
    props.AddProperty(Property("description", kPropertyTypeString, std::string("")));
    props.AddProperty(Property("delay_minutes", kPropertyTypeInteger, -1));
    props.AddProperty(Property("target_hour", kPropertyTypeInteger, -1));
    props.AddProperty(Property("target_minute", kPropertyTypeInteger, -1));
    props.AddProperty(Property("target_day_offset", kPropertyTypeInteger, 0));
    props.AddProperty(Property("recurring", kPropertyTypeBoolean, false));
    props.AddProperty(Property("repeat_interval", kPropertyTypeInteger, 0));
    return props;
}

PropertyList ScheduleManager::GetRemoveScheduleProperties() {
    PropertyList props;
    props.AddProperty(Property("id", kPropertyTypeString));
    return props;
}

PropertyList ScheduleManager::GetUpdateScheduleProperties() {
    PropertyList props;
    props.AddProperty(Property("id", kPropertyTypeString));
    props.AddProperty(Property("title", kPropertyTypeString, std::string("")));
    props.AddProperty(Property("description", kPropertyTypeString, std::string("")));
    props.AddProperty(Property("delay_minutes", kPropertyTypeInteger, 0));
    props.AddProperty(Property("enabled", kPropertyTypeBoolean, false));
    props.AddProperty(Property("recurring", kPropertyTypeBoolean, false));
    props.AddProperty(Property("repeat_interval", kPropertyTypeInteger, 0));
    return props;
}

PropertyList ScheduleManager::GetStartCountdownProperties() {
    PropertyList props;
    props.AddProperty(Property("seconds", kPropertyTypeInteger, -1));
    props.AddProperty(Property("minutes", kPropertyTypeInteger, -1));
    return props;
}

ReturnValue ScheduleManager::AddScheduleTool(const PropertyList& properties) {
    ScheduleItem item;
    item.id = MakeUniqueScheduleId();
    item.title = properties["title"].value<std::string>();

    try {
        item.description = properties["description"].value<std::string>();
    } catch (...) {
        item.description = "";
    }

    time_t now = time(nullptr);
    struct tm now_tm;
    localtime_r(&now, &now_tm);

    int target_hour = -1;
    int target_minute = -1;
    int target_day_offset = 0;
    bool used_delay_minutes_path = false;
    int delay_minutes = -1;

    try {
        target_hour = properties["target_hour"].value<int>();
        target_minute = properties["target_minute"].value<int>();
        target_day_offset = properties["target_day_offset"].value<int>();
    } catch (...) {
    }

    if (target_hour >= 0 && target_hour < 24 && target_minute >= 0 && target_minute < 60) {
        struct tm target_tm = now_tm;
        target_tm.tm_hour = target_hour;
        target_tm.tm_min = target_minute;
        target_tm.tm_sec = 0;
        target_tm.tm_mday += target_day_offset;

        time_t target_time = mktime(&target_tm);

        if (target_time <= now && target_day_offset == 0) {
            target_tm.tm_mday += 1;
            target_time = mktime(&target_tm);
        }

        item.trigger_time = target_time;

        struct tm trigger_tm;
        char trigger_str[64];
        localtime_r(&item.trigger_time, &trigger_tm);
        strftime(trigger_str, sizeof(trigger_str), "%Y-%m-%d %H:%M:%S", &trigger_tm);

        ESP_LOGI(TAG, "Adding schedule: %s (trigger: %s)", item.title.c_str(), trigger_str);
    } else {
        try {
            delay_minutes = properties["delay_minutes"].value<int>();
        } catch (...) {
            ESP_LOGE(TAG, "Missing delay_minutes or target time parameters");
            return std::string(
                "Failed to add schedule: must provide either delay_minutes or target_hour/target_minute/target_day_offset");
        }

        if (delay_minutes <= 0) {
            ESP_LOGE(TAG, "Invalid delay_minutes: %d (must be positive)", delay_minutes);
            return std::string("Failed to add schedule: delay_minutes must be positive");
        }

        used_delay_minutes_path = true;
        const int64_t now_us = esp_timer_get_time();
        if (g_last_relative_add_us != 0 && (now_us - g_last_relative_add_us) < kRelativeAddCoalesceWindowUs &&
            g_last_relative_delay_minutes == delay_minutes && !g_last_relative_coalesce_id.empty()) {
            const ScheduleError rm = ScheduleReminder::GetInstance().RemoveSchedule(g_last_relative_coalesce_id);
            if (rm == ScheduleError::kSuccess || rm == ScheduleError::kNotFound) {
                ESP_LOGI(TAG, "Coalesced rapid relative adds: removed previous id %s", g_last_relative_coalesce_id.c_str());
            } else {
                ESP_LOGW(TAG, "Coalesce remove failed for %s: %d", g_last_relative_coalesce_id.c_str(), static_cast<int>(rm));
            }
        }

        item.trigger_time = now + (static_cast<time_t>(delay_minutes) * 60);

        struct tm trigger_tm;
        char trigger_str[64];
        localtime_r(&item.trigger_time, &trigger_tm);
        strftime(trigger_str, sizeof(trigger_str), "%Y-%m-%d %H:%M:%S", &trigger_tm);

        ESP_LOGI(TAG, "Adding schedule: %s (trigger: %s)", item.title.c_str(), trigger_str);
    }

    try {
        item.recurring = properties["recurring"].value<bool>();
    } catch (...) {
        item.recurring = false;
    }

    try {
        item.repeat_interval = properties["repeat_interval"].value<int>();
    } catch (...) {
        item.repeat_interval = 0;
    }

    if (item.recurring && item.repeat_interval <= 0) {
        item.repeat_interval = 86400;
    }

    item.created_at = std::to_string(time(nullptr));

    ScheduleError result = ScheduleReminder::GetInstance().AddSchedule(item);

    switch (result) {
        case ScheduleError::kSuccess:
            if (used_delay_minutes_path) {
                g_last_relative_add_us = esp_timer_get_time();
                g_last_relative_delay_minutes = delay_minutes;
                g_last_relative_coalesce_id = item.id;
            } else {
                g_last_relative_add_us = 0;
                g_last_relative_delay_minutes = -1;
                g_last_relative_coalesce_id.clear();
            }
            ESP_LOGI(TAG, "Schedule added via MCP: %s", item.title.c_str());
            return std::string("Schedule added successfully: " + item.title);
        case ScheduleError::kMaxItemsReached:
            return std::string("Failed to add schedule: maximum items reached");
        case ScheduleError::kDuplicateId:
            return std::string("Failed to add schedule: duplicate ID");
        case ScheduleError::kInvalidTime:
            return std::string("Failed to add schedule: invalid trigger time");
        case ScheduleError::kStorageError:
            return std::string("Failed to add schedule: storage error");
        case ScheduleError::kNotInitialized:
            return std::string("Failed to add schedule: not initialized");
        default:
            return std::string("Failed to add schedule: unknown error");
    }
}

ReturnValue ScheduleManager::ListSchedulesTool(const PropertyList& properties) {
    (void)properties;
    auto schedules = ScheduleReminder::GetInstance().GetSchedules();

    ESP_LOGI(TAG, "Listed %u schedules via MCP", (unsigned)schedules.size());

    cJSON* root = cJSON_CreateArray();
    for (const auto& schedule : schedules) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", schedule.id.c_str());
        cJSON_AddStringToObject(item, "title", schedule.title.c_str());
        cJSON_AddStringToObject(item, "description", schedule.description.c_str());
        cJSON_AddNumberToObject(item, "trigger_time", static_cast<double>(schedule.trigger_time));
        cJSON_AddBoolToObject(item, "enabled", schedule.enabled);
        cJSON_AddBoolToObject(item, "recurring", schedule.recurring);
        cJSON_AddNumberToObject(item, "repeat_interval", schedule.repeat_interval);
        cJSON_AddStringToObject(item, "created_at", schedule.created_at.c_str());
        cJSON_AddItemToArray(root, item);
    }

    return root;
}

ReturnValue ScheduleManager::RemoveScheduleTool(const PropertyList& properties) {
    std::string id = properties["id"].value<std::string>();
    ScheduleError result = ScheduleReminder::GetInstance().RemoveSchedule(id);

    switch (result) {
        case ScheduleError::kSuccess:
            return std::string("Schedule removed successfully: " + id);
        case ScheduleError::kNotFound:
            return std::string("Failed to remove schedule: not found - " + id);
        case ScheduleError::kStorageError:
            return std::string("Failed to remove schedule: storage error - " + id);
        case ScheduleError::kNotInitialized:
            return std::string("Failed to remove schedule: not initialized - " + id);
        default:
            return std::string("Failed to remove schedule: unknown error - " + id);
    }
}

ReturnValue ScheduleManager::ClearAllSchedulesTool(const PropertyList& properties) {
    (void)properties;
    ScheduleError result = ScheduleReminder::GetInstance().ClearAllSchedules();

    switch (result) {
        case ScheduleError::kSuccess:
            return std::string("All schedules cleared successfully");
        case ScheduleError::kStorageError:
            return std::string("Failed to clear all schedules: storage error");
        case ScheduleError::kNotInitialized:
            return std::string("Failed to clear all schedules: not initialized");
        default:
            return std::string("Failed to clear all schedules: unknown error");
    }
}

ReturnValue ScheduleManager::UpdateScheduleTool(const PropertyList& properties) {
    std::string id = properties["id"].value<std::string>();

    ScheduleItem* existing_item = ScheduleReminder::GetInstance().GetSchedule(id);
    if (!existing_item) {
        ESP_LOGE(TAG, "Schedule not found for update: %s", id.c_str());
        return false;
    }

    ScheduleItem updated_item = *existing_item;

    try {
        std::string title = properties["title"].value<std::string>();
        if (!title.empty()) {
            updated_item.title = title;
        }
    } catch (...) {
    }

    try {
        std::string description = properties["description"].value<std::string>();
        if (!description.empty()) {
            updated_item.description = description;
        }
    } catch (...) {
    }

    try {
        int delay_minutes = properties["delay_minutes"].value<int>();
        if (delay_minutes > 0) {
            time_t now = time(nullptr);
            updated_item.trigger_time = now + (static_cast<time_t>(delay_minutes) * 60);
        }
    } catch (...) {
    }

    try {
        updated_item.enabled = properties["enabled"].value<bool>();
    } catch (...) {
    }

    try {
        updated_item.recurring = properties["recurring"].value<bool>();
    } catch (...) {
    }

    try {
        updated_item.repeat_interval = properties["repeat_interval"].value<int>();
    } catch (...) {
    }

    ScheduleError result = ScheduleReminder::GetInstance().UpdateSchedule(id, updated_item);

    switch (result) {
        case ScheduleError::kSuccess:
            return std::string("Schedule updated successfully: " + id);
        case ScheduleError::kNotFound:
            return std::string("Failed to update schedule: not found - " + id);
        case ScheduleError::kStorageError:
            return std::string("Failed to update schedule: storage error - " + id);
        case ScheduleError::kNotInitialized:
            return std::string("Failed to update schedule: not initialized - " + id);
        default:
            return std::string("Failed to update schedule: unknown error - " + id);
    }
}

ReturnValue ScheduleManager::StartCountdownTool(const PropertyList& properties) {
    (void)properties;
    return std::string("Countdown UI is not implemented on this firmware (schedule reminders are supported).");
}
