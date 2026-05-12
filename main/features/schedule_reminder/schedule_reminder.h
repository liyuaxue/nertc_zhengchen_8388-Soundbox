#ifndef SCHEDULE_REMINDER_H
#define SCHEDULE_REMINDER_H

#include <ctime>
#include <string>
#include <vector>
#include <functional>
#include <mutex>
#include <esp_timer.h>

struct ScheduleItem {
    std::string id;
    std::string title;
    std::string description;
    time_t trigger_time;
    bool enabled;
    bool recurring;
    int repeat_interval;
    std::string created_at;

    ScheduleItem()
        : trigger_time(0),
          enabled(true),
          recurring(false),
          repeat_interval(0) {}
};

enum class ScheduleError {
    kSuccess = 0,
    kMaxItemsReached,
    kDuplicateId,
    kInvalidTime,
    kStorageError,
    kNotFound,
    kNotInitialized
};

class ScheduleReminder {
public:
    static ScheduleReminder& GetInstance();

    bool Initialize();
    void Shutdown();

    ScheduleError AddSchedule(const ScheduleItem& item);
    ScheduleError RemoveSchedule(const std::string& id);
    ScheduleError ClearAllSchedules();
    ScheduleError UpdateSchedule(const std::string& id, const ScheduleItem& item);

    std::vector<ScheduleItem> GetSchedules() const;
    ScheduleItem* GetSchedule(const std::string& id);
    ScheduleItem* GetNextSchedule();

    void CheckDueSchedules();
    void SetReminderCallback(std::function<void(const ScheduleItem&)> callback);

private:
    ScheduleReminder();
    ~ScheduleReminder();

    bool SetupTimer();
    void LoadSchedules();
    bool SaveSchedules();
    void ProcessDueSchedule(const ScheduleItem& item);
    static void TimerCallback(void* arg);

    std::vector<ScheduleItem> schedules_;
    std::function<void(const ScheduleItem&)> reminder_callback_;
    esp_timer_handle_t check_timer_;
    bool initialized_;
    mutable std::mutex schedules_mutex_;
};

#endif
