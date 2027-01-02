#include "engine/core/Calc.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

// The methods and numbers for sin, cos, atan, exp and log are those of fdlibm:
//   Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//   Developed at SunPro, a Sun Microsystems, Inc. business.
//   Permission to use, copy, modify, and distribute this software is freely granted, provided that this notice is
//   preserved.
namespace orange::calc {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr double kNone = std::numeric_limits<double>::quiet_NaN();

// To the nearest whole number, for up to 2^51.
double nearest(double x) {
    constexpr double kShift = 6755399441055744.0;
    return (x + kShift) - kShift;
}

// x * 2^n
double times2(double x, int n) {
    if (n > -1000 && n < 1000) return x * std::bit_cast<double>(static_cast<std::uint64_t>(n + 1023) << 52);
    return std::ldexp(x, n);
}

// Two numbers that are added without rounding, for what needs more digits than one has.
struct Two {
    double high = 0, low = 0;
};
Two sum(double a, double b) {
    const double s = a + b, t = s - a;
    return {s, (a - (s - t)) + (b - t)};
}
Two sorted(double a, double b) {  // For |a| >= |b|.
    const double s = a + b;
    return {s, b - (s - a)};
}
Two product(double a, double b) {
    constexpr double kSplit = 134217729.0;
    const double p = a * b, ta = kSplit * a, tb = kSplit * b;
    const double ah = ta - (ta - a), bh = tb - (tb - b), al = a - ah, bl = b - bh;
    return {p, ((ah * bh - p) + ah * bl + al * bh) + al * bl};
}
Two operator+(Two a, Two b) {
    const Two s = sum(a.high, b.high);
    return sorted(s.high, s.low + a.low + b.low);
}
Two operator*(Two a, Two b) {
    const Two p = product(a.high, b.high);
    return sorted(p.high, p.low + (a.high * b.low + a.low * b.high));
}

// x = quarter * pi / 2 + the result, which is at most a little more than pi / 4.
Two quarters(double x, int& quarter) {
    constexpr double kPerQuarter = 6.36619772367581382433e-01;
    if (std::fabs(x) >= 2251799813685248.0) x = std::fmod(x, 6.283185307179586);  // No digits are left that would mean an angle.
    const double n = nearest(x * kPerQuarter);
    quarter = static_cast<int>(static_cast<std::int64_t>(n) & 3);
    if (std::fabs(n) < 1048576.0) {
        // Parts of pi / 2 with 33 digits, whose products with n are exact.
        double t = x - n * 1.57079632673412561417e+00, w = n * 6.07710050650619224932e-11;
        double high = t - w;
        if (std::fabs(high) < std::fabs(x) * 0x1p-16) {
            double r = t;
            w = n * 6.07710050630396597660e-11;
            t = r - w;
            w = n * 2.02226624879595063154e-21 - ((r - t) - w);
            high = t - w;
            if (std::fabs(high) < std::fabs(x) * 0x1p-49) {
                r = t;
                w = n * 2.02226624871116645580e-21;
                t = r - w;
                w = n * 8.47842766036889956997e-32 - ((r - t) - w);
                high = t - w;
            }
        }
        return {high, (t - high) - w};
    }
    const Two a = product(n, 1.5707963267948966), b = product(n, 6.123233995736766e-17);
    return (Two{x - a.high, 0} + Two{-a.low, 0}) + (Two{-b.high, -b.low} + Two{n * 1.4973849048591833e-33, 0});
}

double sinNear(Two a) {
    const double x = a.high, z = x * x, v = z * x;
    const double r = 8.33333333332248946124e-03 + z * (-1.98412698298579493134e-04 + z * (2.75573137070700676789e-06 + z * (-2.50507602534068634195e-08 + z * 1.58969099521155010221e-10)));
    return x - ((z * (0.5 * a.low - v * r) - a.low) - v * -1.66666666666666324348e-01);
}

double cosNear(Two a) {
    const double x = a.high, z = x * x, zz = z * z;
    const double r = z * (4.16666666666666019037e-02 + z * (-1.38888888888741095749e-03 + z * 2.48015872894767294178e-05)) + zz * zz * (-2.75573143513906633035e-07 + z * (2.08757232129817482790e-09 + z * -1.13596475577881948265e-11));
    const double half = 0.5 * z, w = 1 - half;
    return w + (((1 - w) - half) + (z * r - x * a.low));
}

constexpr double kLn2High = 6.93147180369123816490e-01, kLn2Low = 1.90821492927058770002e-10;

// x = the result * 2^power, with the result around 1.
double around1(double x, int& power) {
    int shift = 0;
    if (x < 0x1p-1022) x *= 0x1p54, shift = 54;
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(x);
    power = static_cast<int>(bits >> 52) - 1023 - shift;
    const double m = std::bit_cast<double>((bits & 0xFFFFFFFFFFFFFull) | 0x3FF0000000000000ull);  // 1 to 2
    if (m <= 1.4142135623730950) return m;
    ++power;
    return m * 0.5;
}

double logNear(double m, int k) {
    const double f = m - 1, s = f / (2 + f), z = s * s, w = z * z;
    const double a = w * (3.999999999940941908e-01 + w * (2.222219843214978396e-01 + w * 1.531383769920937332e-01));
    const double b = z * (6.666666666666735130e-01 + w * (2.857142874366239149e-01 + w * (1.818357216161805012e-01 + w * 1.479819860511658591e-01)));
    const double half = 0.5 * f * f;
    return k * kLn2High - ((half - (s * (half + (a + b)) + k * kLn2Low)) - f);
}

// With about 20 digits, for pow.
Two logLong(double x) {
    int k = 0;
    const double m = around1(x, k);
    // log(m) = 2 (s + s^3 / 3 + s^5 / 5 ...), s = (m - 1) / (m + 1)
    const double f = m - 1;
    const Two under = sum(m, 1);
    const double s0 = f / under.high;
    const Two back = product(s0, under.high);
    const Two s = sorted(s0, (((f - back.high) - back.low) - s0 * under.low) / under.high);
    const Two z = s * s;
    static constexpr double kParts[] = {0.14285714285714285, 0.1111111111111111, 0.09090909090909091, 0.07692307692307693, 0.06666666666666667, 0.058823529411764705, 0.05263157894736842, 0.047619047619047616, 0.043478260869565216};  // 1 / 7, 1 / 9 ...
    double rest = 0;
    for (int i = 8; i >= 0; --i) rest = rest * z.high + kParts[i];
    const Two inner = Two{0.3333333333333333, 1.850371707708594e-17} + z * (Two{0.2, -1.1102230246251566e-17} + Two{z.high * rest, 0});
    const Two log = s + s * (z * inner);
    return Two{k * kLn2High, 0} + Two{k * kLn2Low, 0} + Two{log.high * 2, log.low * 2};
}

double expLong(Two x) {
    if (x.high > 709.79) return kInfinity;
    if (x.high < -745.2) return 0;
    const double k = nearest(x.high * 1.44269504088896338700e+00);
    const Two r = (sum(x.high, -k * kLn2High) + Two{-k * kLn2Low, 0}) + Two{x.low, 0};
    const double t = r.high;
    static constexpr double kParts[] = {0.16666666666666666, 0.041666666666666664, 0.008333333333333333, 0.001388888888888889, 0.0001984126984126984, 2.48015873015873e-05, 2.7557319223985893e-06, 2.755731922398589e-07, 2.505210838544172e-08, 2.08767569878681e-09, 1.6059043836821613e-10, 1.1470745597729725e-11, 7.647163731819816e-13};  // 1 / 3!, 1 / 4! ...
    double rest = 0;
    for (int i = 12; i >= 0; --i) rest = rest * t + kParts[i];
    const Two square = r * r;
    const Two all = (Two{1, 0} + r) + (Two{square.high * 0.5, square.low * 0.5} + Two{t * t * t * rest, 0});
    return times2(all.high + all.low, static_cast<int>(k));
}

}  // namespace

double sin(double x) {
    if (std::fabs(x) < 0x1p-27) return x;
    if (!std::isfinite(x)) return kNone;
    int q = 0;
    const Two r = quarters(x, q);
    const double v = (q & 1) != 0 ? cosNear(r) : sinNear(r);
    return (q & 2) != 0 ? -v : v;
}

double cos(double x) {
    if (!std::isfinite(x)) return kNone;
    int q = 0;
    const Two r = quarters(x, q);
    const double v = (q & 1) != 0 ? sinNear(r) : cosNear(r);
    return q == 1 || q == 2 ? -v : v;
}

double tan(double x) {
    if (std::fabs(x) < 0x1p-27) return x;
    if (!std::isfinite(x)) return kNone;
    int q = 0;
    const Two r = quarters(x, q);
    return (q & 1) != 0 ? -cosNear(r) / sinNear(r) : sinNear(r) / cosNear(r);
}

double atan(double x) {
    static constexpr double kHigh[] = {4.63647609000806093515e-01, 7.85398163397448278999e-01, 9.82793723247329054082e-01, 1.57079632679489655800e+00};
    static constexpr double kLow[] = {2.26987774529616870924e-17, 3.06161699786838301793e-17, 1.39033110312309984516e-17, 6.12323399573676603587e-17};
    if (std::isnan(x)) return x;
    double a = std::fabs(x);
    if (a < 0x1p-27) return x;
    if (a > 0x1p66) return std::copysign(kHigh[3] + kLow[3], x);
    int id = -1;
    if (a >= 2.4375) id = 3, a = -1 / a;
    else if (a >= 1.1875) id = 2, a = (a - 1.5) / (1 + 1.5 * a);
    else if (a >= 0.6875) id = 1, a = (a - 1) / (a + 1);
    else if (a >= 0.4375) id = 0, a = (2 * a - 1) / (2 + a);
    const double z = a * a, w = z * z;
    const double s1 = z * (3.33333333333329318027e-01 + w * (1.42857142725034663711e-01 + w * (9.09088713343650656196e-02 + w * (6.66107313738753120669e-02 + w * (4.97687799461593236017e-02 + w * 1.62858201153657823623e-02)))));
    const double s2 = w * (-1.99999999998764832476e-01 + w * (-1.11111104054623557880e-01 + w * (-7.69187620504482999495e-02 + w * (-5.83357013379057348645e-02 + w * -3.65315727442169155270e-02))));
    const double v = id < 0 ? a - a * (s1 + s2) : kHigh[id] - ((a * (s1 + s2) - kLow[id]) - a);
    return std::copysign(v, x);
}

double atan2(double y, double x) {
    constexpr double kPi = 3.1415926535897931160e+00, kPiLow = 1.2246467991473531772e-16;
    if (std::isnan(x) || std::isnan(y)) return kNone;
    if (y == 0) return std::signbit(x) ? std::copysign(kPi, y) : y;
    if (x == 0) return std::copysign(kPi / 2, y);
    if (std::isinf(x)) return std::copysign(std::isinf(y) ? (x > 0 ? kPi / 4 : 3 * (kPi / 4)) : (x > 0 ? 0.0 : kPi), y);
    if (std::isinf(y)) return std::copysign(kPi / 2, y);
    const double v = atan(std::fabs(y / x));
    return std::copysign(x > 0 ? v : kPi - (v - kPiLow), y);
}

double asin(double x) { return std::fabs(x) <= 1 ? atan2(x, std::sqrt((1 - x) * (1 + x))) : kNone; }
double acos(double x) { return std::fabs(x) <= 1 ? atan2(std::sqrt((1 - x) * (1 + x)), x) : kNone; }

double exp(double x) {
    if (std::isnan(x)) return x;
    if (x > 709.782712893383973096) return kInfinity;
    if (x < -745.13321910194110842) return 0;
    const double k = nearest(x * 1.44269504088896338700e+00);
    const double high = x - k * kLn2High, low = k * kLn2Low, r = high - low, t = r * r;
    const double c = r - t * (1.66666666666666019037e-01 + t * (-2.77777777770155933842e-03 + t * (6.61375632143793436117e-05 + t * (-1.65339022054652515390e-06 + t * 4.13813679705723846039e-08))));
    return times2(1 - ((low - (r * c) / (2 - c)) - high), static_cast<int>(k));
}

double log(double x) {
    if (!(x > 0)) return x == 0 ? -kInfinity : kNone;
    if (std::isinf(x)) return x;
    int k = 0;
    const double m = around1(x, k);
    return logNear(m, k);
}

double log2(double x) {
    if (!(x > 0)) return x == 0 ? -kInfinity : kNone;
    if (std::isinf(x)) return x;
    int k = 0;
    const double m = around1(x, k);
    return k + logNear(m, 0) * 1.44269504088896338700e+00;
}

double log10(double x) {
    if (!(x > 0)) return x == 0 ? -kInfinity : kNone;
    if (std::isinf(x)) return x;
    int k = 0;
    double m = std::frexp(x, &k) * 2;
    --k;
    if (k < 0) m *= 0.5, ++k;
    return (k * 3.69423907715893078616e-13 + 4.34294481903251816668e-01 * log(m)) + k * 3.01029995663611771306e-01;
}

double pow(double x, double y) {
    if (y == 0 || x == 1) return 1;
    if (std::isnan(x) || std::isnan(y)) return kNone;
    if (y == 1) return x;
    if (y == 2) return x * x;
    const bool whole = std::floor(y) == y;
    const bool odd = whole && std::fabs(y) < 9007199254740992.0 && std::fmod(y, 2) != 0;
    const double a = std::fabs(x);
    if (std::isinf(y)) return a == 1 ? 1 : ((a > 1) == (y > 0) ? kInfinity : 0);
    const double sign = std::signbit(x) && odd ? -1.0 : 1.0;
    if (a == 0) return y > 0 ? sign * 0.0 : sign * kInfinity;
    if (std::isinf(a)) return y > 0 ? sign * kInfinity : sign * 0.0;
    if (x < 0 && !whole) return kNone;
    if (whole && y > 0 && y <= 8 && a > 1e-30 && a < 1e30) {
        Two all{a, 0};
        for (int i = 1; i < static_cast<int>(y); ++i) all = all * Two{a, 0};
        return sign * all.high;
    }
    const Two l = logLong(a);
    const double guess = l.high * y;
    if (guess > 710) return sign * kInfinity;
    if (guess < -746) return sign * 0.0;
    const Two p = product(l.high, y);
    return sign * expLong(sorted(p.high, p.low + l.low * y));
}

float pow(float x, float y) {
    if (x > 0 && std::isfinite(x) && std::isfinite(y)) return static_cast<float>(exp(static_cast<double>(y) * log(static_cast<double>(x))));
    return static_cast<float>(pow(static_cast<double>(x), static_cast<double>(y)));
}

double hypot(double x, double y) { return std::sqrt(x * x + y * y); }

}  // namespace orange::calc
