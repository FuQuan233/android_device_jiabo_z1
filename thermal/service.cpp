// SPDX-License-Identifier: Apache-2.0
// MT6572 / MT6323: expose real kernel sensors and cpufreq cooling only.
#include <aidl/android/hardware/thermal/BnThermal.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <glob.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

using namespace aidl::android::hardware::thermal;
using ndk::ScopedAStatus;
namespace {
bool readNumber(const std::string& path, int64_t* value) {
    std::string text;
    return android::base::ReadFileToString(path, &text) &&
        android::base::ParseInt(android::base::Trim(text), value);
}
std::vector<std::string> paths(const std::string& pattern) {
    glob_t matches{};
    std::vector<std::string> result;
    if (!glob(pattern.c_str(), 0, nullptr, &matches)) {
        for (size_t i = 0; i < matches.gl_pathc; ++i) result.emplace_back(matches.gl_pathv[i]);
    }
    globfree(&matches);
    return result;
}
std::string findDevice(const std::string& pattern, const std::string& type) {
    for (const auto& path : paths(pattern)) {
        std::string actual;
        if (android::base::ReadFileToString(path + "/type", &actual) &&
            android::base::Trim(actual) == type) return path;
    }
    return {};
}
ScopedAStatus bad(const char* message) {
    return ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT, message);
}
ScopedAStatus ioError() {
    return ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_STATE,
        "Cannot read MT6572/MT6323 thermal or cpufreq cooling state");
}

class Thermal final : public BnThermal {
    struct Cookie { std::weak_ptr<Thermal> owner; uint64_t id; };
    struct Callback {
        std::shared_ptr<IThermalChangedCallback> target;
        std::shared_ptr<ICoolingDeviceChangedCallback> coolingTarget;
        std::optional<TemperatureType> type;
        std::optional<CoolingType> coolingType;
        Cookie* cookie;
        uint64_t id;
        bool initial = true;
        ndk::SpAIBinder binder() const { return target ? target->asBinder() : coolingTarget->asBinder(); }
    };
    struct Delivery { std::shared_ptr<IThermalChangedCallback> target; Temperature value; uint64_t id; };
    struct CoolingDelivery { std::shared_ptr<ICoolingDeviceChangedCallback> target; CoolingDevice value; uint64_t id; };

public:
    Thermal() : death_(AIBinder_DeathRecipient_new([](void* raw) {
        auto* cookie = static_cast<Cookie*>(raw);
        if (auto owner = cookie->owner.lock()) owner->remove(cookie->id, false);
    })) {
        // NDK guarantees this runs after any death callback, including link failure.
        AIBinder_DeathRecipient_setOnUnlinked(death_.get(), [](void* raw) {
            delete static_cast<Cookie*>(raw);
        });
    }
    ~Thermal() override {
        std::vector<Callback> callbacks;
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            callbacks.swap(callbacks_);
        }
        condition_.notify_all();
        if (worker_.joinable()) worker_.join();
        for (const auto& c : callbacks)
            AIBinder_unlinkToDeath(c.binder().get(), death_.get(), c.cookie);
    }
    bool initialize() {
        cpu_ = findDevice("/sys/class/thermal/thermal_zone*", "cpu-thermal");
        battery_ = findDevice("/sys/class/thermal/thermal_zone*", "mt6323-battery");
        cooling_ = findDevice("/sys/class/thermal/cooling_device*", "cpufreq-cpu0");
        if (cpu_.empty() || battery_.empty() || cooling_.empty()) return false;
        bool passive = false, critical = false;
        for (const auto& path : paths(cpu_ + "/trip_point_*_type")) {
            std::string type;
            int64_t value;
            if (!android::base::ReadFileToString(path, &type) ||
                !readNumber(path.substr(0, path.size() - 5) + "_temp", &value)) continue;
            if (android::base::Trim(type) == "passive") { passive_ = value / 1000.f; passive = true; }
            if (android::base::Trim(type) == "critical") { critical_ = value / 1000.f; critical = true; }
        }
        if (!passive || !critical || passive_ <= 0 || critical_ <= passive_) return false;
        std::vector<Temperature> current;
        return getTemperatures(&current).isOk();
    }
    void start() { worker_ = std::thread([this] { watch(); }); }

    ScopedAStatus getTemperatures(std::vector<Temperature>* out) override {
        int64_t cpu, battery, state;
        if (!readNumber(cpu_ + "/temp", &cpu) || !readNumber(battery_ + "/temp", &battery) ||
            !readNumber(cooling_ + "/cur_state", &state)) return ioError();
        Temperature soc;
        soc.type = TemperatureType::CPU;
        soc.name = "cpu-thermal";
        soc.value = cpu / 1000.f;
        soc.throttlingStatus = soc.value >= critical_ ? ThrottlingSeverity::SHUTDOWN :
            (state > 0 || soc.value >= passive_) ? ThrottlingSeverity::LIGHT : ThrottlingSeverity::NONE;
        Temperature cell;
        cell.type = TemperatureType::BATTERY;
        cell.name = "battery";
        cell.value = battery / 1000.f;
        cell.throttlingStatus = ThrottlingSeverity::NONE; // No unqualified battery mitigation curve.
        *out = {soc, cell};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getTemperaturesWithType(TemperatureType type, std::vector<Temperature>* out) override {
        auto status = getTemperatures(out);
        if (status.isOk()) std::erase_if(*out, [type](const auto& t) { return t.type != type; });
        return status;
    }
    ScopedAStatus getCoolingDevices(std::vector<CoolingDevice>* out) override {
        int64_t value;
        if (!readNumber(cooling_ + "/cur_state", &value)) return ioError();
        CoolingDevice device;
        device.type = CoolingType::CPU;
        device.name = "cpufreq-cpu0";
        device.value = value;
        *out = {device};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getCoolingDevicesWithType(CoolingType type, std::vector<CoolingDevice>* out) override {
        auto status = getCoolingDevices(out);
        if (status.isOk()) std::erase_if(*out, [type](const auto& d) { return d.type != type; });
        return status;
    }
    ScopedAStatus getTemperatureThresholds(std::vector<TemperatureThreshold>* out) override {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        TemperatureThreshold cpu;
        cpu.type = TemperatureType::CPU;
        cpu.name = "cpu-thermal";
        cpu.hotThrottlingThresholds.assign(7, nan);
        cpu.coldThrottlingThresholds.assign(7, nan);
        cpu.hotThrottlingThresholds[static_cast<int>(ThrottlingSeverity::LIGHT)] = passive_;
        cpu.hotThrottlingThresholds[static_cast<int>(ThrottlingSeverity::SHUTDOWN)] = critical_;
        TemperatureThreshold battery;
        battery.type = TemperatureType::BATTERY;
        battery.name = "battery";
        battery.hotThrottlingThresholds.assign(7, nan);
        battery.coldThrottlingThresholds.assign(7, nan);
        *out = {cpu, battery};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getTemperatureThresholdsWithType(TemperatureType type,
        std::vector<TemperatureThreshold>* out) override {
        auto status = getTemperatureThresholds(out);
        std::erase_if(*out, [type](const auto& t) { return t.type != type; });
        return status;
    }
    ScopedAStatus registerThermalChangedCallback(const std::shared_ptr<IThermalChangedCallback>& c) override {
        return add(c, nullptr, std::nullopt, std::nullopt);
    }
    ScopedAStatus registerThermalChangedCallbackWithType(
        const std::shared_ptr<IThermalChangedCallback>& c, TemperatureType type) override {
        return add(c, nullptr, type, std::nullopt);
    }
    ScopedAStatus unregisterThermalChangedCallback(const std::shared_ptr<IThermalChangedCallback>& c) override {
        if (!c) return bad("Null callback");
        return unregister(c->asBinder());
    }
    ScopedAStatus registerCoolingDeviceChangedCallbackWithType(
        const std::shared_ptr<ICoolingDeviceChangedCallback>& c, CoolingType type) override {
        return add(nullptr, c, std::nullopt, type);
    }
    ScopedAStatus unregisterCoolingDeviceChangedCallback(
        const std::shared_ptr<ICoolingDeviceChangedCallback>& c) override {
        if (!c) return bad("Null callback");
        return unregister(c->asBinder());
    }
    ScopedAStatus forecastSkinTemperature(int32_t seconds, float* out) override {
        if (seconds < 0) return bad("Negative forecast interval");
        *out = std::numeric_limits<float>::quiet_NaN();
        return ScopedAStatus::fromExceptionCodeWithMessage(EX_UNSUPPORTED_OPERATION,
            "No calibrated skin sensor or skin-temperature forecast on A1260");
    }

private:
    ScopedAStatus unregister(const ndk::SpAIBinder& binder) {
        uint64_t id;
        {
            std::lock_guard lock(mutex_);
            auto it = std::find_if(callbacks_.begin(), callbacks_.end(),
                [&](const auto& x) { return x.binder() == binder; });
            if (it == callbacks_.end()) return bad("Callback is not registered");
            id = it->id;
        }
        remove(id, true);
        return ScopedAStatus::ok();
    }

    ScopedAStatus add(const std::shared_ptr<IThermalChangedCallback>& c,
        const std::shared_ptr<ICoolingDeviceChangedCallback>& cooling,
        std::optional<TemperatureType> type, std::optional<CoolingType> coolingType) {
        if (!c && !cooling) return bad("Null callback");
        auto binder = c ? c->asBinder() : cooling->asBinder();
        {
            std::lock_guard lock(mutex_);
            if (std::any_of(callbacks_.begin(), callbacks_.end(),
                [&](const auto& x) { return x.binder() == binder; }))
                return bad("Callback already registered");
            auto* cookie = new Cookie{ref<Thermal>(), ++nextId_};
            uint64_t id = cookie->id;
            callbacks_.push_back({c, cooling, type, coolingType, cookie, id, true});
            auto status = AIBinder_linkToDeath(binder.get(), death_.get(), cookie);
            if (status != STATUS_OK) {
                callbacks_.pop_back(); // onUnlinked owns cookie even when linking fails.
                return ScopedAStatus::fromStatus(status);
            }
            refresh_ = true;
        }
        condition_.notify_all();
        return ScopedAStatus::ok();
    }
    void remove(uint64_t id, bool unlink) {
        std::optional<Callback> removed;
        {
            std::lock_guard lock(mutex_);
            auto it = std::find_if(callbacks_.begin(), callbacks_.end(),
                [id](const auto& c) { return c.id == id; });
            if (it == callbacks_.end()) return;
            removed = *it;
            callbacks_.erase(it);
        }
        if (unlink) AIBinder_unlinkToDeath(removed->binder().get(), death_.get(), removed->cookie);
    }
    void watch() {
        std::array<ThrottlingSeverity, 2> previous{ThrottlingSeverity::NONE, ThrottlingSeverity::NONE};
        int64_t previousCooling = -1;
        while (true) {
            {
                std::unique_lock lock(mutex_);
                // A normal monotonic condition wait: no wake lock or wakeup alarm.
                condition_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_ || refresh_; });
                if (stop_) return;
                refresh_ = false;
            }
            std::vector<Temperature> current;
            std::vector<CoolingDevice> cooling;
            if (!getTemperatures(&current).isOk() || !getCoolingDevices(&cooling).isOk())
                continue; // Never publish invented recovery on I/O error.
            std::vector<Delivery> deliveries;
            std::vector<CoolingDelivery> coolingDeliveries;
            {
                std::lock_guard lock(mutex_);
                for (auto& c : callbacks_) {
                    for (size_t i = 0; i < current.size(); ++i)
                        if (c.target && (!c.type || *c.type == current[i].type) &&
                            (c.initial || previous[i] != current[i].throttlingStatus))
                            deliveries.push_back({c.target, current[i], c.id});
                    if (c.coolingTarget && c.coolingType == cooling[0].type &&
                        (c.initial || previousCooling != cooling[0].value))
                        coolingDeliveries.push_back({c.coolingTarget, cooling[0], c.id});
                    c.initial = false;
                }
            }
            for (size_t i = 0; i < current.size(); ++i) previous[i] = current[i].throttlingStatus;
            previousCooling = cooling[0].value;
            // Binder callbacks must run outside the registration/state mutex.
            for (const auto& d : deliveries)
                if (d.target->notifyThrottling(d.value).getStatus() == STATUS_DEAD_OBJECT) remove(d.id, true);
            for (const auto& d : coolingDeliveries)
                if (d.target->notifyCoolingDeviceChanged(d.value).getStatus() == STATUS_DEAD_OBJECT) remove(d.id, true);
        }
    }
    std::string cpu_, battery_, cooling_;
    float passive_ = 0, critical_ = 0;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool stop_ = false, refresh_ = true;
    uint64_t nextId_ = 0;
    std::vector<Callback> callbacks_;
    ndk::ScopedAIBinder_DeathRecipient death_;
    std::thread worker_;
};
} // namespace

int main(int argc, char** argv) {
    (void)argc;
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::SYSTEM));
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    auto service = ndk::SharedRefBase::make<Thermal>();
    if (!service->initialize()) {
        LOG(ERROR) << "MT6572 thermal sensors/cooling devices or trip points are unavailable";
        return 1;
    }
    std::string instance = std::string(Thermal::descriptor) + "/default";
    if (AServiceManager_addService(service->asBinder().get(), instance.c_str()) != STATUS_OK) return 1;
    service->start();
    LOG(INFO) << "MT6572 CPU/battery thermal HAL ready";
    ABinderProcess_joinThreadPool();
    return 1;
}
