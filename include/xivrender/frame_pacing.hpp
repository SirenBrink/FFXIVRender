#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <windows.h>

namespace xivrender::pacing {

struct Snapshot {
    static constexpr unsigned kHistorySize = 180;
    enum class Grade { Waiting, Smooth, Fair, Choppy };

    std::array<float, kHistorySize> history_ms{};
    unsigned count = 0;
    float avg_ms = 0.0f;
    float avg_fps = 0.0f;
    float p95_ms = 0.0f;
    float p99_ms = 0.0f;
    float low_1pct_fps = 0.0f;
    float jitter_ms = 0.0f;
    float stddev_ms = 0.0f;
    float max_ms = 0.0f;
    unsigned stutters = 0;
    Grade grade = Grade::Waiting;
};

inline const char *grade_name(Snapshot::Grade grade) {
    switch (grade) {
    case Snapshot::Grade::Smooth:
        return "Smooth";
    case Snapshot::Grade::Fair:
        return "Fair";
    case Snapshot::Grade::Choppy:
        return "Choppy";
    default:
        return "Measuring";
    }
}

class Tracker {
  public:
    void reset() {
        ring_ = {};
        head_ = 0;
        count_ = 0;
        last_qpc_ = 0;
    }

    void record_ms(float dt_ms) {
        if (!std::isfinite(dt_ms) || dt_ms <= 0.1f || dt_ms > 500.0f)
            return;
        ring_[head_] = dt_ms;
        head_ = (head_ + 1) % Snapshot::kHistorySize;
        if (count_ < Snapshot::kHistorySize)
            ++count_;
    }

    void record_now() {
        LARGE_INTEGER now{}, freq{};
        if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
            return;
        if (last_qpc_ > 0 && now.QuadPart > last_qpc_) {
            const double dt_ms =
                static_cast<double>(now.QuadPart - last_qpc_) * 1000.0 / static_cast<double>(freq.QuadPart);
            if (dt_ms > 500.0) {
                // Loading screen or alt-tab pause: skip interval cleanly.
                last_qpc_ = now.QuadPart;
                return;
            }
            record_ms(static_cast<float>(dt_ms));
        }
        last_qpc_ = now.QuadPart;
    }

    Snapshot snapshot() const {
        Snapshot out{};
        out.count = count_;
        if (!count_)
            return out;

        const unsigned start = (head_ + Snapshot::kHistorySize - count_) % Snapshot::kHistorySize;
        double sum = 0.0;
        double jitter_sum = 0.0;
        float max_val = 0.0f;
        std::array<float, Snapshot::kHistorySize> sorted{};

        for (unsigned i = 0; i < count_; ++i) {
            const float v = ring_[(start + i) % Snapshot::kHistorySize];
            out.history_ms[i] = v;
            sorted[i] = v;
            sum += double(v);
            if (v > max_val)
                max_val = v;
            if (i > 0)
                jitter_sum += std::abs(double(v) - double(out.history_ms[i - 1]));
        }

        std::sort(sorted.begin(), sorted.begin() + count_);
        const double mean = sum / double(count_);
        double var_sum = 0.0;
        for (unsigned i = 0; i < count_; ++i) {
            const double d = double(out.history_ms[i]) - mean;
            var_sum += d * d;
        }

        const float median = sorted[count_ / 2];
        const unsigned p95_idx = std::min(count_ - 1, static_cast<unsigned>(std::ceil(double(count_) * 0.95)) - 1);
        const unsigned p99_idx = std::min(count_ - 1, static_cast<unsigned>(std::ceil(double(count_) * 0.99)) - 1);
        const float stutter_thresh = std::max(2.0f * median, median + 8.0f);
        unsigned stutters = 0;
        for (unsigned i = 0; i < count_; ++i) {
            if (out.history_ms[i] > stutter_thresh)
                ++stutters;
        }

        out.avg_ms = static_cast<float>(mean);
        out.avg_fps = out.avg_ms > 0.0f ? 1000.0f / out.avg_ms : 0.0f;
        out.p95_ms = sorted[p95_idx];
        out.p99_ms = sorted[p99_idx];
        out.low_1pct_fps = out.p99_ms > 0.0f ? 1000.0f / out.p99_ms : 0.0f;
        out.jitter_ms = count_ > 1 ? static_cast<float>(jitter_sum / double(count_ - 1)) : 0.0f;
        out.stddev_ms = static_cast<float>(std::sqrt(var_sum / double(count_)));
        out.max_ms = max_val;
        out.stutters = stutters;

        if (count_ < 15)
            out.grade = Snapshot::Grade::Waiting;
        else if (out.jitter_ms < 1.5f && out.stutters == 0)
            out.grade = Snapshot::Grade::Smooth;
        else if (out.jitter_ms < 3.5f && out.stutters <= 2)
            out.grade = Snapshot::Grade::Fair;
        else
            out.grade = Snapshot::Grade::Choppy;
        return out;
    }

  private:
    std::array<float, Snapshot::kHistorySize> ring_{};
    unsigned head_ = 0;
    unsigned count_ = 0;
    LONGLONG last_qpc_ = 0;
};

namespace detail {
inline std::mutex &global_mutex() {
    static std::mutex m;
    return m;
}
inline Tracker &global_tracker() {
    static Tracker t;
    return t;
}
} // namespace detail

inline void record_present() {
    std::lock_guard lock(detail::global_mutex());
    detail::global_tracker().record_now();
}

inline Snapshot snapshot() {
    std::lock_guard lock(detail::global_mutex());
    return detail::global_tracker().snapshot();
}

inline void reset() {
    std::lock_guard lock(detail::global_mutex());
    detail::global_tracker().reset();
}

} // namespace xivrender::pacing
