#pragma once

/* Conversions between Matter attribute values and the numbers mikro/matter
 * takes and returns. No ESP-IDF or CHIP dependency, so host tests cover them. */

#include <cmath>
#include <cstdint>

/* How a state key converts between a Matter attribute and its JS value. */
enum MIKMatterConv : uint8_t {
    MIK_MATTER_CONV_BOOL,
    MIK_MATTER_CONV_OCCUPANCY,       /* bitmap8, bit 0 */
    MIK_MATTER_CONV_LEVEL,           /* 1-254 <-> percent */
    MIK_MATTER_CONV_KELVIN,          /* mireds <-> kelvin */
    MIK_MATTER_CONV_HUE,             /* 0-254 <-> degrees */
    MIK_MATTER_CONV_SATURATION,      /* 0-254 <-> percent */
    MIK_MATTER_CONV_COLOR_MODE,      /* 0 HS, 1 xy, 2 temperature */
    MIK_MATTER_CONV_TEMPERATURE,     /* nullable 0.01 °C */
    MIK_MATTER_CONV_HEAT_SETPOINT,   /* 0.01 °C */
    MIK_MATTER_CONV_COOL_SETPOINT,   /* 0.01 °C */
    MIK_MATTER_CONV_HUMIDITY,        /* nullable 0.01 % */
    MIK_MATTER_CONV_PRESSURE,        /* nullable 0.1 kPa = hPa */
    MIK_MATTER_CONV_LUX,             /* nullable 10000 log10(lux) + 1 */
    MIK_MATTER_CONV_FLOW,            /* nullable 0.1 m³/h */
    MIK_MATTER_CONV_AIR_QUALITY,     /* enum, 0 unknown */
    MIK_MATTER_CONV_FAN_MODE,        /* enum */
    MIK_MATTER_CONV_PERCENT,         /* 0-100 */
    MIK_MATTER_CONV_TARGET_PERCENT,  /* nullable 0-100 */
    MIK_MATTER_CONV_COVERING,        /* nullable percent100ths closed <-> percent open */
    MIK_MATTER_CONV_VALVE_OPEN,      /* nullable enum: 0 closed, 1 open, 2 moving */
    MIK_MATTER_CONV_VALVE_TARGET,    /* as above; null means no pending target */
    MIK_MATTER_CONV_THERMOSTAT_MODE, /* enum */
};

inline int32_t mik__matter_clamp(double v, int32_t lo, int32_t hi) {
    long r = lround(v);
    return static_cast<int32_t>(r < lo ? lo : r > hi ? hi : r);
}

/* A numeric attribute value as the number the app reads. */
inline double mik__matter_to_number(MIKMatterConv conv, int32_t raw) {
    double v = raw;
    switch (conv) {
        case MIK_MATTER_CONV_LEVEL:
            return 1 + (v - 1) * 99.0 / 253.0;
        case MIK_MATTER_CONV_KELVIN:
            return raw > 0 ? 1e6 / v : 0;
        case MIK_MATTER_CONV_HUE:
            return v * 360.0 / 254.0;
        case MIK_MATTER_CONV_SATURATION:
            return v * 100.0 / 254.0;
        case MIK_MATTER_CONV_TEMPERATURE:
        case MIK_MATTER_CONV_HEAT_SETPOINT:
        case MIK_MATTER_CONV_COOL_SETPOINT:
        case MIK_MATTER_CONV_HUMIDITY:
            return v / 100.0;
        case MIK_MATTER_CONV_LUX:
            /* 0 means too dark to measure. */
            return raw == 0 ? 0 : pow(10.0, (v - 1) / 10000.0);
        case MIK_MATTER_CONV_FLOW:
            return v / 10.0;
        case MIK_MATTER_CONV_COVERING:
            return 100.0 - v / 100.0;
        default:
            return v;
    }
}

/* Converts a number from the app to the attribute value. Returns nullptr, or
 * what the key accepts when `d` is outside it (NaN stands for a non-number). */
inline const char* mik__matter_from_number(MIKMatterConv conv, double d, int32_t* raw) {
    auto in = [d](double lo, double hi) { return std::isfinite(d) && d >= lo && d <= hi; };
    switch (conv) {
        case MIK_MATTER_CONV_LEVEL:
            if (!in(0, 100) || d <= 0)
                return "must be a number from 1 to 100";
            *raw = mik__matter_clamp(1 + (d - 1) * 253 / 99, 1, 254);
            return nullptr;
        case MIK_MATTER_CONV_KELVIN:
            if (!in(16, 1e6))
                return "must be a color temperature in kelvin";
            *raw = mik__matter_clamp(1e6 / d, 1, 65279);
            return nullptr;
        case MIK_MATTER_CONV_HUE:
            if (!in(-1e9, 1e9))
                return "must be a number of degrees";
            d = fmod(d, 360);
            if (d < 0)
                d += 360;
            *raw = mik__matter_clamp(d * 254 / 360, 0, 254);
            return nullptr;
        case MIK_MATTER_CONV_SATURATION:
            if (!in(0, 100))
                return "must be a number from 0 to 100";
            *raw = mik__matter_clamp(d * 254 / 100, 0, 254);
            return nullptr;
        case MIK_MATTER_CONV_PERCENT:
        case MIK_MATTER_CONV_TARGET_PERCENT:
            if (!in(0, 100))
                return "must be a number from 0 to 100";
            *raw = mik__matter_clamp(d, 0, 100);
            return nullptr;
        case MIK_MATTER_CONV_TEMPERATURE:
        /* The endpoint's own setpoint limits are checked on the raw value. */
        case MIK_MATTER_CONV_HEAT_SETPOINT:
        case MIK_MATTER_CONV_COOL_SETPOINT:
            if (!in(-273.15, 327.67))
                return "must be a temperature from -273 to 327 °C";
            *raw = mik__matter_clamp(d * 100, -27315, 32767);
            return nullptr;
        case MIK_MATTER_CONV_HUMIDITY:
            if (!in(0, 100))
                return "must be a number from 0 to 100";
            *raw = mik__matter_clamp(d * 100, 0, 10000);
            return nullptr;
        case MIK_MATTER_CONV_PRESSURE:
            if (!in(-32767, 32767))
                return "must be a pressure in hPa";
            *raw = mik__matter_clamp(d, -32767, 32767);
            return nullptr;
        case MIK_MATTER_CONV_LUX:
            if (!in(0, 3.5e6))
                return "must be a number of lux from 0";
            *raw = d <= 0 ? 0 : mik__matter_clamp(10000 * log10(d) + 1, 1, 0xFFFE);
            return nullptr;
        case MIK_MATTER_CONV_FLOW:
            if (!in(0, 6553.4))
                return "must be a flow in m³/h from 0 to 6553";
            *raw = mik__matter_clamp(d * 10, 0, 65534);
            return nullptr;
        case MIK_MATTER_CONV_COVERING:
            if (!in(0, 100))
                return "must be a number from 0 to 100";
            *raw = mik__matter_clamp((100 - d) * 100, 0, 10000);
            return nullptr;
        default:
            return "has an unsupported type";
    }
}

/* Thermostat setpoint limits in 0.01 °C. */
struct MIKMatterSetpointLimits {
    int16_t heat_min, heat_max, cool_min, cool_max;
};

/* Heating 0–30 °C (frost protection) and cooling 2–32 °C, wider than the
 * cluster's defaults. */
constexpr MIKMatterSetpointLimits kMikMatterDefaultLimits = {0, 3000, 200, 3200};

/* Fills *out from [min, max] ranges in °C, either nullptr when not given; a
 * missing range sits 2 °C (the cluster's deadband) from the other. Returns
 * nullptr, or why the ranges can't be used. */
inline const char* mik__matter_setpoint_limits(const double* heat, const double* cool,
                                               MIKMatterSetpointLimits* out) {
    if (!heat && !cool) {
        *out = kMikMatterDefaultLimits;
        return nullptr;
    }
    int32_t raw[4];
    for (int i = 0; i < 2; i++) {
        double h = heat ? heat[i] : cool[i] - 2, c = cool ? cool[i] : heat[i] + 2;
        auto in = [](double d) { return std::isfinite(d) && d >= -273.15 && d <= 327.67; };
        if (!in(h) || !in(c))
            return "must be temperatures from -273 to 327 °C";
        raw[i] = mik__matter_clamp(h * 100, -27315, 32767);
        raw[2 + i] = mik__matter_clamp(c * 100, -27315, 32767);
    }
    if (raw[0] > raw[1] || raw[2] > raw[3])
        return "must each be [min, max] with min no higher than max";
    if (raw[2] < raw[0] + 200 || raw[3] < raw[1] + 200)
        return "must keep cooling at least 2 °C above heating";
    *out = {static_cast<int16_t>(raw[0]), static_cast<int16_t>(raw[1]),
            static_cast<int16_t>(raw[2]), static_cast<int16_t>(raw[3])};
    return nullptr;
}

/* Converts a CIE xy color to hue and saturation (0-254) through linear sRGB. */
inline void mik__matter_xy_to_hs(int32_t x_raw, int32_t y_raw, int32_t* hue, int32_t* sat) {
    *hue = 0;
    *sat = 0;
    double x = x_raw / 65536.0, y = y_raw / 65536.0;
    if (y <= 0)
        return;
    double cx = x / y, cz = (1.0 - x - y) / y;
    double r = fmax(3.2406 * cx - 1.5372 - 0.4986 * cz, 0);
    double g = fmax(-0.9689 * cx + 1.8758 + 0.0415 * cz, 0);
    double b = fmax(0.0557 * cx - 0.2040 + 1.0570 * cz, 0);
    double max = fmax(r, fmax(g, b)), min = fmin(r, fmin(g, b));
    if (max <= 0)
        return;
    double delta = max - min, h = 0;
    if (delta > 0) {
        if (max == r) {
            h = fmod((g - b) / delta, 6);
        } else if (max == g) {
            h = (b - r) / delta + 2;
        } else {
            h = (r - g) / delta + 4;
        }
        h *= 60;
        if (h < 0)
            h += 360;
    }
    *hue = mik__matter_clamp(h * 254 / 360, 0, 254);
    *sat = mik__matter_clamp(delta / max * 254, 0, 254);
}
