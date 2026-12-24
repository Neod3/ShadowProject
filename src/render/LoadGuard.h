#pragma once
// Performance protection: decides when to make the shadow lighter. It only acts when the
// game is slow AND the shadow is expensive at the same time, and always by the median: with
// time to spare, the GPU stops in the middle of the pass and the measurement of a single
// frame includes the wait (peaks of 14 ms were measured in a 1.8 ms pass).
//
// Only math, no D3D. Used only on the render thread.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <vector>

namespace sp::render
{
    class LoadGuard
    {
    public:
        using Clock = std::chrono::steady_clock;

        static constexpr std::uint32_t kLevels = 4;

        // Once per frame with shadows. a_budgetMs <= 0: protection off.
        // true = the level changed.
        bool Frame(Clock::time_point a_now, float a_budgetMs)
        {
            const float ms = std::chrono::duration<float, std::milli>(a_now - last_).count();
            last_ = a_now;
            if (a_budgetMs <= 0.f)
            {
                const bool changed = level_ != 0;
                *this = {};
                last_ = a_now;
                return changed;
            }
            if (ms > kPauseMs)
            {
                Restart(a_now);  // menu, loading or a stretch without shadows
                return false;
            }
            frames_.push_back(ms);
            if (a_now - windowStart_ < kWindow || costs_.size() < kMinSamples)
            {
                if (frames_.size() >= kMaxFrames)
                {
                    Restart(a_now);  // no cost measured by the GPU: the list must not grow forever
                }
                return false;
            }
            const float frame = Median(frames_);
            const float cost = Median(costs_);
            Restart(a_now);
            return Decide(a_now, frame, cost, a_budgetMs);
        }

        void AddCost(float a_ms) { costs_.push_back(a_ms); }

        [[nodiscard]] std::uint32_t Level() const { return level_; }
        // How many flames may cast. Sampling the map less at the edges gave no gain.
        [[nodiscard]] std::uint32_t CasterLimit() const
        {
            constexpr std::uint32_t kAll = std::numeric_limits<std::uint32_t>::max();
            constexpr std::uint32_t limits[kLevels]{ kAll, 8, 4, 2 };
            return limits[level_];
        }
        // Medians of the last decision, for the log.
        [[nodiscard]] float FrameMs() const { return frameMs_; }
        [[nodiscard]] float CostMs() const { return costMs_; }

    private:
        static constexpr float kPauseMs = 200.f;
        static constexpr float kSlowFrameMs = 17.5f;  // below about 57 FPS
        static constexpr auto kWindow = std::chrono::seconds(2);
        static constexpr std::size_t kMinSamples = 20;
        static constexpr std::size_t kMaxFrames = 10000;
        static constexpr auto kMinWait = std::chrono::seconds(10);
        static constexpr auto kMaxWait = std::chrono::seconds(320);

        [[nodiscard]] static float Median(std::vector<float>& a_values)
        {
            const auto middle = a_values.begin() + static_cast<std::ptrdiff_t>(a_values.size() / 2);
            std::nth_element(a_values.begin(), middle, a_values.end());
            return *middle;
        }

        void Restart(Clock::time_point a_now)
        {
            windowStart_ = a_now;
            frames_.clear();
            costs_.clear();
        }

        bool Decide(Clock::time_point a_now, float a_frame, float a_cost, float a_budget)
        {
            frameMs_ = a_frame;
            costMs_ = a_cost;
            const bool slow = a_frame > kSlowFrameMs;
            heavyWindows_ = slow && a_cost > a_budget ? heavyWindows_ + 1 : 0;
            if (heavyWindows_ >= 2 && level_ + 1 < kLevels)
            {
                // Got heavy right after going back up: waits longer and longer before trying again.
                wait_ = raised_ && a_now - changed_ < std::chrono::seconds(30) ? std::min<Clock::duration>(wait_ * 2, kMaxWait) : wait_;
                return Change(a_now, level_ + 1, false);
            }
            if (level_ == 0)
            {
                if (a_now - changed_ > std::chrono::seconds(60))
                {
                    wait_ = kMinWait;
                }
                return false;
            }
            // Far below the limit, the scene has changed: the long wait is not needed.
            const auto wait = a_cost < a_budget * 0.5f ? Clock::duration(kMinWait) : wait_;
            if (!slow && a_cost < a_budget && a_now - changed_ >= wait)
            {
                return Change(a_now, level_ - 1, true);
            }
            return false;
        }

        bool Change(Clock::time_point a_now, std::uint32_t a_level, bool a_raised)
        {
            level_ = a_level;
            raised_ = a_raised;
            changed_ = a_now;
            heavyWindows_ = 0;
            return true;
        }

        std::uint32_t level_ = 0;
        std::uint32_t heavyWindows_ = 0;
        bool raised_ = false;  // the last change gave quality back
        float frameMs_ = 0.f;
        float costMs_ = 0.f;
        Clock::duration wait_ = kMinWait;
        Clock::time_point changed_{};
        Clock::time_point last_{};
        Clock::time_point windowStart_{};
        std::vector<float> frames_;
        std::vector<float> costs_;
    };
}  // namespace sp::render
