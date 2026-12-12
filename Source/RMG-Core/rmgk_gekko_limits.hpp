#ifndef RMGK_GEKKO_LIMITS_HPP
#define RMGK_GEKKO_LIMITS_HPP

// The largest prediction window a session can have. GekkoNet keeps window + 2
// states, so a load goes back at most window + 1 frames before its newest save.
inline constexpr int kGekkoMaxPredictionWindow = 10;

#endif // RMGK_GEKKO_LIMITS_HPP
