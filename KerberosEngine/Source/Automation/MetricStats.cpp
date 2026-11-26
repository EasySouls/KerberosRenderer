#include "Automation/MetricStats.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Kerberos::Automation {

namespace {

double Percentile(const std::vector<double>& sortedValues, const double percentile)
{
    if (sortedValues.empty())
        return 0.0;

    const double position = std::ceil(percentile / 100.0 * static_cast<double>(sortedValues.size())) - 1.0;
    const size_t index = static_cast<size_t>(std::clamp(position, 0.0,
                                                       static_cast<double>(sortedValues.size() - 1)));
    return sortedValues[index];
}

}

MetricStats ComputeMetricStats(std::vector<double>& values)
{
    std::erase_if(values, [](const double value) { return !std::isfinite(value); });

    MetricStats stats{};
    stats.Count = values.size();
    if (values.empty())
        return stats;

    std::ranges::sort(values);

    stats.Min = values.front();
    stats.Max = values.back();
    stats.Mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    stats.Median = Percentile(values, 50.0);
    stats.P95 = Percentile(values, 95.0);
    stats.P99 = Percentile(values, 99.0);

    if (values.size() > 1)
    {
        double squaredDifferenceSum = 0.0;
        for (const double value : values)
        {
            const double difference = value - stats.Mean;
            squaredDifferenceSum += difference * difference;
        }
        stats.StdDev = std::sqrt(squaredDifferenceSum / static_cast<double>(values.size() - 1));
    }

    return stats;
}

}
