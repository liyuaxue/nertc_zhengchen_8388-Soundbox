#ifndef __DAH11_SENSOR_H__
#define __DAH11_SENSOR_H__

#include <mutex>

class Dah11Sensor {
public:
    Dah11Sensor();
    ~Dah11Sensor();

    /// 返回最近一次成功读取的温湿度；尚无有效数据时返回 false。
    bool GetCachedReading(float& temperature_c, float& humidity_percent);

private:
    bool ReadOnce(float& temperature_c, float& humidity_percent);
    void UpdateLoop();

    std::mutex mutex_;
    float last_temperature_c_ = 0.0f;
    float last_humidity_percent_ = 0.0f;
    bool has_valid_data_ = false;
    bool read_error_reported_ = false;
};

#endif // __DAH11_SENSOR_H__

