#pragma once

// When an input device delivers its next state.
//
// Many pads deliver new states on a fixed schedule of their own (an Xbox pad
// every 8 ms, a stock GameCube adapter likely every 8 ms). The fit below
// learns that schedule from the times new states are seen arriving, never
// from the device type, and predicts when the next one is due. Rollback
// netplay uses it to wait for a state that lands just after its controller
// read (wait_for_pad_state in rmgk_gekko.cpp).
//
// A pad that reports only when something changes shows nothing while it's
// idle, so a fit is kept through idle stretches for as long as its own
// regression says its prediction is still good. Header-only: each input
// plugin builds it in.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace rmgk::input
{

// A copy of what the fit knows, cheap to hand to another thread.
struct ReportSchedule
{
    bool locked = false;       // a grid is fitted
    double periodUs = 0;       // its interval
    double originUs = 0;       // the time of grid point 0, on the observer's clock
    // The regression's spread, for its prediction error away from its data.
    double meanK = 0;
    double sumSqK = 0;
    double residualUs = 0;
    int points = 0;
    // States arrive within this long after their grid point about 90% of the time.
    double marginUs = 0;
    // Recent states arrived on the grid and within the margin.
    bool steady = false;
    std::int64_t lastOnGridUs = 0;
    // States arrive faster than any wait could use; their interval (0 = not fast).
    double fastIntervalUs = 0;
    // The median gap between the last 64 states (0 = too few yet). Without a
    // grid it stands in as the interval, so a pad no grid fits still reads as
    // fast or not (1.5-2.5 ms pads, seen through 1 ms looks, often fit neither).
    double typicalGapUs = 0;

    struct Next
    {
        bool trusted = false;
        std::int32_t intervalUs = 0; // 0 = unknown
        std::int64_t dueUs = 0;      // the next grid point, observer clock
        std::int32_t marginUs = 0;
    };

    // The predicted error the fit may have at a grid point and still be used.
    static constexpr double MaxPredictionErrorUs = 300;
    // Never trusted longer than this after the last state seen on the grid.
    static constexpr std::int64_t MaxIdleUs = 30'000'000;

    Next Predict(std::int64_t nowUs) const
    {
        Next next;
        if (!locked)
        {
            next.intervalUs = static_cast<std::int32_t>(std::lround(fastIntervalUs > 0 ? fastIntervalUs : typicalGapUs));
            return next;
        }
        // The earliest grid point whose state may still be on its way.
        const double k = std::ceil((static_cast<double>(nowUs) - marginUs - originUs) / periodUs);
        const double dk = k - meanK;
        const double errorUs = residualUs *
            std::sqrt(1.0 / std::max(points, 1) + (sumSqK > 0 ? dk * dk / sumSqK : 1e9));
        next.intervalUs = static_cast<std::int32_t>(std::lround(periodUs));
        next.dueUs = static_cast<std::int64_t>(std::llround(originUs + k * periodUs));
        next.marginUs = static_cast<std::int32_t>(std::lround(marginUs));
        next.trusted = steady && errorUs <= MaxPredictionErrorUs && nowUs - lastOnGridUs <= MaxIdleUs;
        return next;
    }
};

// Counters for a log line. Since the last Reset().
struct ReportScheduleStats
{
    unsigned int observed = 0; // states seen arriving
    unsigned int vague = 0;    // left out: the look before was too long ago
    unsigned int onGrid = 0;
    unsigned int offGrid = 0;
    unsigned int late = 0;     // arrived after due + margin
    unsigned int locks = 0;
    unsigned int unlocks = 0;
    unsigned int fractionFixes = 0; // locked on a whole fraction of the interval, corrected
    // Arrivals seen while the schedule was unsteady, by reason.
    unsigned int unsteadyOffGrid = 0, unsteadyLate = 0, unsteadySpread = 0;
    double q05Us = 0, q50Us = 0, q95Us = 0; // arrival after the grid point
};

// Not thread-safe: one thread observes, and publishes Schedule() copies.
class ReportScheduleFit
{
public:
    void Reset()
    {
        *this = ReportScheduleFit{};
    }

    const ReportSchedule& Schedule() const
    {
        return m_Schedule;
    }

    const ReportScheduleStats& Stats() const
    {
        return m_Stats;
    }

    // A new state was first seen at seenUs. notSeenUs is the last look before
    // that, which still found the old state; equal to seenUs when the arrival
    // time is exact. The state arrived somewhere in between.
    void Observe(std::int64_t notSeenUs, std::int64_t seenUs)
    {
        if (seenUs < notSeenUs || seenUs < m_LastSeenUs)
        {
            return;
        }
        m_LastSeenUs = seenUs;
        ++m_Stats.observed;
        if (seenUs - notSeenUs > MaxWidthUs)
        {
            ++m_Stats.vague;
            return;
        }

        m_Recent[m_RecentNext] = {notSeenUs, seenUs};
        m_RecentNext = (m_RecentNext + 1) % m_Recent.size();
        m_RecentCount = std::min<int>(m_RecentCount + 1, static_cast<int>(m_Recent.size()));

        if (update_fast())
        {
            return;
        }
        if (!m_Schedule.locked)
        {
            // A few tries a second: each scans every candidate interval.
            if (seenUs - m_LastAcquireUs >= 250'000)
            {
                m_LastAcquireUs = seenUs;
                acquire(seenUs);
            }
            return;
        }
        follow(notSeenUs, seenUs);
    }

private:
    // A look more than this long before the arrival leaves its time too vague.
    static constexpr std::int64_t MaxWidthUs = 2500;
    static constexpr double MinPeriodUs = 1500;
    static constexpr double MaxPeriodUs = 20000;
    // Below this, states arrive about as often as anyone looks: nothing to wait for.
    static constexpr double FastGapUs = 1800;

    struct Observation
    {
        std::int64_t lo = 0, hi = 0;
        double mid() const { return 0.5 * static_cast<double>(lo + hi); }
    };
    struct Point
    {
        double k = 0;
        std::int64_t lo = 0, hi = 0;
    };

    template <std::size_t N>
    static int count_flags(const std::array<std::uint8_t, N>& flags)
    {
        int count = 0;
        for (const auto flag : flags) count += flag;
        return count;
    }

    // Observations oldest first.
    int recent_in_order(std::array<Observation, 64>& out) const
    {
        const int start = (m_RecentNext - m_RecentCount + static_cast<int>(m_Recent.size())) % static_cast<int>(m_Recent.size());
        for (int i = 0; i < m_RecentCount; i++)
        {
            out[i] = m_Recent[(start + i) % m_Recent.size()];
        }
        return m_RecentCount;
    }

    bool update_fast()
    {
        std::array<Observation, 64> recent;
        const int count = recent_in_order(recent);
        if (count < 48)
        {
            return false;
        }
        std::array<double, 63> gaps;
        int fast = 0;
        for (int i = 1; i < count; i++)
        {
            gaps[i - 1] = recent[i].mid() - recent[i - 1].mid();
            fast += gaps[i - 1] < FastGapUs;
        }
        std::nth_element(gaps.begin(), gaps.begin() + (count - 1) / 2, gaps.begin() + (count - 1));
        m_Schedule.typicalGapUs = gaps[(count - 1) / 2];
        if (fast * 4 < (count - 1) * 3)
        {
            m_Schedule.fastIntervalUs = 0;
            return false;
        }
        m_Schedule.fastIntervalUs = gaps[(count - 1) / 2];
        if (m_Schedule.locked)
        {
            unlock();
        }
        return true;
    }

    void unlock()
    {
        const double fast = m_Schedule.fastIntervalUs, typical = m_Schedule.typicalGapUs;
        m_Schedule = ReportSchedule{};
        m_Schedule.fastIntervalUs = fast;
        m_Schedule.typicalGapUs = typical;
        m_PointCount = m_PointNext = 0;
        m_OffGrid.fill(0);
        m_Late.fill(0);
        m_FlagNext = 0;
        m_SinceMargin = 0;
        m_WindowLoUs = m_WindowHiUs = 0;
        ++m_Stats.unlocks;
    }

    // Finds the interval from the gaps between recent arrivals (a gap is a
    // whole number of intervals plus noise), then the phase from the latest ones.
    void acquire(std::int64_t nowUs)
    {
        std::array<Observation, 64> recent;
        const int count = recent_in_order(recent);
        std::array<double, 63> gaps;
        int numGaps = 0;
        for (int i = 1; i < count; i++)
        {
            if (nowUs - recent[i - 1].hi > 2'000'000)
            {
                continue;
            }
            const double gap = recent[i].mid() - recent[i - 1].mid();
            if (gap >= MinPeriodUs && gap <= 25000)
            {
                gaps[numGaps++] = gap;
            }
        }
        if (numGaps < 16)
        {
            return;
        }

        constexpr double stepUs = 25;
        constexpr int candidates = static_cast<int>((MaxPeriodUs - MinPeriodUs) / stepUs) + 1;
        std::array<float, candidates> score{};
        float best = -1;
        for (int c = 0; c < candidates; c++)
        {
            const double period = MinPeriodUs + c * stepUs;
            double sum = 0;
            for (int i = 0; i < numGaps; i++)
            {
                sum += std::cos(6.283185307179586 * gaps[i] / period);
            }
            score[c] = static_cast<float>(sum / numGaps);
            best = std::max(best, score[c]);
        }
        if (best < 0.75f)
        {
            return;
        }
        // Every whole fraction of the interval fits the gaps as well: take the
        // peak with the longest interval, and its top.
        int c = candidates - 1;
        while (c > 0 && score[c] < best - 0.05f)
        {
            c--;
        }
        int top = c;
        while (c > 0 && score[c] >= best - 0.05f)
        {
            if (score[c] > score[top]) top = c;
            c--;
        }
        double period = MinPeriodUs + top * stepUs;

        // The phase, and a finer interval, from the arrivals of the last 30
        // intervals: few enough that the coarse interval can't slip a whole one.
        const double latest = recent[count - 1].mid();
        std::array<Point, 64> points;
        int numPoints = 0;
        for (int i = 0; i < count; i++)
        {
            const double mid = recent[i].mid();
            if (latest - mid <= 30 * period)
            {
                points[numPoints++] = {std::round((mid - latest) / period), recent[i].lo, recent[i].hi};
            }
        }
        if (numPoints < 10)
        {
            return;
        }
        double origin = 0;
        double residual = 0;
        double meanK = 0, sumSqK = 0;
        const auto at = [&](int i) -> const Point& { return points[i]; };
        if (!regress(at, numPoints, period, origin, residual, meanK, sumSqK) ||
            period < MinPeriodUs || period > MaxPeriodUs)
        {
            return;
        }
        int closeToGrid = 0;
        for (int i = 0; i < numPoints; i++)
        {
            const double r = 0.5 * static_cast<double>(points[i].lo + points[i].hi) - (origin + points[i].k * period);
            closeToGrid += std::abs(r) <= period / 4;
        }
        if (closeToGrid * 5 < numPoints * 4)
        {
            return;
        }

        m_Schedule.locked = true;
        m_Schedule.periodUs = period;
        m_Schedule.originUs = origin;
        m_PointCount = m_PointNext = 0;
        for (int i = 0; i < numPoints; i++)
        {
            add_point(points[i]);
        }
        m_SinceMargin = Points;
        ++m_Stats.locks;
        refit();
    }

    // Least squares of arrival midpoints on grid index: interval and origin.
    // at(i) gives the i-th point.
    template <typename At>
    static bool regress(At at, int count, double& period, double& origin, double& residual,
                        double& meanK, double& sumSqK)
    {
        if (count < 3)
        {
            return false;
        }
        const auto mid = [](const Point& point) { return 0.5 * static_cast<double>(point.lo + point.hi); };
        double sumK = 0, sumM = 0;
        // Midpoints relative to the first, so large clock values keep their precision.
        const double base = mid(at(0));
        for (int i = 0; i < count; i++)
        {
            sumK += at(i).k;
            sumM += mid(at(i)) - base;
        }
        const double kBar = sumK / count, mBar = sumM / count;
        double skk = 0, skm = 0;
        for (int i = 0; i < count; i++)
        {
            const double dk = at(i).k - kBar;
            skk += dk * dk;
            skm += dk * (mid(at(i)) - base - mBar);
        }
        if (skk <= 0)
        {
            return false;
        }
        period = skm / skk;
        origin = base + mBar - period * kBar;
        double sumSq = 0;
        for (int i = 0; i < count; i++)
        {
            const double r = mid(at(i)) - (origin + at(i).k * period);
            sumSq += r * r;
        }
        residual = std::sqrt(sumSq / std::max(count - 2, 1));
        meanK = kBar;
        sumSqK = skk;
        return true;
    }

    void add_point(const Point& point)
    {
        m_Points[m_PointNext] = point;
        m_PointNext = (m_PointNext + 1) % Points;
        m_PointCount = std::min(m_PointCount + 1, Points);
    }

    void refit()
    {
        const int start = (m_PointNext - m_PointCount + Points) % Points;
        const auto at = [&](int i) -> const Point& { return m_Points[(start + i) % Points]; };
        double period = m_Schedule.periodUs, origin = 0, residual = 0, meanK = 0, sumSqK = 0;
        if (!regress(at, m_PointCount, period, origin, residual, meanK, sumSqK))
        {
            return;
        }
        m_Schedule.periodUs = period;
        m_Schedule.originUs = origin;
        m_Schedule.residualUs = residual;
        m_Schedule.meanK = meanK;
        m_Schedule.sumSqK = sumSqK;
        m_Schedule.points = m_PointCount;
    }

    void flag(bool offGrid, bool late)
    {
        m_OffGrid[m_FlagNext] = offGrid;
        m_Late[m_FlagNext] = late;
        m_FlagNext = (m_FlagNext + 1) % m_OffGrid.size();
    }

    void follow(std::int64_t lo, std::int64_t hi)
    {
        const double period = m_Schedule.periodUs;
        const double mid = 0.5 * static_cast<double>(lo + hi);
        const double k = std::round((mid - m_Schedule.originUs) / period);
        const double grid = m_Schedule.originUs + k * period;
        // Before the arrival spread is known, a quarter interval either side of
        // the grid point counts; after, its 1st to 99th percentile and some
        // slack, never more than that quarter, so a device that moves to
        // another interval shows up off the grid however wide its spread was.
        const double quarter = std::min(period / 4, 2000.0);
        const bool known = m_WindowHiUs > m_WindowLoUs;
        const double windowLo = known ? std::max(m_WindowLoUs - 400, -quarter) : -quarter;
        const double windowHi = known ? std::min(m_WindowHiUs + 400, quarter) : quarter;
        const bool onGrid = static_cast<double>(hi) - grid >= windowLo && static_cast<double>(lo) - grid <= windowHi;
        const bool afterIdle = hi - m_Schedule.lastOnGridUs > 1'000'000;

        if (!onGrid)
        {
            ++m_Stats.offGrid;
            flag(true, false);
            // A state off the grid right after an idle stretch, twice: the
            // device's schedule has moved.
            if ((afterIdle && m_OffAfterIdle++ >= 1) || count_flags(m_OffGrid) >= 8)
            {
                m_OffAfterIdle = 0;
                unlock();
                return;
            }
            publish_steady();
            return;
        }
        m_OffAfterIdle = 0;
        ++m_Stats.onGrid;
        const bool late = m_Schedule.marginUs > 0 && static_cast<double>(lo) - grid >= m_Schedule.marginUs;
        m_Stats.late += late;
        flag(false, late);
        add_point({k, lo, hi});
        if (++m_SinceFraction >= 48)
        {
            m_SinceFraction = 0;
            correct_fraction();
        }
        refit();
        m_Schedule.lastOnGridUs = hi;
        if (++m_SinceMargin >= 16)
        {
            m_SinceMargin = 0;
            estimate_margin();
        }
        publish_steady();
    }

    // A fit to half or a third of the device's interval also puts every
    // arrival on its grid, but predicts states that never come. If the last
    // 48 arrivals all fell on the same one of every 2 (or 3) grid points, the
    // interval is that many times longer. A device that reports only on change
    // spreads its arrivals over all grid points, so this can't misfire on it.
    void correct_fraction()
    {
        if (m_PointCount < 48)
        {
            return;
        }
        for (const int factor : {2, 3})
        {
            const auto residue = [&](double k) { return static_cast<int>(((static_cast<long long>(k) % factor) + factor) % factor); };
            const int first = residue(m_Points[(m_PointNext - 1 + Points) % Points].k);
            bool same = true;
            for (int i = 1; i <= 48 && same; i++)
            {
                same = residue(m_Points[(m_PointNext - i + Points) % Points].k) == first;
            }
            if (!same)
            {
                continue;
            }
            // Keep the 48 arrivals, renumbered on the longer grid.
            std::array<Point, 48> keep;
            for (int i = 0; i < 48; i++)
            {
                keep[i] = m_Points[(m_PointNext - 48 + i + Points) % Points];
                keep[i].k = (keep[i].k - first) / factor;
            }
            m_Schedule.originUs += first * m_Schedule.periodUs;
            m_Schedule.periodUs *= factor;
            m_PointCount = m_PointNext = 0;
            for (const Point& point : keep)
            {
                add_point(point);
            }
            m_WindowLoUs = m_WindowHiUs = 0;
            m_Schedule.marginUs = 0;
            m_SinceMargin = Points;
            ++m_Stats.fractionFixes;
            return;
        }
    }

    // Steady: enough arrivals on the grid, few off it or late, and an arrival
    // spread well inside the interval.
    void publish_steady()
    {
        const bool offGrid = count_flags(m_OffGrid) > 4;
        const bool late = count_flags(m_Late) > 8;
        const bool spread = m_Stats.q95Us - m_Stats.q05Us > m_Schedule.periodUs / 2;
        m_Schedule.steady = m_Schedule.points >= 24 && m_Schedule.marginUs > 0 && !offGrid && !late && !spread;
        m_Stats.unsteadyOffGrid += offGrid;
        m_Stats.unsteadyLate += late;
        m_Stats.unsteadySpread += spread;
    }

    // How late after its grid point a state arrives. Each arrival is only
    // known to lie between two looks, so this finds the distribution that
    // best explains all of those intervals at once (Turnbull's estimator, on
    // 50 us bins) instead of taking each interval's middle, which would blur
    // a sharp arrival time across the gap between looks.
    void estimate_margin()
    {
        constexpr int bins = 100;
        constexpr double binUs = 50;
        const double first = -std::min(m_Schedule.periodUs / 2, 2000.0);
        const int count = std::min(m_PointCount, 128);
        std::array<std::array<int, 2>, 128> spans;
        const int start = (m_PointNext - count + Points) % Points;
        for (int i = 0; i < count; i++)
        {
            const Point& point = m_Points[(start + i) % Points];
            const double grid = m_Schedule.originUs + point.k * m_Schedule.periodUs;
            const double lo = static_cast<double>(point.lo) - grid, hi = static_cast<double>(point.hi) - grid;
            // Bins whose centers lie in (lo, hi]; a narrower interval keeps the bin holding hi.
            int b0 = static_cast<int>(std::ceil((lo - first) / binUs - 0.5));
            int b1 = static_cast<int>(std::floor((hi - first) / binUs - 0.5));
            if (b1 < b0)
            {
                b0 = b1 = static_cast<int>(std::floor((hi - first) / binUs));
            }
            spans[i] = {std::clamp(b0, 0, bins - 1), std::clamp(b1, 0, bins - 1)};
        }
        if (count < 16)
        {
            return;
        }
        std::array<double, bins> mass;
        mass.fill(1.0 / bins);
        for (int iteration = 0; iteration < 40; iteration++)
        {
            std::array<double, bins> next{};
            for (int i = 0; i < count; i++)
            {
                double total = 0;
                for (int b = spans[i][0]; b <= spans[i][1]; b++) total += mass[b];
                if (total <= 0) continue;
                for (int b = spans[i][0]; b <= spans[i][1]; b++) next[b] += mass[b] / total;
            }
            for (int b = 0; b < bins; b++) mass[b] = next[b] / count;
        }
        const auto quantile = [&](double q) {
            double sum = 0;
            for (int b = 0; b < bins; b++)
            {
                sum += mass[b];
                if (sum >= q) return first + (b + 1) * binUs;
            }
            return first + bins * binUs;
        };
        m_Schedule.marginUs = std::max(quantile(0.90), 50.0);
        m_WindowLoUs = quantile(0.01) - binUs;
        m_WindowHiUs = quantile(0.99);
        m_Stats.q05Us = quantile(0.05);
        m_Stats.q50Us = quantile(0.50);
        m_Stats.q95Us = quantile(0.95);
    }

    static constexpr int Points = 512;

    ReportSchedule m_Schedule;
    ReportScheduleStats m_Stats;
    std::int64_t m_LastSeenUs = 0, m_LastAcquireUs = 0;
    std::array<Observation, 64> m_Recent{};
    int m_RecentCount = 0, m_RecentNext = 0;
    std::array<Point, Points> m_Points{};
    int m_PointCount = 0, m_PointNext = 0, m_SinceMargin = 0, m_OffAfterIdle = 0, m_SinceFraction = 0;
    std::array<std::uint8_t, 32> m_OffGrid{}, m_Late{};
    std::size_t m_FlagNext = 0;
    double m_WindowLoUs = 0, m_WindowHiUs = 0;
};

} // namespace rmgk::input
