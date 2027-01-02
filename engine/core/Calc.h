#pragma once

// sin, pow and the like, with the same result to the last bit on every computer. Those of the system are all good, but
// each rounds a little differently: between Windows and Linux, between versions, and even by what the processor can do.
// A game that runs on two computers at once, or a recording of one, would drift apart. So everything that moves the
// world uses these. What only draws or sounds may use std::.
//
// sqrt, floor, fmod, round and plain arithmetic are exact by definition and need no replacement.
namespace orange::calc {

double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double exp(double x);
double log(double x);
double log2(double x);
double log10(double x);
double pow(double x, double y);
double hypot(double x, double y);

inline float sin(float x) { return static_cast<float>(sin(static_cast<double>(x))); }
inline float cos(float x) { return static_cast<float>(cos(static_cast<double>(x))); }
inline float tan(float x) { return static_cast<float>(tan(static_cast<double>(x))); }
inline float atan(float x) { return static_cast<float>(atan(static_cast<double>(x))); }
inline float atan2(float y, float x) { return static_cast<float>(atan2(static_cast<double>(y), static_cast<double>(x))); }
inline float asin(float x) { return static_cast<float>(asin(static_cast<double>(x))); }
inline float acos(float x) { return static_cast<float>(acos(static_cast<double>(x))); }
inline float exp(float x) { return static_cast<float>(exp(static_cast<double>(x))); }
inline float log(float x) { return static_cast<float>(log(static_cast<double>(x))); }
inline float log2(float x) { return static_cast<float>(log2(static_cast<double>(x))); }
inline float log10(float x) { return static_cast<float>(log10(static_cast<double>(x))); }
float pow(float x, float y);  // Much faster than the other one, which has to work with more digits than a double has.
inline float hypot(float x, float y) { return static_cast<float>(hypot(static_cast<double>(x), static_cast<double>(y))); }

}  // namespace orange::calc
