#include "core/FeatureFlags.h"

#if FASTBEE_ENABLE_CHASSIS
#include "robot/MotionChassis.h"
#include "MotionFeedback.h"
#include <algorithm>

namespace FastBee::Robot
{
namespace
{
constexpr double Pi = 3.14159265358979323846;

bool positive(float value)
{
    return std::isfinite(value) && value > 0;
}
} // namespace

float MotionChassis::rpmPerMps(const MotionLayout& l, uint8_t index)
{
    if (index >= l.count || index >= MotionMaxWheels || !positive(l.diameterM)) return 0;
    return static_cast<float>(60.0 * l.wheel[index].gearRatio / (Pi * l.diameterM));
}

bool MotionChassis::valid(const MotionLayout& l)
{
    if (!l.differential || (l.count != 2 && l.count != 4) ||
        !(l.diameterM >= 0.001f && l.diameterM <= 1) || !(l.trackM >= 0.001f && l.trackM <= 5) ||
        !(l.maxSpeedMps >= 0.001f && l.maxSpeedMps <= 10) || !positive(l.maxAccelMps2)) return false;
    uint8_t leftCount = 0;
    for (uint8_t i = 0; i < l.count; ++i)
    {
        const auto& w = l.wheel[i];
        const float scale = rpmPerMps(l, i);
        if (!validWheelBinding(l, i) || !positive(scale) || !positive(scale * l.maxSpeedMps) ||
            !positive(scale * l.maxAccelMps2)) return false;
        if (w.left) ++leftCount;
    }
    return leftCount == l.count / 2;
}

bool MotionChassis::split(const MotionLayout& l, float speedMps, float yawRadps, float (&rpm)[MotionMaxWheels])
{
    if (!valid(l) || !std::isfinite(speedMps) || !std::isfinite(yawRadps)) return false;
    const double turn = static_cast<double>(yawRadps) * l.trackM * 0.5;
    const double left = speedMps - turn;
    const double right = speedMps + turn;
    const double peak = std::max(std::abs(left), std::abs(right));
    double factor = peak > l.maxSpeedMps ? l.maxSpeedMps / peak : 1;
    // One scale factor preserves curvature even with unequal gear ratios or motor limits.
    double demand[MotionMaxWheels]{};
    for (uint8_t i = 0; i < l.count; ++i)
    {
        const auto& w = l.wheel[i];
        demand[i] = (w.left ? left : right) * rpmPerMps(l, i);
        if (std::abs(demand[i]) > w.maxRpm) factor = std::min(factor, w.maxRpm / std::abs(demand[i]));
    }
    for (uint8_t i = 0; i < MotionMaxWheels; ++i) rpm[i] = static_cast<float>(demand[i] * factor);
    return true;
}

bool MotionChassis::twist(const MotionLayout& l, const float (&rpm)[MotionMaxWheels], float& speedMps, float& yawRadps)
{
    if (!valid(l)) return false;
    double left = 0;
    double right = 0;
    for (uint8_t i = 0; i < l.count; ++i)
    {
        if (!std::isfinite(rpm[i])) return false;
        (l.wheel[i].left ? left : right) += static_cast<double>(rpm[i]) / rpmPerMps(l, i);
    }
    speedMps = static_cast<float>((right + left) / l.count);
    yawRadps = static_cast<float>(2 * (right - left) / (l.count * l.trackM));
    return std::isfinite(speedMps) && std::isfinite(yawRadps);
}

#if FASTBEE_ENABLE_ODOMETRY
namespace
{
bool sameGeometry(const MotionLayout& a, const MotionLayout& b)
{
    if (a.count != b.count || a.diameterM != b.diameterM || a.trackM != b.trackM) return false;
    for (uint8_t i = 0; i < a.count; ++i)
    {
        const auto& x = a.wheel[i];
        const auto& y = b.wheel[i];
        if (x.motorId != y.motorId || x.feedbackId != y.feedbackId || x.left != y.left ||
            x.driveSign != y.driveSign || x.feedbackSign != y.feedbackSign ||
            x.countsPerRev != y.countsPerRev || x.gearRatio != y.gearRatio) return false;
    }
    return true;
}

bool summarizeRuns(const MotionReference* runs, uint8_t count, double& correction, double& worst)
{
    if (!runs || count < 4 || count > 16) return false;
    double measured = 0;
    double reference = 0;
    uint8_t forward = 0;
    worst = 0;
    for (uint8_t i = 0; i < count; ++i)
    {
        const auto& r = runs[i];
        if (!std::isfinite(r.measured) || !std::isfinite(r.reference) || !r.measured || !r.reference ||
            (r.measured < 0) != (r.reference < 0)) return false;
        if (r.reference > 0) ++forward;
        measured += std::abs(r.measured);
        reference += std::abs(r.reference);
        worst = std::max(worst, std::abs(r.measured - r.reference));
    }
    if (forward < 2 || count - forward < 2) return false;
    correction = reference / measured;
    return std::isfinite(correction) && correction > 0;
}
} // namespace

bool MotionCalibration::estimate(const MotionLayout& layout, const MotionReference* straight, uint8_t straightCount,
                                 const MotionReference* turns, uint8_t turnCount, MotionCalibration& result)
{
    result = {};
    MotionCalibration candidate;
    double distanceScale, turnScale;
    if (!MotionChassis::valid(layout) ||
        !summarizeRuns(straight, straightCount, distanceScale, candidate.worstDistanceErrorM) ||
        !summarizeRuns(turns, turnCount, turnScale, candidate.worstTurnErrorRad)) return false;
    for (uint8_t i = 0; i < layout.count; ++i)
        if (!validFeedback(layout.wheel[i])) return false;
    // Turn angle is proportional to diameter / track. Fit both against the
    // original layout and preserve individual peak errors, including reversals.
    const double diameter = layout.diameterM * distanceScale;
    const double track = layout.trackM * distanceScale / turnScale;
    if (!(diameter > 0 && diameter <= 1 && track > 0 && track <= 5)) return false;
    MotionLayout revised = layout;
    revised.diameterM = static_cast<float>(diameter);
    revised.trackM = static_cast<float>(track);
    if (!MotionChassis::valid(revised)) return false;
    candidate.suggestedDiameterM = revised.diameterM;
    candidate.suggestedTrackM = revised.trackM;
    result = candidate;
    return true;
}

bool MotionCalibration::within(double distanceToleranceM, double turnToleranceRad) const
{
    return positive(suggestedDiameterM) && positive(suggestedTrackM) &&
           std::isfinite(distanceToleranceM) && std::isfinite(turnToleranceRad) &&
           worstDistanceErrorM >= 0 && worstDistanceErrorM <= distanceToleranceM &&
           worstTurnErrorRad >= 0 && worstTurnErrorRad <= turnToleranceRad;
}

void MotionOdometry::reset()
{
    *this = {};
}

void MotionOdometry::invalidate()
{
    gap_ = true;
    published_.valid = false;
}

bool MotionOdometry::update(const MotionLayout& l, const MotionSample (&samples)[MotionMaxWheels], uint32_t nowUs)
{
    const auto reject = [this]()
    {
        invalidate();
        return false;
    };
    const uint32_t stamp = samples[0].stampUs;
    const uint32_t elapsed = samples[0].elapsedUs;
    if (gap_ || !MotionChassis::valid(l) || nowUs - stamp >= MotionPeriodUs ||
        (current_.valid && (stamp - current_.stampUs != elapsed || !sameGeometry(layout_, l)))) return reject();
    if (!current_.valid) layout_ = l;
    double left = 0;
    double right = 0;
    for (uint8_t i = 0; i < l.count; ++i)
    {
        const auto& w = l.wheel[i];
        float rpm;
        if (!readMotorRpm(w, samples[i], stamp, elapsed, rpm)) return reject();
        const double turns = static_cast<double>(samples[i].delta) * w.feedbackSign /
                             (static_cast<double>(w.countsPerRev) * w.gearRatio);
        (w.left ? left : right) += turns * Pi * l.diameterM;
    }
    const double distance = (right + left) / l.count;
    const double angle = 2 * (right - left) / (l.count * l.trackM);
    // Integrate the constant-curvature arc, including the straight-line limit.
    const double half = angle * 0.5;
    const double chord = half == 0 ? distance : distance * std::sin(half) / half;
    current_.xM += chord * std::cos(current_.yawRad + half);
    current_.yM += chord * std::sin(current_.yawRad + half);
    current_.yawRad = std::remainder(current_.yawRad + angle, 2 * Pi);
    current_.distanceM += std::abs(distance);
    current_.signedDistanceM += distance;
    current_.turnRad += angle;
    current_.stampUs = stamp;
    current_.valid = true;
    distanceM_ += distance;
    turnRad_ += angle;
    elapsedUs_ += elapsed;
    if (++frames_ == 5)
    {
        current_.speedMps = static_cast<float>(distanceM_ * 1e6 / elapsedUs_);
        current_.yawRadps = static_cast<float>(turnRad_ * 1e6 / elapsedUs_);
        if (!std::isfinite(current_.speedMps) || !std::isfinite(current_.yawRadps)) return reject();
        published_ = current_;
        frames_ = 0;
        distanceM_ = turnRad_ = 0;
        elapsedUs_ = 0;
    }
    return true;
}
#endif
} // namespace FastBee::Robot
#endif
