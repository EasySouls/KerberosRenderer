#pragma once

#include <vector>

namespace Kerberos::Automation {

struct MetricStats
{
    size_t Count = 0;
    double Mean = 0.0;
    double Median = 0.0;
    double P95 = 0.0;
    double P99 = 0.0;
    double Min = 0.0;
    double Max = 0.0;
    double StdDev = 0.0;
};

/// Computes the summary statistics used by benchmark reports. 
/// Non-finite samples are ignored. The input vector is sorted in place.
MetricStats ComputeMetricStats(std::vector<double>& values);

}
