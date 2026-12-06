#include "mikrojs/matter_convert.h"

#include <doctest.h>

#include <cmath>

namespace {

    int32_t raw_of(MIKMatterConv conv, double value) {
        int32_t raw = -12345;
        REQUIRE(mik__matter_from_number(conv, value, &raw) == nullptr);
        return raw;
    }

    bool rejects(MIKMatterConv conv, double value) {
        int32_t raw = 0;
        return mik__matter_from_number(conv, value, &raw) != nullptr;
    }

}  // namespace

TEST_CASE("matter level maps 1-100 percent onto 1-254") {
    CHECK(raw_of(MIK_MATTER_CONV_LEVEL, 1) == 1);
    CHECK(raw_of(MIK_MATTER_CONV_LEVEL, 100) == 254);
    CHECK(raw_of(MIK_MATTER_CONV_LEVEL, 0.2) == 1);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_LEVEL, 1) == doctest::Approx(1));
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_LEVEL, 254) == doctest::Approx(100));
    CHECK(rejects(MIK_MATTER_CONV_LEVEL, 0));
    CHECK(rejects(MIK_MATTER_CONV_LEVEL, 100.5));
}

TEST_CASE("matter level reads back what was written, within one step") {
    for (int percent = 1; percent <= 100; percent++) {
        double back =
            mik__matter_to_number(MIK_MATTER_CONV_LEVEL, raw_of(MIK_MATTER_CONV_LEVEL, percent));
        CHECK(std::fabs(back - percent) < 99.0 / 253.0);
    }
}

TEST_CASE("matter color temperature is stored in mireds") {
    CHECK(raw_of(MIK_MATTER_CONV_KELVIN, 4000) == 250);
    CHECK(raw_of(MIK_MATTER_CONV_KELVIN, 2700) == 370);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_KELVIN, 250) == doctest::Approx(4000));
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_KELVIN, 0) == 0);
    CHECK(raw_of(MIK_MATTER_CONV_KELVIN, 1e6) == 1);
    CHECK(rejects(MIK_MATTER_CONV_KELVIN, 15));
}

TEST_CASE("matter hue wraps around the circle") {
    CHECK(raw_of(MIK_MATTER_CONV_HUE, 0) == 0);
    CHECK(raw_of(MIK_MATTER_CONV_HUE, 180) == 127);
    CHECK(raw_of(MIK_MATTER_CONV_HUE, 540) == 127);
    CHECK(raw_of(MIK_MATTER_CONV_HUE, -180) == 127);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_HUE, 127) == doctest::Approx(180));
}

TEST_CASE("matter lux is logarithmic, with 0 for too dark") {
    CHECK(raw_of(MIK_MATTER_CONV_LUX, 0) == 0);
    CHECK(raw_of(MIK_MATTER_CONV_LUX, 1) == 1);
    CHECK(raw_of(MIK_MATTER_CONV_LUX, 1000) == 30001);
    CHECK(raw_of(MIK_MATTER_CONV_LUX, 0.5) == 1);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_LUX, 0) == 0);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_LUX, 30001) == doctest::Approx(1000));
    CHECK(rejects(MIK_MATTER_CONV_LUX, -1));
}

TEST_CASE("matter window covering inverts percent open into percent closed") {
    CHECK(raw_of(MIK_MATTER_CONV_COVERING, 100) == 0);
    CHECK(raw_of(MIK_MATTER_CONV_COVERING, 0) == 10000);
    CHECK(raw_of(MIK_MATTER_CONV_COVERING, 25) == 7500);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_COVERING, 7500) == doctest::Approx(25));
}

TEST_CASE("matter scaled measurements") {
    CHECK(raw_of(MIK_MATTER_CONV_TEMPERATURE, 21.5) == 2150);
    CHECK(raw_of(MIK_MATTER_CONV_TEMPERATURE, -273.15) == -27315);
    CHECK(raw_of(MIK_MATTER_CONV_HUMIDITY, 55.25) == 5525);
    CHECK(raw_of(MIK_MATTER_CONV_PRESSURE, 1013.4) == 1013);
    CHECK(raw_of(MIK_MATTER_CONV_FLOW, 1.5) == 15);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_TEMPERATURE, 2150) == doctest::Approx(21.5));
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_FLOW, 15) == doctest::Approx(1.5));
    CHECK(rejects(MIK_MATTER_CONV_TEMPERATURE, 328));
    CHECK(rejects(MIK_MATTER_CONV_HUMIDITY, 101));
}

TEST_CASE("matter thermostat setpoints are hundredths of a degree") {
    CHECK(raw_of(MIK_MATTER_CONV_HEAT_SETPOINT, 21.5) == 2150);
    CHECK(raw_of(MIK_MATTER_CONV_COOL_SETPOINT, -5) == -500);
    CHECK(mik__matter_to_number(MIK_MATTER_CONV_HEAT_SETPOINT, 2150) == doctest::Approx(21.5));
    CHECK(rejects(MIK_MATTER_CONV_COOL_SETPOINT, 328));
}

TEST_CASE("matter thermostat limits") {
    MIKMatterSetpointLimits l{};
    const double heat[] = {5, 25}, cool[] = {20, 30};

    REQUIRE(mik__matter_setpoint_limits(nullptr, nullptr, &l) == nullptr);
    CHECK(l.heat_min == 0);
    CHECK(l.heat_max == 3000);
    CHECK(l.cool_min == 200);
    CHECK(l.cool_max == 3200);

    REQUIRE(mik__matter_setpoint_limits(heat, cool, &l) == nullptr);
    CHECK(l.heat_min == 500);
    CHECK(l.cool_max == 3000);

    /* One range alone puts the other 2 °C from it. */
    REQUIRE(mik__matter_setpoint_limits(heat, nullptr, &l) == nullptr);
    CHECK(l.cool_min == 700);
    CHECK(l.cool_max == 2700);
    REQUIRE(mik__matter_setpoint_limits(nullptr, cool, &l) == nullptr);
    CHECK(l.heat_min == 1800);
    CHECK(l.heat_max == 2800);

    const double tight[] = {7, 27}, close[] = {6.9, 27}, reversed[] = {25, 5};
    const double cold[] = {-274, 0}, nan[] = {NAN, 20};
    CHECK(mik__matter_setpoint_limits(heat, tight, &l) == nullptr);
    CHECK(mik__matter_setpoint_limits(heat, close, &l) != nullptr);
    CHECK(mik__matter_setpoint_limits(reversed, nullptr, &l) != nullptr);
    CHECK(mik__matter_setpoint_limits(cold, nullptr, &l) != nullptr);
    CHECK(mik__matter_setpoint_limits(nan, nullptr, &l) != nullptr);
}

TEST_CASE("matter conversions reject non-numbers") {
    CHECK(rejects(MIK_MATTER_CONV_LEVEL, NAN));
    CHECK(rejects(MIK_MATTER_CONV_HUE, INFINITY));
    CHECK(rejects(MIK_MATTER_CONV_BOOL, 1));
}

TEST_CASE("matter xy colors convert to hue and saturation") {
    int32_t hue = -1, sat = -1;
    /* sRGB primaries and the D65 white point, as CIE xy in 1/65536 units. */
    mik__matter_xy_to_hs(41942, 21626, &hue, &sat); /* red 0.640, 0.330 */
    CHECK((hue <= 1 || hue >= 253));
    CHECK(sat >= 252);
    mik__matter_xy_to_hs(19661, 39322, &hue, &sat); /* green 0.300, 0.600 */
    CHECK(std::abs(hue - 85) <= 1);
    CHECK(sat >= 252);
    mik__matter_xy_to_hs(9830, 3932, &hue, &sat); /* blue 0.150, 0.060 */
    CHECK(std::abs(hue - 169) <= 1);
    CHECK(sat >= 252);
    mik__matter_xy_to_hs(20493, 21561, &hue, &sat); /* white 0.3127, 0.3290 */
    CHECK(sat <= 2);
    mik__matter_xy_to_hs(20000, 0, &hue, &sat);
    CHECK(hue == 0);
    CHECK(sat == 0);
}
