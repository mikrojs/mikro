#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include <app/ConcreteClusterPath.h>
#include <app/InteractionModelEngine.h>
#include <app/clusters/air-quality-server/AirQualityCluster.h>
#include <app/clusters/boolean-state-server/BooleanStateCluster.h>
#include <app/clusters/fan-control-server/FanControlCluster.h>
#include <app/clusters/illuminance-measurement-server/IlluminanceMeasurementCluster.h>
#include <app/clusters/occupancy-sensor-server/OccupancySensingCluster.h>
#include <app/clusters/switch-server/CodegenIntegration.h>
#include <app/clusters/switch-server/SwitchCluster.h>
#include <app/clusters/temperature-measurement-server/TemperatureMeasurementCluster.h>
#include <app/clusters/valve-configuration-and-control-server/ValveConfigurationAndControlCluster.h>
#include <app/clusters/valve-configuration-and-control-server/valve-configuration-and-control-delegate.h>
#include <app/server-cluster/ServerClusterInterface.h>
#include <app/server/Server.h>
#include <clusters/flow_measurement/integration.h>
#include <clusters/pressure_measurement/integration.h>
#include <clusters/relative_humidity_measurement/integration.h>
#include <crypto/CHIPCryptoPAL.h>
#include <esp_matter.h>
#include <esp_matter_data_model_provider.h>
#include <esp_matter_providers.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/Span.h>
#include <platform/CommissionableDataProvider.h>
#include <platform/ESP32/ConfigurationManagerImpl.h>
#include <platform/ESP32/ESP32Config.h>
#include <platform/internal/GenericDeviceInstanceInfoProvider.ipp>
#include <setup_payload/OnboardingCodesUtil.h>
#include <setup_payload/SetupPayload.h>
#if CONFIG_ENABLE_CHIPOBLE
#include <platform/internal/BLEManager.h>

#include "host/ble_hs.h"
#endif

#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mikrojs/matter_convert.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/sys_codec.h"
#include "mikrojs/utils.h"
#include "mikrojs/value.h"
#include "mikrojs_esp32.h"
#include "nvs.h"
#include "sdkconfig.h"

/* Without it every device would pair with the SDK's shared test passcode. It is
 * a Kconfig choice member, which `select` cannot set. */
#if !CONFIG_CUSTOM_COMMISSIONABLE_DATA_PROVIDER
#error "mikro/matter needs CONFIG_CUSTOM_COMMISSIONABLE_DATA_PROVIDER=y"
#endif
/* The same for the provider that serves the app's vendor and product name. */
#if !CONFIG_CUSTOM_DEVICE_INSTANCE_INFO_PROVIDER
#error "mikro/matter needs CONFIG_CUSTOM_DEVICE_INSTANCE_INFO_PROVIDER=y"
#endif
#if !CONFIG_MIKROJS_WIFI
#error "mikro/matter needs CONFIG_MIKROJS_WIFI=y"
#endif

/* mikro/matter: each factory adds an endpoint to a process-global esp-matter
 * node. The stack cannot be stopped, so the node and the endpoint records
 * outlive a JS runtime. Callbacks from the Matter task run no JS: they set a
 * dirty bit or queue a message, which the JS thread consumes. */

/* esp-matter's own Switch cluster callbacks (data_model_provider/clusters/
 * switch_cluster). The generated generic_switch never installs them, so
 * without this the Switch server, and every switch event, is missing. */
void ESPMatterSwitchClusterServerInitCallback(chip::EndpointId endpoint);
void ESPMatterSwitchClusterServerShutdownCallback(chip::EndpointId endpoint,
                                                  chip::app::ClusterShutdownType shutdownType);

namespace clusters = chip::app::Clusters;
using esp_matter::endpoint_t;
using esp_matter::node_t;

/* The clusters the device types below use. Without its server code a
 * cluster still links, but does nothing. sdkconfig.matter turns the rest off. */
#if !defined(CONFIG_SUPPORT_IDENTIFY_CLUSTER) ||                        \
    !defined(CONFIG_SUPPORT_GROUPS_CLUSTER) ||                          \
    !defined(CONFIG_SUPPORT_SCENES_CLUSTER) ||                          \
    !defined(CONFIG_SUPPORT_ON_OFF_CLUSTER) ||                          \
    !defined(CONFIG_SUPPORT_LEVEL_CONTROL_CLUSTER) ||                   \
    !defined(CONFIG_SUPPORT_COLOR_CONTROL_CLUSTER) ||                   \
    !defined(CONFIG_SUPPORT_SWITCH_CLUSTER) ||                          \
    !defined(CONFIG_SUPPORT_BOOLEAN_STATE_CLUSTER) ||                   \
    !defined(CONFIG_SUPPORT_OCCUPANCY_SENSING_CLUSTER) ||               \
    !defined(CONFIG_SUPPORT_TEMPERATURE_MEASUREMENT_CLUSTER) ||         \
    !defined(CONFIG_SUPPORT_RELATIVE_HUMIDITY_MEASUREMENT_CLUSTER) ||   \
    !defined(CONFIG_SUPPORT_PRESSURE_MEASUREMENT_CLUSTER) ||            \
    !defined(CONFIG_SUPPORT_ILLUMINANCE_MEASUREMENT_CLUSTER) ||         \
    !defined(CONFIG_SUPPORT_FLOW_MEASUREMENT_CLUSTER) ||                \
    !defined(CONFIG_SUPPORT_AIR_QUALITY_CLUSTER) ||                     \
    !defined(CONFIG_SUPPORT_FAN_CONTROL_CLUSTER) ||                     \
    !defined(CONFIG_SUPPORT_WINDOW_COVERING_CLUSTER) ||                 \
    !defined(CONFIG_SUPPORT_VALVE_CONFIGURATION_AND_CONTROL_CLUSTER) || \
    !defined(CONFIG_SUPPORT_THERMOSTAT_CLUSTER)
#error "mikro/matter needs a cluster that CONFIG_SUPPORT_*_CLUSTER turned off"
#endif

namespace {

/* Numeric ids keep this file off the zap-generated id headers, which move
 * between CHIP releases. */
constexpr uint16_t kClOnOff = 0x0006;
constexpr uint16_t kClLevel = 0x0008;
constexpr uint16_t kClSwitch = 0x003B;
constexpr uint16_t kClBooleanState = 0x0045;
constexpr uint16_t kClAirQuality = 0x005B;
constexpr uint16_t kClValve = 0x0081;
constexpr uint16_t kClWindowCovering = 0x0102;
constexpr uint16_t kClThermostat = 0x0201;
constexpr uint16_t kClFan = 0x0202;
constexpr uint16_t kClColor = 0x0300;
constexpr uint16_t kClIlluminance = 0x0400;
constexpr uint16_t kClTemperature = 0x0402;
constexpr uint16_t kClPressure = 0x0403;
constexpr uint16_t kClFlow = 0x0404;
constexpr uint16_t kClHumidity = 0x0405;
constexpr uint16_t kClOccupancy = 0x0406;

constexpr uint16_t kAttrCurrentX = 0x0003;
constexpr uint16_t kAttrCurrentY = 0x0004;
constexpr uint16_t kAttrColorMode = 0x0008;
constexpr uint16_t kAttrEnhancedColorMode = 0x4001;

/* esp-matter's endpoint limit counts the root endpoint; dirty bits are a uint32_t. */
constexpr int kMaxEndpoints = CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT - 1 < 32
                                  ? CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT - 1
                                  : 32;
constexpr int kMaxKeys = 6;
/* esp_matter::start does the stack init on the calling task before handing
 * off to the Matter task. */
constexpr uint32_t kStartTaskStack = 8192;
/* A start that leaves less than this unused is reported on the console. */
constexpr unsigned kStartTaskStackLow = 1024;
/* How long decommission() waits for the restart before it reports a failure. */
constexpr int64_t kRestartWaitUs = 10 * 1000 * 1000;

/* How the device writes a key once the stack runs. */
enum MIKMatterWrite : uint8_t {
    WRITE_ATTR,        /* esp_matter::attribute::update */
    WRITE_COLOR_MODE,  /* ColorMode and EnhancedColorMode together */
    WRITE_CLUSTER,     /* the cluster object's own setter */
    WRITE_NONE,        /* only controllers set it */
};

enum MIKMatterKind : uint8_t { KIND_STATE, KIND_CONTROLLED, KIND_SWITCH, KIND_COUNT };
enum : int { START_IDLE, START_RUNNING, START_DONE, START_FAILED };
enum : uint8_t { MSG_STACK, MSG_IDENTIFY };
enum : int { PRESS_SHORT, PRESS_DOUBLE, PRESS_LONG };

struct MIKMatterRaw {
    bool null;
    int32_t v;
};

struct MIKMatterKey {
    const char* name;
    uint16_t cluster;
    uint16_t attribute;
    MIKMatterConv conv;
    MIKMatterWrite write;
    MIKMatterRaw initial; /* the value before the stack reports one */
};

class MIKMatterValveDelegate;

/* Process-global: one per endpoint, kept until the device restarts. */
struct MIKMatterRecord {
    uint16_t endpoint_id;
    uint8_t type;
    uint8_t pending; /* key bits set before start() finished; pushed once it has */
    /* A controller change that an update() read-back absorbed before consume
     * saw it: consume still owes onChange. */
    bool emit;
    MIKMatterRaw raw[kMaxKeys];
    MIKMatterValveDelegate* valve;
    MIKMatterSetpointLimits limits; /* Thermostat only */
};

using MIKMatterCreateFn = endpoint_t* (*)(node_t* node, MIKMatterRecord* rec, int index);

struct MIKMatterType {
    const char* name;
    MIKMatterKind kind;
    uint8_t key_count;
    const MIKMatterKey* keys;
    MIKMatterCreateFn create;
};

struct MIKMatterMsg {
    uint8_t kind;   /* MSG_* */
    uint8_t code;   /* stack event index, or 1/0 for identify start/stop */
    uint8_t index;  /* record index for MSG_IDENTIFY */
    uint8_t effect; /* kEffectNames index + 1 for MSG_IDENTIFY, 0 for none */
};

/* Identify effects a controller can ask for by name. */
constexpr const char* kEffectNames[] = {"blink", "breathe", "okay", "channel-change"};

node_t* s_node = nullptr;
MIKMatterRecord s_records[kMaxEndpoints];
/* Written on the JS thread before start(); read-only once the Matter task runs. */
int s_record_count = 0;
std::atomic<int> s_start_state{START_IDLE};
esp_err_t s_start_err = ESP_OK;
/* esp_matter::start returned ESP_OK, but the server it runs did not initialise. */
bool s_server_failed = false;
/* Set by the start task, reported by the JS thread once the start is done. */
CHIP_ERROR s_serial_err = CHIP_NO_ERROR;
unsigned s_start_stack_free = 0;
/* Set by the start task when an unpaired device pairs over the network only: it was on WiFi
 * already, or BLE did not start (s_ble_failed). */
bool s_ble_off = false;
bool s_ble_failed = false;
bool s_pushed = false;
std::atomic<uint32_t> s_dirty{0};
/* Never deleted: the Matter task may send at any time, even during runtime teardown. */
QueueHandle_t s_queue = nullptr;
TaskHandle_t s_js_task = nullptr;

void mik__matter_mark_dirty(int index) {
    if (index < 0 || index >= kMaxEndpoints) return;
    s_dirty.fetch_or(1u << index);
    MIK_Wake();
}

int mik__matter_index_of(uint16_t endpoint_id) {
    for (int i = 0; i < s_record_count; i++) {
        if (s_records[i].endpoint_id == endpoint_id) return i;
    }
    return -1;
}

/* Valve commands never reach the attribute callback; the delegate is the only notice. */
class MIKMatterValveDelegate : public clusters::ValveConfigurationAndControl::Delegate {
public:
    explicit MIKMatterValveDelegate(int index) : index_(index) {}

    chip::app::DataModel::Nullable<chip::Percent> HandleOpenValve(
        chip::app::DataModel::Nullable<chip::Percent> level) override {
        mik__matter_mark_dirty(index_);
        return level;
    }

    CHIP_ERROR HandleCloseValve() override {
        mik__matter_mark_dirty(index_);
        return CHIP_NO_ERROR;
    }

    void HandleRemainingDurationTick(uint32_t duration) override {}

private:
    int index_;
};

/* ── Device types ─────────────────────────────────────────────────── */

constexpr MIKMatterRaw kNull = {true, 0};

constexpr MIKMatterKey kKeyOn = {
    "on", kClOnOff, 0x0000, MIK_MATTER_CONV_BOOL, WRITE_ATTR, {false, 0}};
constexpr MIKMatterKey kKeyLevel = {
    "level", kClLevel, 0x0000, MIK_MATTER_CONV_LEVEL, WRITE_ATTR, {false, 254}};
constexpr MIKMatterKey kKeyColorTemperature = {
    "colorTemperature", kClColor, 0x0007, MIK_MATTER_CONV_KELVIN, WRITE_ATTR, {false, 250}};

constexpr MIKMatterKey kOnOffKeys[] = {kKeyOn};
constexpr MIKMatterKey kDimmableKeys[] = {kKeyOn, kKeyLevel};
constexpr MIKMatterKey kColorTemperatureKeys[] = {kKeyOn, kKeyLevel, kKeyColorTemperature};
constexpr MIKMatterKey kExtendedColorKeys[] = {
    kKeyOn,
    kKeyLevel,
    kKeyColorTemperature,
    {"hue", kClColor, 0x0000, MIK_MATTER_CONV_HUE, WRITE_ATTR, {false, 0}},
    {"saturation", kClColor, 0x0001, MIK_MATTER_CONV_SATURATION, WRITE_ATTR, {false, 0}},
    {"colorMode", kClColor, kAttrColorMode, MIK_MATTER_CONV_COLOR_MODE, WRITE_COLOR_MODE,
     {false, 2}},
};
constexpr MIKMatterKey kContactKeys[] = {
    {"contact", kClBooleanState, 0x0000, MIK_MATTER_CONV_BOOL, WRITE_CLUSTER, {false, 0}}};
constexpr MIKMatterKey kOccupancyKeys[] = {
    {"occupied", kClOccupancy, 0x0000, MIK_MATTER_CONV_OCCUPANCY, WRITE_CLUSTER, {false, 0}}};
constexpr MIKMatterKey kTemperatureKeys[] = {
    {"temperature", kClTemperature, 0x0000, MIK_MATTER_CONV_TEMPERATURE, WRITE_CLUSTER, kNull}};
constexpr MIKMatterKey kHumidityKeys[] = {
    {"humidity", kClHumidity, 0x0000, MIK_MATTER_CONV_HUMIDITY, WRITE_CLUSTER, kNull}};
constexpr MIKMatterKey kPressureKeys[] = {
    {"pressure", kClPressure, 0x0000, MIK_MATTER_CONV_PRESSURE, WRITE_CLUSTER, kNull}};
constexpr MIKMatterKey kLightKeys[] = {
    {"illuminance", kClIlluminance, 0x0000, MIK_MATTER_CONV_LUX, WRITE_CLUSTER, kNull}};
constexpr MIKMatterKey kFlowKeys[] = {
    {"flow", kClFlow, 0x0000, MIK_MATTER_CONV_FLOW, WRITE_CLUSTER, kNull}};
constexpr MIKMatterKey kAirQualityKeys[] = {
    {"airQuality", kClAirQuality, 0x0000, MIK_MATTER_CONV_AIR_QUALITY, WRITE_CLUSTER, {false, 0}}};
constexpr MIKMatterKey kFanKeys[] = {
    {"mode", kClFan, 0x0000, MIK_MATTER_CONV_FAN_MODE, WRITE_ATTR, {false, 0}},
    {"percent", kClFan, 0x0003, MIK_MATTER_CONV_PERCENT, WRITE_CLUSTER, {false, 0}},
    {"targetPercent", kClFan, 0x0002, MIK_MATTER_CONV_TARGET_PERCENT, WRITE_ATTR, {false, 0}},
};
constexpr MIKMatterKey kWindowCoveringKeys[] = {
    {"position", kClWindowCovering, 0x000E, MIK_MATTER_CONV_COVERING, WRITE_ATTR, kNull},
    {"target", kClWindowCovering, 0x000B, MIK_MATTER_CONV_COVERING, WRITE_ATTR, kNull},
};
constexpr MIKMatterKey kValveKeys[] = {
    {"open", kClValve, 0x0004, MIK_MATTER_CONV_VALVE_OPEN, WRITE_CLUSTER, {false, 0}},
    {"targetOpen", kClValve, 0x0005, MIK_MATTER_CONV_VALVE_TARGET, WRITE_NONE, kNull},
};
constexpr MIKMatterKey kThermostatKeys[] = {
    {"temperature", kClThermostat, 0x0000, MIK_MATTER_CONV_TEMPERATURE, WRITE_ATTR, kNull},
    {"heatingSetpoint", kClThermostat, 0x0012, MIK_MATTER_CONV_HEAT_SETPOINT, WRITE_ATTR,
     {false, 2000}},
    {"coolingSetpoint", kClThermostat, 0x0011, MIK_MATTER_CONV_COOL_SETPOINT, WRITE_ATTR,
     {false, 2600}},
    {"mode", kClThermostat, 0x001C, MIK_MATTER_CONV_THERMOSTAT_MODE, WRITE_ATTR, {false, 0}},
};

#define MIK__MATTER_CREATE(type_ns, cfg)                                                      \
    esp_matter::endpoint::type_ns::create(node, &cfg, esp_matter::ENDPOINT_FLAG_NONE, nullptr)

/* The generated configs default the start-up and on-level attributes to 0,
 * where legacy used null: every "On" then lands at minimum brightness and a
 * reboot forces the light off. Null restores the previous values instead. */
#define MIK__MATTER_RESTORE_ON_OFF(c) c.on_off_lighting.start_up_on_off = nullptr
#define MIK__MATTER_RESTORE_LEVEL(c)                             \
    do {                                                         \
        c.level_control.current_level = 254;                     \
        c.level_control.on_level = nullptr;                      \
        c.level_control_lighting.start_up_current_level = nullptr; \
    } while (0)

endpoint_t* mik__matter_create_on_off_light(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::on_off_light::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    return MIK__MATTER_CREATE(on_off_light, c);
}

endpoint_t* mik__matter_create_dimmable_light(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::dimmable_light::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    MIK__MATTER_RESTORE_LEVEL(c);
    return MIK__MATTER_CREATE(dimmable_light, c);
}

endpoint_t* mik__matter_create_color_temperature_light(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::color_temperature_light::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    MIK__MATTER_RESTORE_LEVEL(c);
    c.color_control_color_temperature.start_up_color_temperature_mireds = nullptr;
    /* The default mode is xy, which this device type does not have. */
    c.color_control.color_mode = 2;
    c.color_control.enhanced_color_mode = 2;
    return MIK__MATTER_CREATE(color_temperature_light, c);
}

endpoint_t* mik__matter_create_extended_color_light(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::extended_color_light::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    MIK__MATTER_RESTORE_LEVEL(c);
    c.color_control_color_temperature.start_up_color_temperature_mireds = nullptr;
    c.color_control.color_mode = 2;
    c.color_control.enhanced_color_mode = 2;
    endpoint_t* ep = MIK__MATTER_CREATE(extended_color_light, c);
    if (!ep) return nullptr;
    /* The device type mandates only xy; controllers that pick colors by hue need HS. */
    esp_matter::cluster::color_control::feature::hue_saturation::config_t hs;
    esp_matter::cluster::color_control::feature::hue_saturation::add(
        esp_matter::cluster::get(ep, kClColor), &hs);
    return ep;
}

endpoint_t* mik__matter_create_on_off_plug(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::on_off_plug_in_unit::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    return MIK__MATTER_CREATE(on_off_plug_in_unit, c);
}

endpoint_t* mik__matter_create_dimmable_plug(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::dimmable_plug_in_unit::config_t c;
    MIK__MATTER_RESTORE_ON_OFF(c);
    MIK__MATTER_RESTORE_LEVEL(c);
    return MIK__MATTER_CREATE(dimmable_plug_in_unit, c);
}

endpoint_t* mik__matter_create_generic_switch(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::generic_switch::config_t c;
    /* Momentary with release, long press and multi-press up to a double press. */
    c.switch_cluster.feature_flags = 0x2 | 0x4 | 0x8 | 0x10;
    c.switch_cluster.features.momentary_switch_multi_press.multi_press_max = 2;
    endpoint_t* ep = MIK__MATTER_CREATE(generic_switch, c);
    if (!ep) return nullptr;
    esp_matter::cluster::set_init_and_shutdown_callbacks(
        esp_matter::cluster::get(ep, kClSwitch), ESPMatterSwitchClusterServerInitCallback,
        ESPMatterSwitchClusterServerShutdownCallback);
    return ep;
}

endpoint_t* mik__matter_create_contact_sensor(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::contact_sensor::config_t c;
    return MIK__MATTER_CREATE(contact_sensor, c);
}

endpoint_t* mik__matter_create_occupancy_sensor(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::occupancy_sensor::config_t c;
    /* A sensing feature is required; PIR is the common DIY sensor. */
    c.occupancy_sensing.feature_flags = 0x2;
    c.occupancy_sensing.occupancy_sensor_type = 0;
    c.occupancy_sensing.occupancy_sensor_type_bitmap = 0x1;
    return MIK__MATTER_CREATE(occupancy_sensor, c);
}

/* The measurement clusters abort at start() unless max > min, and the
 * defaults are 0/0: leave the range unknown instead. */
#define MIK__MATTER_SENSOR(fn, type_ns, cluster_field)                   \
    endpoint_t* fn(node_t* node, MIKMatterRecord*, int) {                \
        esp_matter::endpoint::type_ns::config_t c;                       \
        c.cluster_field.measured_value = nullptr;                        \
        c.cluster_field.min_measured_value = nullptr;                    \
        c.cluster_field.max_measured_value = nullptr;                    \
        return MIK__MATTER_CREATE(type_ns, c);                           \
    }

MIK__MATTER_SENSOR(mik__matter_create_temperature_sensor, temperature_sensor,
                   temperature_measurement)
MIK__MATTER_SENSOR(mik__matter_create_humidity_sensor, humidity_sensor,
                   relative_humidity_measurement)
MIK__MATTER_SENSOR(mik__matter_create_pressure_sensor, pressure_sensor, pressure_measurement)
MIK__MATTER_SENSOR(mik__matter_create_light_sensor, light_sensor, illuminance_measurement)
MIK__MATTER_SENSOR(mik__matter_create_flow_sensor, flow_sensor, flow_measurement)

endpoint_t* mik__matter_create_air_quality_sensor(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::air_quality_sensor::config_t c;
    endpoint_t* ep = MIK__MATTER_CREATE(air_quality_sensor, c);
    if (!ep) return nullptr;
    /* Without these features the cluster rejects every level but good and poor. */
    esp_matter::cluster_t* cl = esp_matter::cluster::get(ep, kClAirQuality);
    esp_matter::cluster::air_quality::feature::fair::add(cl);
    esp_matter::cluster::air_quality::feature::moderate::add(cl);
    esp_matter::cluster::air_quality::feature::very_poor::add(cl);
    esp_matter::cluster::air_quality::feature::extremely_poor::add(cl);
    return ep;
}

endpoint_t* mik__matter_create_fan(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::fan::config_t c;
    c.fan_control.fan_mode_sequence = 2; /* off, low, medium, high, auto */
    endpoint_t* ep = MIK__MATTER_CREATE(fan, c);
    if (!ep) return nullptr;
    esp_matter::cluster::fan_control::feature::fan_auto::add(esp_matter::cluster::get(ep, kClFan));
    return ep;
}

endpoint_t* mik__matter_create_window_covering(node_t* node, MIKMatterRecord*, int) {
    esp_matter::endpoint::window_covering::config_t c;
    /* Lift with position awareness: the percent attributes need both. */
    c.window_covering.feature_flags = 0x1 | 0x4;
    return MIK__MATTER_CREATE(window_covering, c);
}

endpoint_t* mik__matter_create_water_valve(node_t* node, MIKMatterRecord* rec, int index) {
    rec->valve = new (std::nothrow) MIKMatterValveDelegate(index);
    if (!rec->valve) return nullptr;
    esp_matter::endpoint::water_valve::config_t c;
    /* The default closes the valve one second after every open. */
    c.valve_configuration_and_control.open_duration = nullptr;
    c.valve_configuration_and_control.default_open_duration = nullptr;
    c.valve_configuration_and_control.delegate =
        static_cast<clusters::ValveConfigurationAndControl::Delegate*>(rec->valve);
    return MIK__MATTER_CREATE(water_valve, c);
}

endpoint_t* mik__matter_create_thermostat(node_t* node, MIKMatterRecord* rec, int) {
    static_assert(kThermostatKeys[1].conv == MIK_MATTER_CONV_HEAT_SETPOINT &&
                  kThermostatKeys[2].conv == MIK_MATTER_CONV_COOL_SETPOINT);
    const MIKMatterSetpointLimits& l = rec->limits;
    /* The default setpoints may sit outside the app's limits. */
    MIKMatterRaw& heat = rec->raw[1];
    MIKMatterRaw& cool = rec->raw[2];
    heat.v = heat.v < l.heat_min ? l.heat_min : heat.v > l.heat_max ? l.heat_max : heat.v;
    cool.v = cool.v < l.cool_min ? l.cool_min : cool.v > l.cool_max ? l.cool_max : cool.v;
    esp_matter::endpoint::thermostat::config_t c;
    c.thermostat.feature_flags = 0x1 | 0x2 | 0x20; /* heating, cooling, auto */
    c.thermostat.control_sequence_of_operation = 4; /* cooling and heating */
    c.thermostat.system_mode = 0;
    c.thermostat.local_temperature = nullptr;
    auto& fh = c.thermostat.features.heating;
    auto& fc = c.thermostat.features.cooling;
    fh.occupied_heating_setpoint = fh.unoccupied_heating_setpoint = static_cast<int16_t>(heat.v);
    fc.occupied_cooling_setpoint = fc.unoccupied_cooling_setpoint = static_cast<int16_t>(cool.v);
    endpoint_t* ep = MIK__MATTER_CREATE(thermostat, c);
    if (!ep) return nullptr;
    /* The cluster rejects controller writes outside these. */
    namespace attr = esp_matter::cluster::thermostat::attribute;
    esp_matter::cluster_t* cl = esp_matter::cluster::get(ep, kClThermostat);
    attr::create_abs_min_heat_setpoint_limit(cl, l.heat_min);
    attr::create_abs_max_heat_setpoint_limit(cl, l.heat_max);
    attr::create_abs_min_cool_setpoint_limit(cl, l.cool_min);
    attr::create_abs_max_cool_setpoint_limit(cl, l.cool_max);
    return ep;
}

#define MIK__MATTER_TYPE(name, kind, keys, create) {name, kind, countof(keys), keys, create}

/* Factory export order; the index is the factory's magic. */
constexpr MIKMatterType kTypes[] = {
    MIK__MATTER_TYPE("OnOffLight", KIND_CONTROLLED, kOnOffKeys, mik__matter_create_on_off_light),
    MIK__MATTER_TYPE("DimmableLight", KIND_CONTROLLED, kDimmableKeys,
                     mik__matter_create_dimmable_light),
    MIK__MATTER_TYPE("ColorTemperatureLight", KIND_CONTROLLED, kColorTemperatureKeys,
                     mik__matter_create_color_temperature_light),
    MIK__MATTER_TYPE("ExtendedColorLight", KIND_CONTROLLED, kExtendedColorKeys,
                     mik__matter_create_extended_color_light),
    MIK__MATTER_TYPE("OnOffPlug", KIND_CONTROLLED, kOnOffKeys, mik__matter_create_on_off_plug),
    MIK__MATTER_TYPE("DimmablePlug", KIND_CONTROLLED, kDimmableKeys,
                     mik__matter_create_dimmable_plug),
    {"GenericSwitch", KIND_SWITCH, 0, nullptr, mik__matter_create_generic_switch},
    MIK__MATTER_TYPE("ContactSensor", KIND_STATE, kContactKeys, mik__matter_create_contact_sensor),
    MIK__MATTER_TYPE("OccupancySensor", KIND_STATE, kOccupancyKeys,
                     mik__matter_create_occupancy_sensor),
    MIK__MATTER_TYPE("TemperatureSensor", KIND_STATE, kTemperatureKeys,
                     mik__matter_create_temperature_sensor),
    MIK__MATTER_TYPE("HumiditySensor", KIND_STATE, kHumidityKeys,
                     mik__matter_create_humidity_sensor),
    MIK__MATTER_TYPE("PressureSensor", KIND_STATE, kPressureKeys,
                     mik__matter_create_pressure_sensor),
    MIK__MATTER_TYPE("LightSensor", KIND_STATE, kLightKeys, mik__matter_create_light_sensor),
    MIK__MATTER_TYPE("FlowSensor", KIND_STATE, kFlowKeys, mik__matter_create_flow_sensor),
    MIK__MATTER_TYPE("AirQualitySensor", KIND_STATE, kAirQualityKeys,
                     mik__matter_create_air_quality_sensor),
    MIK__MATTER_TYPE("Fan", KIND_CONTROLLED, kFanKeys, mik__matter_create_fan),
    MIK__MATTER_TYPE("WindowCovering", KIND_CONTROLLED, kWindowCoveringKeys,
                     mik__matter_create_window_covering),
    MIK__MATTER_TYPE("WaterValve", KIND_CONTROLLED, kValveKeys, mik__matter_create_water_valve),
    MIK__MATTER_TYPE("Thermostat", KIND_CONTROLLED, kThermostatKeys,
                     mik__matter_create_thermostat),
};

int mik__matter_key_index(const MIKMatterType* type, const char* name) {
    for (int k = 0; k < type->key_count; k++) {
        if (strcmp(type->keys[k].name, name) == 0) return k;
    }
    return -1;
}

/* ── Value conversion ─────────────────────────────────────────────── */

const char* const kAirQualities[] = {"good", "fair", "moderate", "poor", "very-poor",
                                     "extremely-poor"};
/* Indexed by the Matter enum; on is high and smart is auto. */
const char* const kFanModes[] = {"off", "low", "medium", "high", "high", "auto", "auto"};
/* Indexed by the Matter enum: 2 is unused, and the special modes map to the closest. */
const char* const kThermostatModes[] = {"off", "auto", "off", "cool", "heat",
                                        "heat", "cool", "off", "cool", "off"};

MIKMatterRaw mik__matter_raw_of(const esp_matter_attr_val_t& a) {
    switch (a.type) {
        case ESP_MATTER_VAL_TYPE_BOOLEAN:
            return {false, a.val.b ? 1 : 0};
        case ESP_MATTER_VAL_TYPE_UINT8:
        case ESP_MATTER_VAL_TYPE_ENUM8:
        case ESP_MATTER_VAL_TYPE_BITMAP8:
            return {false, a.val.u8};
        case ESP_MATTER_VAL_TYPE_NULLABLE_UINT8:
        case ESP_MATTER_VAL_TYPE_NULLABLE_ENUM8:
        case ESP_MATTER_VAL_TYPE_NULLABLE_BITMAP8: {
            nullable<uint8_t> n(a.val.u8);
            return {n.is_null(), n.value_or(0)};
        }
        case ESP_MATTER_VAL_TYPE_INT16:
            return {false, a.val.i16};
        case ESP_MATTER_VAL_TYPE_NULLABLE_INT16: {
            nullable<int16_t> n(a.val.i16);
            return {n.is_null(), n.value_or(0)};
        }
        case ESP_MATTER_VAL_TYPE_UINT16:
            return {false, a.val.u16};
        case ESP_MATTER_VAL_TYPE_NULLABLE_UINT16: {
            nullable<uint16_t> n(a.val.u16);
            return {n.is_null(), n.value_or(0)};
        }
        default:
            return kNull;
    }
}

esp_matter_attr_val_t mik__matter_attr_val(MIKMatterConv conv, MIKMatterRaw r) {
    switch (conv) {
        case MIK_MATTER_CONV_BOOL:
            return esp_matter_bool(r.v != 0);
        case MIK_MATTER_CONV_OCCUPANCY:
            return esp_matter_bitmap8(static_cast<uint8_t>(r.v));
        case MIK_MATTER_CONV_LEVEL:
        case MIK_MATTER_CONV_TARGET_PERCENT:
            return esp_matter_nullable_uint8(r.null ? nullable<uint8_t>()
                                                    : nullable<uint8_t>(static_cast<uint8_t>(r.v)));
        case MIK_MATTER_CONV_KELVIN:
            return esp_matter_uint16(static_cast<uint16_t>(r.v));
        case MIK_MATTER_CONV_HUE:
        case MIK_MATTER_CONV_SATURATION:
        case MIK_MATTER_CONV_PERCENT:
            return esp_matter_uint8(static_cast<uint8_t>(r.v));
        case MIK_MATTER_CONV_COLOR_MODE:
        case MIK_MATTER_CONV_AIR_QUALITY:
        case MIK_MATTER_CONV_FAN_MODE:
        case MIK_MATTER_CONV_THERMOSTAT_MODE:
            return esp_matter_enum8(static_cast<uint8_t>(r.v));
        case MIK_MATTER_CONV_TEMPERATURE:
        case MIK_MATTER_CONV_PRESSURE:
            return esp_matter_nullable_int16(r.null ? nullable<int16_t>()
                                                    : nullable<int16_t>(static_cast<int16_t>(r.v)));
        case MIK_MATTER_CONV_HEAT_SETPOINT:
        case MIK_MATTER_CONV_COOL_SETPOINT:
            return esp_matter_int16(static_cast<int16_t>(r.v));
        case MIK_MATTER_CONV_HUMIDITY:
        case MIK_MATTER_CONV_LUX:
        case MIK_MATTER_CONV_FLOW:
        case MIK_MATTER_CONV_COVERING:
            return esp_matter_nullable_uint16(
                r.null ? nullable<uint16_t>() : nullable<uint16_t>(static_cast<uint16_t>(r.v)));
        case MIK_MATTER_CONV_VALVE_OPEN:
        case MIK_MATTER_CONV_VALVE_TARGET:
            return esp_matter_nullable_enum8(r.null ? nullable<uint8_t>()
                                                    : nullable<uint8_t>(static_cast<uint8_t>(r.v)));
    }
    return esp_matter_bool(false);
}

JSValue mik__matter_js_value(JSContext* ctx, MIKMatterConv conv, MIKMatterRaw r) {
    switch (conv) {
        case MIK_MATTER_CONV_BOOL:
            return JS_NewBool(ctx, !r.null && r.v != 0);
        case MIK_MATTER_CONV_OCCUPANCY:
            return JS_NewBool(ctx, !r.null && (r.v & 1));
        case MIK_MATTER_CONV_VALVE_OPEN:
        case MIK_MATTER_CONV_VALVE_TARGET:
            return JS_NewBool(ctx, !r.null && r.v == 1);
        default:
            break;
    }
    if (r.null) return JS_UNDEFINED;
    switch (conv) {
        case MIK_MATTER_CONV_COLOR_MODE:
            return JS_NewString(ctx, r.v == 2 ? "temperature" : "color");
        case MIK_MATTER_CONV_AIR_QUALITY:
            return r.v >= 1 && r.v <= 6 ? JS_NewString(ctx, kAirQualities[r.v - 1]) : JS_UNDEFINED;
        case MIK_MATTER_CONV_FAN_MODE:
            return JS_NewString(ctx, r.v >= 0 && r.v <= 6 ? kFanModes[r.v] : "off");
        case MIK_MATTER_CONV_THERMOSTAT_MODE:
            return JS_NewString(ctx, r.v >= 0 && r.v <= 9 ? kThermostatModes[r.v] : "off");
        default:
            return JS_NewFloat64(ctx, mik__matter_to_number(conv, r.v));
    }
}

/* Converts a JS value to the key's raw value. On failure returns false with
 * *why describing the accepted values. */
bool mik__matter_parse_value(JSContext* ctx, MIKMatterConv conv, JSValueConst v, MIKMatterRaw* out,
                             const char** why) {
    switch (conv) {
        case MIK_MATTER_CONV_BOOL:
        case MIK_MATTER_CONV_OCCUPANCY:
        case MIK_MATTER_CONV_VALVE_OPEN:
        case MIK_MATTER_CONV_VALVE_TARGET:
            *why = "must be true or false";
            if (!JS_IsBool(v)) return false;
            *out = {false, JS_ToBool(ctx, v) ? 1 : 0};
            return true;
        case MIK_MATTER_CONV_COLOR_MODE:
        case MIK_MATTER_CONV_AIR_QUALITY:
        case MIK_MATTER_CONV_FAN_MODE:
        case MIK_MATTER_CONV_THERMOSTAT_MODE: {
            static const char* const kColorModes[] = {"color", "temperature"};
            static const int32_t kColorModeRaw[] = {0, 2};
            static const int32_t kFanModeRaw[] = {0, 1, 2, 3, 5};
            static const char* const kFanModeNames[] = {"off", "low", "medium", "high", "auto"};
            static const char* const kThermostatNames[] = {"off", "heat", "cool", "auto"};
            static const int32_t kThermostatRaw[] = {0, 4, 3, 1};
            const char* const* names;
            const int32_t* raws = nullptr;
            int count;
            if (conv == MIK_MATTER_CONV_COLOR_MODE) {
                *why = "must be 'color' or 'temperature'";
                names = kColorModes, raws = kColorModeRaw, count = 2;
            } else if (conv == MIK_MATTER_CONV_AIR_QUALITY) {
                if (JS_IsUndefined(v)) {
                    *out = {false, 0};
                    return true;
                }
                *why = "must be good, fair, moderate, poor, very-poor or extremely-poor";
                names = kAirQualities, count = 6;
            } else if (conv == MIK_MATTER_CONV_FAN_MODE) {
                *why = "must be off, low, medium, high or auto";
                names = kFanModeNames, raws = kFanModeRaw, count = 5;
            } else {
                *why = "must be off, heat, cool or auto";
                names = kThermostatNames, raws = kThermostatRaw, count = 4;
            }
            if (!JS_IsString(v)) return false;
            const char* s = JS_ToCString(ctx, v);
            if (!s) return false;
            int found = -1;
            for (int i = 0; i < count && found < 0; i++) {
                if (strcmp(s, names[i]) == 0) found = i;
            }
            JS_FreeCString(ctx, s);
            if (found < 0) return false;
            *out = {false, raws ? raws[found] : found + 1};
            return true;
        }
        default:
            break;
    }

    bool nullable_value = conv == MIK_MATTER_CONV_TEMPERATURE || conv == MIK_MATTER_CONV_HUMIDITY ||
                          conv == MIK_MATTER_CONV_PRESSURE || conv == MIK_MATTER_CONV_LUX ||
                          conv == MIK_MATTER_CONV_FLOW || conv == MIK_MATTER_CONV_COVERING ||
                          conv == MIK_MATTER_CONV_TARGET_PERCENT;
    if (nullable_value && JS_IsUndefined(v)) {
        *out = kNull;
        return true;
    }
    double d = NAN;
    if (JS_IsNumber(v)) JS_ToFloat64(ctx, &d, v);
    *out = {false, 0};
    *why = mik__matter_from_number(conv, d, &out->v);
    return *why == nullptr;
}

/* Reads the keys `obj` names into `raws`, setting a bit in *given for each.
 * Returns JS_UNDEFINED, an InvalidValue Result, or JS_EXCEPTION. */
JSValue mik__matter_parse_state(JSContext* ctx, const MIKMatterRecord* rec, JSValueConst obj,
                                MIKMatterRaw* raws, uint8_t* given) {
    const MIKMatterType* type = &kTypes[rec->type];
    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) <
        0)
        return JS_EXCEPTION;
    JSValue result = JS_UNDEFINED;
    for (uint32_t i = 0; i < count && JS_IsUndefined(result); i++) {
        const char* name = JS_AtomToCString(ctx, props[i].atom);
        if (!name) {
            result = JS_EXCEPTION;
            break;
        }
        int k = mik__matter_key_index(type, name);
        if (k < 0) {
            result = mik__result_err_named(ctx, "InvalidValue", "%s has no state '%s'", type->name,
                                           name);
        } else if (type->keys[k].write == WRITE_NONE) {
            result = mik__result_err_named(ctx, "InvalidValue", "%s is set by controllers", name);
        } else {
            MIKValue v(ctx, JS_GetProperty(ctx, obj, props[i].atom));
            const char* why = "";
            if (JS_IsException(v.get())) {
                result = JS_EXCEPTION;
            } else if (!mik__matter_parse_value(ctx, type->keys[k].conv, v.get(), &raws[k], &why)) {
                result = mik__result_err_named(ctx, "InvalidValue", "%s %s", name, why);
            } else {
                MIKMatterConv conv = type->keys[k].conv;
                bool heat = conv == MIK_MATTER_CONV_HEAT_SETPOINT;
                int32_t lo = heat ? rec->limits.heat_min : rec->limits.cool_min;
                int32_t hi = heat ? rec->limits.heat_max : rec->limits.cool_max;
                if ((heat || conv == MIK_MATTER_CONV_COOL_SETPOINT) &&
                    (raws[k].v < lo || raws[k].v > hi)) {
                    result = mik__result_err_named(ctx, "InvalidValue",
                                                   "%s must be from %g to %g °C", name, lo / 100.0,
                                                   hi / 100.0);
                } else {
                    *given |= 1u << k;
                }
            }
        }
        JS_FreeCString(ctx, name);
    }
    JS_FreePropertyEnum(ctx, props, count);
    if (!JS_IsUndefined(result)) return result;

    /* A color light switches mode with what was set, unless the mode was given. */
    int mode = mik__matter_key_index(type, "colorMode");
    if (mode >= 0 && !(*given & (1u << mode))) {
        int hue = mik__matter_key_index(type, "hue");
        int sat = mik__matter_key_index(type, "saturation");
        int temp = mik__matter_key_index(type, "colorTemperature");
        if (*given & ((1u << hue) | (1u << sat))) {
            raws[mode] = {false, 0};
            *given |= 1u << mode;
        } else if (*given & (1u << temp)) {
            raws[mode] = {false, 2};
            *given |= 1u << mode;
        }
    }
    return JS_UNDEFINED;
}

/* ── Stack access ─────────────────────────────────────────────────── */

template <typename T>
T* mik__matter_cluster(uint16_t endpoint_id, uint16_t cluster_id) {
    return static_cast<T*>(esp_matter::data_model::provider::get_instance().registry().Get(
        chip::app::ConcreteClusterPath(endpoint_id, cluster_id)));
}

/* Writes an attribute that its cluster object keeps itself, where
 * attribute::update would only change esp-matter's copy. Needs the stack lock. */
bool mik__matter_cluster_write(uint16_t ep, uint16_t cluster, MIKMatterRaw raw) {
    using chip::app::DataModel::MakeNullable;
    using chip::app::DataModel::Nullable;
    Nullable<int16_t> i16 =
        raw.null ? Nullable<int16_t>() : MakeNullable(static_cast<int16_t>(raw.v));
    Nullable<uint16_t> u16 =
        raw.null ? Nullable<uint16_t>() : MakeNullable(static_cast<uint16_t>(raw.v));
    switch (cluster) {
        case kClBooleanState: {
            auto* c = mik__matter_cluster<clusters::BooleanStateCluster>(ep, cluster);
            if (c) c->SetStateValue(raw.v != 0);
            return c != nullptr;
        }
        case kClOccupancy: {
            auto* c = mik__matter_cluster<clusters::OccupancySensingCluster>(ep, cluster);
            if (c) c->SetOccupancy((raw.v & 1) != 0);
            return c != nullptr;
        }
        case kClTemperature: {
            auto* c = mik__matter_cluster<clusters::TemperatureMeasurementCluster>(ep, cluster);
            return c && c->SetMeasuredValue(i16) == CHIP_NO_ERROR;
        }
        case kClIlluminance: {
            auto* c = mik__matter_cluster<clusters::IlluminanceMeasurementCluster>(ep, cluster);
            return c && c->SetMeasuredValue(u16) == CHIP_NO_ERROR;
        }
        case kClHumidity:
            return clusters::RelativeHumidityMeasurement::SetMeasuredValue(ep, u16) ==
                   CHIP_NO_ERROR;
        case kClPressure:
            return clusters::PressureMeasurement::SetMeasuredValue(ep, i16) == CHIP_NO_ERROR;
        case kClFlow:
            return clusters::FlowMeasurement::SetMeasuredValue(ep, u16) == CHIP_NO_ERROR;
        case kClAirQuality: {
            auto* c = mik__matter_cluster<clusters::AirQualityCluster>(ep, cluster);
            return c && c->SetAirQuality(static_cast<clusters::AirQuality::AirQualityEnum>(
                            raw.null ? 0 : raw.v)) ==
                            chip::Protocols::InteractionModel::Status::Success;
        }
        case kClValve: {
            auto* c =
                mik__matter_cluster<clusters::ValveConfigurationAndControlCluster>(ep, cluster);
            if (c) {
                c->UpdateCurrentState(
                    static_cast<clusters::ValveConfigurationAndControl::ValveStateEnum>(raw.v));
            }
            return c != nullptr;
        }
        case kClFan: {
            /* Returns whether the value changed, not whether it was accepted. */
            auto* c = mik__matter_cluster<clusters::FanControlCluster>(ep, cluster);
            if (c) (void)c->SetPercentCurrent(static_cast<chip::Percent>(raw.v));
            return c != nullptr;
        }
        default:
            return false;
    }
}

/* Writes one key to the running stack. Returns nullptr, or `buf` holding the reason. */
const char* mik__matter_write(uint16_t ep, const MIKMatterKey* key, MIKMatterRaw raw, char* buf,
                              size_t size) {
    esp_err_t err = ESP_OK;
    bool cluster_ok = true;
    switch (key->write) {
        case WRITE_ATTR: {
            esp_matter_attr_val_t val = mik__matter_attr_val(key->conv, raw);
            err = esp_matter::attribute::update(ep, key->cluster, key->attribute, &val);
            break;
        }
        case WRITE_COLOR_MODE: {
            esp_matter_attr_val_t val = mik__matter_attr_val(key->conv, raw);
            err = esp_matter::attribute::update(ep, kClColor, kAttrColorMode, &val);
            if (err == ESP_OK) {
                err = esp_matter::attribute::update(ep, kClColor, kAttrEnhancedColorMode, &val);
            }
            break;
        }
        case WRITE_CLUSTER: {
            esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
            cluster_ok = mik__matter_cluster_write(ep, key->cluster, raw);
            break;
        }
        case WRITE_NONE:
            snprintf(buf, size, "%s is set by controllers", key->name);
            return buf;
    }
    if (err != ESP_OK) {
        snprintf(buf, size, "%s: %s", key->name, esp_err_to_name(err));
        return buf;
    }
    if (!cluster_ok) {
        snprintf(buf, size, "%s: the Matter cluster rejected the value", key->name);
        return buf;
    }
    return nullptr;
}

/* Re-reads a record's keys from the running stack. Returns whether any changed. */
bool mik__matter_refresh(MIKMatterRecord* rec) {
    const MIKMatterType* type = &kTypes[rec->type];
    MIKMatterRaw fresh[kMaxKeys];
    int mode = mik__matter_key_index(type, "colorMode");
    {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        for (int k = 0; k < type->key_count; k++) {
            const MIKMatterKey& key = type->keys[k];
            esp_matter_attr_val_t val = esp_matter_bool(false);
            esp_err_t err =
                esp_matter::attribute::get_val(rec->endpoint_id, key.cluster, key.attribute, &val);
            fresh[k] = err == ESP_OK ? mik__matter_raw_of(val) : rec->raw[k];
        }
        /* A controller that set an xy color left hue and saturation stale. */
        if (mode >= 0 && !fresh[mode].null && fresh[mode].v == 1) {
            esp_matter_attr_val_t x = esp_matter_bool(false), y = esp_matter_bool(false);
            if (esp_matter::attribute::get_val(rec->endpoint_id, kClColor, kAttrCurrentX, &x) ==
                    ESP_OK &&
                esp_matter::attribute::get_val(rec->endpoint_id, kClColor, kAttrCurrentY, &y) ==
                    ESP_OK) {
                int hue = mik__matter_key_index(type, "hue");
                int sat = mik__matter_key_index(type, "saturation");
                int32_t h, s;
                mik__matter_xy_to_hs(mik__matter_raw_of(x).v, mik__matter_raw_of(y).v, &h, &s);
                fresh[hue] = {false, h};
                fresh[sat] = {false, s};
            }
        }
    }
    /* A moving valve is still where it was; one with no pending target stays put. */
    for (int k = 0; k < type->key_count; k++) {
        if (type->keys[k].conv == MIK_MATTER_CONV_VALVE_OPEN &&
            (fresh[k].null || fresh[k].v == 2)) {
            fresh[k] = rec->raw[k];
        }
    }
    for (int k = 0; k < type->key_count; k++) {
        if (type->keys[k].conv != MIK_MATTER_CONV_VALVE_TARGET || !fresh[k].null) continue;
        int open = mik__matter_key_index(type, "open");
        fresh[k] = {false, fresh[open].v == 1 ? 1 : 0};
    }
    bool changed = false;
    for (int k = 0; k < type->key_count; k++) {
        if (fresh[k].null != rec->raw[k].null || fresh[k].v != rec->raw[k].v) changed = true;
        rec->raw[k] = fresh[k];
    }
    return changed;
}

/* After start: pushes what the app set before it, then reads every endpoint
 * back, which brings in values the stack restored from flash. */
void mik__matter_push_pending() {
    s_pushed = true;
    if (s_start_stack_free < kStartTaskStackLow) {
        mik__print_error_line("Matter: the start task had %u bytes of stack left",
                              s_start_stack_free);
    }
    if (s_serial_err != CHIP_NO_ERROR) {
        mik__print_error_line("Matter: could not store the serial number: %" CHIP_ERROR_FORMAT,
                              s_serial_err.Format());
    }
    char buf[96];
    for (int i = 0; i < s_record_count; i++) {
        MIKMatterRecord* rec = &s_records[i];
        const MIKMatterType* type = &kTypes[rec->type];
        for (int k = 0; k < type->key_count; k++) {
            if (!(rec->pending & (1u << k))) continue;
            const char* failed =
                mik__matter_write(rec->endpoint_id, &type->keys[k], rec->raw[k], buf, sizeof(buf));
            if (failed) {
                mik__print_error_line("Matter endpoint %u: %s", rec->endpoint_id, failed);
            }
        }
        rec->pending = 0;
        /* onChange is owed only where the stack's values differ from the app's,
         * not for what a following update() writes. */
        if (mik__matter_refresh(rec)) rec->emit = true;
    }
}

/* Whether the stack runs. The first caller after start() pushes the pending
 * values, so an app write can never be overtaken by an older pending one. */
bool mik__matter_ready() {
    if (s_start_state.load() != START_DONE) return false;
    if (!s_pushed) mik__matter_push_pending();
    return true;
}

esp_err_t mik__matter_send_press(uint16_t ep, int gesture) {
    namespace ev = esp_matter::cluster::switch_cluster::event;
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    clusters::SwitchCluster* sw = clusters::Switch::FindClusterOnEndpoint(ep);
    if (!sw) return ESP_ERR_INVALID_STATE;
    /* Position 1 is pressed, 0 released. Events keep the order the Switch
     * cluster specifies for a momentary switch with multi-press. */
    (void)sw->SetCurrentPosition(1);
    esp_err_t err = ev::send_initial_press(ep, 1);
    if (gesture == PRESS_LONG) {
        if (err == ESP_OK) err = ev::send_long_press(ep, 1);
        (void)sw->SetCurrentPosition(0);
        if (err == ESP_OK) err = ev::send_long_release(ep, 1);
        return err;
    }
    (void)sw->SetCurrentPosition(0);
    if (err == ESP_OK) err = ev::send_short_release(ep, 1);
    if (gesture == PRESS_DOUBLE) {
        (void)sw->SetCurrentPosition(1);
        if (err == ESP_OK) err = ev::send_initial_press(ep, 1);
        if (err == ESP_OK) err = ev::send_multi_press_ongoing(ep, 1, 2);
        (void)sw->SetCurrentPosition(0);
        if (err == ESP_OK) err = ev::send_short_release(ep, 1);
    }
    if (err == ESP_OK) err = ev::send_multi_press_complete(ep, 1, gesture == PRESS_DOUBLE ? 2 : 1);
    return err;
}

/* ── Pairing codes ────────────────────────────────────────────────────
 *
 * A per-device passcode and discriminator, made when none is stored and kept in
 * NVS until decommission(). The passcode is stored too, not only its verifier,
 * so a device without a printed label can show its code.
 *
 * `mikro matter provision` can set the code instead: the CLI derives the code
 * from a host secret and writes only the code to mik.sys, which decommission() keeps. */

constexpr const char* kPairingNamespace = "mik_matter";
constexpr const char* kPairingKey = "pairing";
/* The code as a CBOR text string, like other mik.sys keys; mik__matter_code_parse
 * in sys_codec.h has its format. */
constexpr const char* kProvisionedKey = "matter_code";
constexpr uint32_t kPairingVersion = 1;
/* With the passcode stored beside the verifier, more PBKDF2 rounds would
 * protect nothing, so this is the spec minimum. */
constexpr uint32_t kPairingIterations = chip::Crypto::kSpake2p_Min_PBKDF_Iterations;

struct MIKMatterPairingData {
    uint32_t version;
    uint32_t passcode;
    uint16_t discriminator;
    uint32_t iterations;
    uint8_t salt[chip::Crypto::kSpake2p_Max_PBKDF_Salt_Length];
    uint8_t verifier[chip::Crypto::kSpake2p_VerifierSerialized_Length];
};

/* Succeeds also when nothing is stored. */
esp_err_t mik__matter_pairing_erase() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(kPairingNamespace, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* Returns ESP_ERR_NVS_NOT_FOUND when no code is provisioned, or
 * ESP_ERR_INVALID_ARG when the stored code does not parse. */
esp_err_t mik__matter_read_provisioned(uint32_t* passcode, uint16_t* discriminator) {
    nvs_handle_t h;
    esp_err_t err = nvs_open("mik.sys", NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    /* Measured first, so fields a newer CLI appends never fail the read. */
    size_t len = 0;
    err = nvs_get_blob(h, kProvisionedKey, nullptr, &len);
    if (err != ESP_OK || len == 0) {
        nvs_close(h);
        return err != ESP_OK ? err : ESP_ERR_INVALID_ARG;
    }
    uint8_t* blob = static_cast<uint8_t*>(malloc(len));
    char* text = static_cast<char*>(malloc(len));
    if (!blob || !text) {
        free(blob);
        free(text);
        nvs_close(h);
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_blob(h, kProvisionedKey, blob, &len);
    nvs_close(h);
    uint32_t p = 0;
    uint16_t d = 0;
    bool parsed = err == ESP_OK && mik__kv_decode_str(blob, len, text, len) &&
                  mik__matter_code_parse(text, &p, &d);
    free(blob);
    free(text);
    if (err != ESP_OK) return err;
    if (!parsed || !chip::SetupPayload::IsValidSetupPIN(p)) return ESP_ERR_INVALID_ARG;
    *passcode = p;
    *discriminator = d;
    return ESP_OK;
}

/* The stack reads these with its lock held (the JS thread takes it too before
 * rendering the codes), so Load() never runs twice at once. */
class MIKMatterPairing : public chip::DeviceLayer::CommissionableDataProvider {
public:
    /* Why the last load could not read or store the code, else ESP_OK. */
    esp_err_t storage_error() const { return storage_error_; }
    /* Whether storage_error() is about the code `mikro matter` provisioned. */
    bool provisioned_error() const { return provisioned_error_; }

    CHIP_ERROR GetSetupDiscriminator(uint16_t& discriminator) override {
        ReturnErrorOnFailure(Load());
        discriminator = data_.discriminator;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR SetSetupDiscriminator(uint16_t discriminator) override {
        return CHIP_ERROR_NOT_IMPLEMENTED;
    }

    CHIP_ERROR GetSpake2pIterationCount(uint32_t& iterations) override {
        ReturnErrorOnFailure(Load());
        iterations = data_.iterations;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR GetSpake2pSalt(chip::MutableByteSpan& salt) override {
        ReturnErrorOnFailure(Load());
        return chip::CopySpanToMutableSpan(chip::ByteSpan(data_.salt), salt);
    }

    CHIP_ERROR GetSpake2pVerifier(chip::MutableByteSpan& verifier, size_t& length) override {
        ReturnErrorOnFailure(Load());
        length = sizeof(data_.verifier);
        return chip::CopySpanToMutableSpan(chip::ByteSpan(data_.verifier), verifier);
    }

    CHIP_ERROR GetSetupPasscode(uint32_t& passcode) override {
        ReturnErrorOnFailure(Load());
        passcode = data_.passcode;
        return CHIP_NO_ERROR;
    }

    CHIP_ERROR SetSetupPasscode(uint32_t passcode) override { return CHIP_ERROR_NOT_IMPLEMENTED; }

private:
    /* Generation waits for the first read, during start(): by then the radio
     * runs, which is what gives esp_random() true entropy. */
    CHIP_ERROR Load() {
        if (loaded_) return CHIP_NO_ERROR;
        uint32_t prov_passcode = 0;
        uint16_t prov_discriminator = 0;
        esp_err_t prov = mik__matter_read_provisioned(&prov_passcode, &prov_discriminator);
        /* Do not fall back to a random code: a printed label for the provisioned code would break. */
        if (prov != ESP_OK && prov != ESP_ERR_NVS_NOT_FOUND) {
            provisioned_error_ = true;
            return StorageFailed(prov);
        }
        provisioned_error_ = false;
        bool provisioned = prov == ESP_OK;
        nvs_handle_t h;
        esp_err_t nvs = nvs_open(kPairingNamespace, NVS_READWRITE, &h);
        if (nvs != ESP_OK) return StorageFailed(nvs);
        size_t size = sizeof(data_);
        nvs = nvs_get_blob(h, kPairingKey, &data_, &size);
        if (nvs == ESP_OK && size != sizeof(data_)) nvs = ESP_ERR_INVALID_SIZE;
        if (nvs == ESP_OK && data_.version != kPairingVersion) nvs = ESP_ERR_INVALID_VERSION;
        /* A provisioned code replaces any other, readable or not. */
        if (provisioned && (nvs != ESP_OK || data_.passcode != prov_passcode ||
                            data_.discriminator != prov_discriminator)) {
            nvs = ESP_ERR_NVS_NOT_FOUND;
        }
        /* A code that exists but cannot be read is never replaced: it may be
         * printed on the device. A new format has to convert the old one. */
        if (nvs != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(h);
            if (nvs != ESP_OK) return StorageFailed(nvs);
            storage_error_ = ESP_OK;
            loaded_ = true;
            return CHIP_NO_ERROR;
        }
        data_ = {};
        data_.version = kPairingVersion;
        if (provisioned) {
            data_.passcode = prov_passcode;
            data_.discriminator = prov_discriminator;
        } else {
            do {
                data_.passcode = esp_random() % 99999998 + 1;
            } while (!chip::SetupPayload::IsValidSetupPIN(data_.passcode));
            data_.discriminator = static_cast<uint16_t>(esp_random() & 0xFFF);
        }
        data_.iterations = kPairingIterations;
        esp_fill_random(data_.salt, sizeof(data_.salt));
        chip::Crypto::Spake2pVerifier verifier;
        chip::MutableByteSpan out(data_.verifier);
        CHIP_ERROR err =
            verifier.Generate(data_.iterations, chip::ByteSpan(data_.salt), data_.passcode);
        if (err == CHIP_NO_ERROR) err = verifier.Serialize(out);
        if (err == CHIP_NO_ERROR) {
            nvs = nvs_set_blob(h, kPairingKey, &data_, sizeof(data_));
            if (nvs == ESP_OK) nvs = nvs_commit(h);
            storage_error_ = nvs;
            if (nvs != ESP_OK) err = CHIP_ERROR_PERSISTED_STORAGE_FAILED;
        }
        nvs_close(h);
        loaded_ = err == CHIP_NO_ERROR;
        return err;
    }

    CHIP_ERROR StorageFailed(esp_err_t err) {
        storage_error_ = err;
        return CHIP_ERROR_PERSISTED_STORAGE_FAILED;
    }

    esp_err_t storage_error_ = ESP_OK;
    bool provisioned_error_ = false;
    MIKMatterPairingData data_{};
    bool loaded_ = false;
};

MIKMatterPairing s_pairing;

/* ── Vendor and product name ──────────────────────────────────────── */

using MIKMatterDefaultInfo = chip::DeviceLayer::Internal::GenericDeviceInstanceInfoProvider<
    chip::DeviceLayer::Internal::ESP32Config>;

/* CHIP's default provider with the names from the app's config. The stack keeps
 * a reference from start() on, so set the names before it. */
class MIKMatterInfoProvider : public MIKMatterDefaultInfo {
public:
    MIKMatterInfoProvider()
        : MIKMatterDefaultInfo(chip::DeviceLayer::ConfigurationManagerImpl::GetDefaultInstance()) {}

    /* An empty name takes the default. A long board name is cut to fit. */
    void SetNames(const char* vendor, const char* product) {
        snprintf(vendor_, sizeof(vendor_), "%s", vendor[0] ? vendor : "Mikro.js");
        snprintf(product_, sizeof(product_), "%s", product[0] ? product : mik__board_name());
    }

    CHIP_ERROR GetVendorName(char* buf, size_t size) override { return Copy(vendor_, buf, size); }

    CHIP_ERROR GetProductName(char* buf, size_t size) override {
        return Copy(product_, buf, size);
    }

private:
    static CHIP_ERROR Copy(const char* name, char* buf, size_t size) {
        if (strlen(name) >= size) return CHIP_ERROR_BUFFER_TOO_SMALL;
        strcpy(buf, name);
        return CHIP_NO_ERROR;
    }

    char vendor_[33] = {};
    char product_[33] = {};
};

MIKMatterInfoProvider& mik__matter_info() {
    static MIKMatterInfoProvider info;
    return info;
}

/* ── Matter task callbacks (no JS here) ───────────────────────────── */

/* Stack event codes index this table. */
const char* const kEventNames[] = {
    "commissioning-complete", "session-established",  "connectivity-established",
    "connectivity-lost",      "ip-address-changed",   "dnssd-initialized",
    "server-ready",           "fail-safe-expired",    "fabric-removed",
    "ble-connected",          "ble-disconnected",     "ble-advertising-changed",
    "ble-deinitialized",
};

/* On overflow drop the oldest: the newest message matters most. */
void mik__matter_queue(MIKMatterMsg msg) {
    if (!s_queue) return;
    if (xQueueSend(s_queue, &msg, 0) != pdTRUE) {
        MIKMatterMsg discard;
        xQueueReceive(s_queue, &discard, 0);
        xQueueSend(s_queue, &msg, 0);
    }
    MIK_Wake();
}

esp_err_t mik__matter_attr_cb(esp_matter::attribute::callback_type_t type, uint16_t endpoint_id,
                              uint32_t cluster_id, uint32_t attribute_id,
                              esp_matter_attr_val_t* val, void* priv_data) {
    /* The app's own update() runs this synchronously on the JS thread. */
    if (type != esp_matter::attribute::POST_UPDATE || xTaskGetCurrentTaskHandle() == s_js_task) {
        return ESP_OK;
    }
    mik__matter_mark_dirty(mik__matter_index_of(endpoint_id));
    return ESP_OK;
}

esp_err_t mik__matter_identify_cb(esp_matter::identification::callback_type_t type,
                                  uint16_t endpoint_id, uint8_t effect_id, uint8_t effect_variant,
                                  void* priv_data) {
    int index = mik__matter_index_of(endpoint_id);
    if (index < 0) return ESP_OK;
    auto idx = static_cast<uint8_t>(index);
    if (type != esp_matter::identification::EFFECT) {
        uint8_t on = type == esp_matter::identification::START ? 1 : 0;
        mik__matter_queue({MSG_IDENTIFY, on, idx, 0});
        return ESP_OK;
    }
    /* An effect is one-shot: no stop follows, and the app ends it itself. The
     * two cancel effects end an identify that is already running. */
    using chip::app::Clusters::Identify::EffectIdentifierEnum;
    auto effect = static_cast<EffectIdentifierEnum>(effect_id);
    uint8_t code; /* kEffectNames index + 1 */
    switch (effect) {
        case EffectIdentifierEnum::kBlink:
            code = 1;
            break;
        case EffectIdentifierEnum::kBreathe:
            code = 2;
            break;
        case EffectIdentifierEnum::kOkay:
            code = 3;
            break;
        case EffectIdentifierEnum::kChannelChange:
            code = 4;
            break;
        case EffectIdentifierEnum::kFinishEffect:
        case EffectIdentifierEnum::kStopEffect:
            mik__matter_queue({MSG_IDENTIFY, 0, idx, 0});
            return ESP_OK;
        default:
            return ESP_OK;
    }
    mik__matter_queue({MSG_IDENTIFY, 1, idx, code});
    return ESP_OK;
}

void mik__matter_event_cb(const ChipDeviceEvent* event, intptr_t arg) {
    using namespace chip::DeviceLayer::DeviceEventType;
    int code = -1;
    switch (event->Type) {
        case kCommissioningComplete:
            code = 0;
            break;
        case kSecureSessionEstablished:
            code = 1;
            break;
        case kInternetConnectivityChange:
            if (event->InternetConnectivityChange.IPv4 ==
                    chip::DeviceLayer::kConnectivity_Established ||
                event->InternetConnectivityChange.IPv6 ==
                    chip::DeviceLayer::kConnectivity_Established) {
                code = 2;
            } else if (event->InternetConnectivityChange.IPv4 ==
                           chip::DeviceLayer::kConnectivity_Lost ||
                       event->InternetConnectivityChange.IPv6 ==
                           chip::DeviceLayer::kConnectivity_Lost) {
                code = 3;
            }
            break;
        case kInterfaceIpAddressChanged:
            code = 4;
            break;
        case kDnssdInitialized:
            code = 5;
            break;
        case kServerReady:
            code = 6;
            break;
        case kFailSafeTimerExpired:
            code = 7;
            break;
        case kFabricRemoved:
            code = 8;
            break;
        case kCHIPoBLEConnectionEstablished:
            code = 9;
            break;
        case kCHIPoBLEConnectionClosed:
            code = 10;
            break;
        case kCHIPoBLEAdvertisingChange:
            code = 11;
            break;
        case kBLEDeinitialized:
            code = 12;
            break;
        default:
            break;
    }
    if (code >= 0) mik__matter_queue({MSG_STACK, static_cast<uint8_t>(code), 0});
}

/* CHIP serves the serial number from its own storage, so give it the device id
 * and a controller shows the same id Mikro.js does. Only written when it differs,
 * since this runs on every start. */
void mik__matter_store_serial() {
    const MIKPlatform* platform = MIK_GetPlatform();
    const char* id = platform->get_device_id ? platform->get_device_id() : nullptr;
    if (!id || !*id) return;
    char current[64];
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto* info = chip::DeviceLayer::GetDeviceInstanceInfoProvider();
    if (info && info->GetSerialNumber(current, sizeof(current)) == CHIP_NO_ERROR &&
        strcmp(current, id) == 0) {
        return;
    }
    s_serial_err = chip::DeviceLayer::ConfigurationMgr().StoreSerialNumber(id, strlen(id));
}

/* esp_matter::start only logs a failed Server::Init, and the log is compiled
 * out. The interaction model is the last step of that init that a device can fail. */
bool mik__matter_server_running() {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return chip::app::InteractionModelEngine::GetInstance()->GetExchangeManager() != nullptr;
}

#if CONFIG_ENABLE_CHIPOBLE && CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC
/* Linked with --wrap (CMakeLists.txt). NimBLE keeps its state in memory it allocates when BLE
 * starts, and its ble_hs_is_enabled() reads it without a check. CHIP's BLE shutdown calls it,
 * ours and esp-matter's for a paired device, so it must report off when BLE never started. */
extern "C" int __real_ble_hs_is_enabled(void);
extern "C" int __wrap_ble_hs_is_enabled(void) {
    return ble_hs_get_enabled_state() != 0 && __real_ble_hs_is_enabled();
}
#endif

void mik__matter_start_task(void*) {
    s_start_err = esp_matter::start(mik__matter_event_cb);
    if (s_start_err == ESP_OK && !mik__matter_server_running()) {
        s_server_failed = true;
        s_start_err = ESP_FAIL;
    }
    if (s_start_err == ESP_OK) mik__matter_store_serial();
#if CONFIG_ENABLE_CHIPOBLE
    if (s_start_err == ESP_OK) {
        wifi_ap_record_t ap;
        bool on_wifi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
            if (on_wifi) {
                // An unpaired app already on WiFi pairs over the network, so free BLE now;
                // esp-matter frees it for a paired device.
                chip::DeviceLayer::Internal::BLEMgr().Shutdown();
                s_ble_off = true;
            } else if (!ble_hs_is_enabled()) {
                // BLE did not start, e.g. for lack of internal RAM: the device pairs over the
                // network once the app joins WiFi.
                s_ble_failed = true;
                s_ble_off = true;
            }
        }
    }
#endif
    s_start_stack_free = static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr));
    s_start_state.store(s_start_err == ESP_OK ? START_DONE : START_FAILED);
    MIK_Wake();
    vTaskDelete(nullptr);
}

/* The name a controller offers when adding the accessory: the device's own name,
 * or its id when it has never been named. NodeLabel is stored across restarts, so
 * esp-matter keeps a controller's own rename and this only fills the first boot. */
void mik__matter_default_node_label(char* out, size_t len) {
    const MIKPlatform* platform = MIK_GetPlatform();
    const char* stored = platform->get_device_name ? platform->get_device_name() : nullptr;
    char name[64];
    int rev = 0;
    if (stored && mik__device_name_parse(stored, &rev, name, sizeof(name)) && name[0]) {
        snprintf(out, len, "%s", name);
        return;
    }
    const char* id = platform->get_device_id ? platform->get_device_id() : nullptr;
    if (id) snprintf(out, len, "%s", id);
}

node_t* mik__matter_node() {
    if (!s_node) {
        esp_matter::node::config_t cfg;
        /* Only the node label comes from here. MIKMatterInfoProvider serves the
         * vendor and product name, so writing them into this config has no
         * effect. */
        mik__matter_default_node_label(cfg.root_node.basic_information.node_label,
                                       sizeof(cfg.root_node.basic_information.node_label));
        s_node = esp_matter::node::create(&cfg, mik__matter_attr_cb, mik__matter_identify_cb);
    }
    return s_node;
}

/* ── Per-runtime state and handles ────────────────────────────────── */

/* Kept alive until the runtime is freed (an endpoint has no end()), so its
 * subscribers keep receiving events when the app drops the handle. */
struct MIKMatterHandle {
    int index;
    JSValue change[3]; /* observable, next, complete */
    JSValue identify[3];
};

struct MIKMatterRt {
    JSValue protos[KIND_COUNT];
    JSValue event[3]; /* onEvent: observable, next, complete */
    MIKPromise start;
    bool start_pending;
    MIKPromise decommission;
    int64_t decommission_deadline_us; /* 0 when no reset is under way */
    MIKMatterHandle* handles[kMaxEndpoints];
};

int s_slot = -1;
JSClassID s_class_id;

MIKMatterRt*& mik__matter_rt(MIKRuntime* mik_rt) {
    return reinterpret_cast<MIKMatterRt*&>(mik_rt->module_data[s_slot]);
}

MIKMatterRt* mik__matter_rt_of(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    return mik__matter_rt(mik_rt);
}

void mik__matter_free_stream(JSRuntime* rt, JSValue* stream) {
    for (int i = 0; i < 3; i++) {
        JS_FreeValueRT(rt, stream[i]);
        stream[i] = JS_UNDEFINED;
    }
}

void mik__matter_finalizer(JSRuntime* rt, JSValue val) {
    auto* h = static_cast<MIKMatterHandle*>(JS_GetOpaque(val, s_class_id));
    if (!h) return;
    mik__matter_free_stream(rt, h->change);
    mik__matter_free_stream(rt, h->identify);
    delete h;
}

void mik__matter_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    auto* h = static_cast<MIKMatterHandle*>(JS_GetOpaque(val, s_class_id));
    if (!h) return;
    for (int i = 0; i < 3; i++) {
        JS_MarkValue(rt, h->change[i], mark_func);
        JS_MarkValue(rt, h->identify[i], mark_func);
    }
}

JSClassDef s_class = {
    .class_name = "MatterEndpoint",
    .finalizer = mik__matter_finalizer,
    .gc_mark = mik__matter_gc_mark,
};

MIKMatterHandle* mik__matter_handle(JSContext* ctx, JSValueConst this_val) {
    return static_cast<MIKMatterHandle*>(JS_GetOpaque2(ctx, this_val, s_class_id));
}

/* Calls a stream's next with `arg` (consumed). A subscriber's failure is
 * reported the way a failed timer callback is. */
void mik__matter_emit(JSContext* ctx, JSValue next, JSValue arg) {
    MIKValue ret(ctx, JS_Call(ctx, next, JS_UNDEFINED, 1, &arg));
    JS_FreeValue(ctx, arg);
    if (JS_IsException(ret.get())) {
        MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
        if (mik_rt && mik_rt->error_handler_fn && JS_HasException(ctx)) {
            JSValue exc = JS_GetException(ctx);
            mik_rt->error_handler_fn(ctx, exc, mik_rt->error_handler_opaque);
            JS_Throw(ctx, exc);
        }
        mik_dump_error(ctx);
        if (mik_rt) MIK_Stop(mik_rt);
    }
}

JSValue mik__matter_state_object(JSContext* ctx, const MIKMatterRecord* rec) {
    const MIKMatterType* type = &kTypes[rec->type];
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) return obj;
    for (int k = 0; k < type->key_count; k++) {
        JSValue v = mik__matter_js_value(ctx, type->keys[k].conv, rec->raw[k]);
        if (JS_IsException(v) || JS_SetPropertyStr(ctx, obj, type->keys[k].name, v) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    return obj;
}

/* ── Endpoint handle methods ──────────────────────────────────────── */

JSValue js_matter_id(JSContext* ctx, JSValueConst this_val) {
    MIKMatterHandle* h = mik__matter_handle(ctx, this_val);
    if (!h) return JS_EXCEPTION;
    return JS_NewInt32(ctx, s_records[h->index].endpoint_id);
}

JSValue mik__matter_stream(JSContext* ctx, JSValueConst this_val, bool identify) {
    MIKMatterHandle* h = mik__matter_handle(ctx, this_val);
    if (!h) return JS_EXCEPTION;
    JSValue* stream = identify ? h->identify : h->change;
    if (!JS_IsUndefined(stream[0])) return JS_DupValue(ctx, stream[0]);
    if (mik__observable_multicast_new(ctx, &stream[0], &stream[1], &stream[2]) < 0) {
        return JS_EXCEPTION;
    }
    return JS_DupValue(ctx, stream[0]);
}

JSValue js_matter_on_change(JSContext* ctx, JSValueConst this_val) {
    return mik__matter_stream(ctx, this_val, false);
}

JSValue js_matter_on_identify(JSContext* ctx, JSValueConst this_val) {
    return mik__matter_stream(ctx, this_val, true);
}

JSValue js_matter_state(JSContext* ctx, JSValueConst this_val) {
    MIKMatterHandle* h = mik__matter_handle(ctx, this_val);
    if (!h) return JS_EXCEPTION;
    return mik__matter_state_object(ctx, &s_records[h->index]);
}

JSValue js_matter_update(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    MIKMatterHandle* h = mik__matter_handle(ctx, this_val);
    if (!h) return JS_EXCEPTION;
    MIKMatterRecord* rec = &s_records[h->index];
    const MIKMatterType* type = &kTypes[rec->type];
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "update() expects an object of state");
    }
    MIKMatterRaw raws[kMaxKeys];
    uint8_t given = 0;
    JSValue invalid = mik__matter_parse_state(ctx, rec, argv[0], raws, &given);
    if (!JS_IsUndefined(invalid)) return invalid;

    /* Until start() finishes the stack is off limits: keep the values and
     * push them once it has (mik__matter_push_pending). */
    if (!mik__matter_ready()) {
        for (int k = 0; k < type->key_count; k++) {
            if (given & (1u << k)) rec->raw[k] = raws[k];
        }
        rec->pending |= given;
        return mik__result_ok_void(ctx);
    }
    char buf[96];
    const char* failed = nullptr;
    for (int k = 0; k < type->key_count && !failed; k++) {
        if (given & (1u << k)) {
            failed = mik__matter_write(rec->endpoint_id, &type->keys[k], raws[k], buf,
                                       sizeof(buf));
        }
    }
    /* Read back without emitting: side effects of the app's own write belong to
     * `state`, not onChange. Keys written before a failure are applied too. */
    mik__matter_refresh(rec);
    if (s_dirty.load() & (1u << h->index)) rec->emit = true;
    if (failed) return mik__result_err_named(ctx, "UpdateFailed", "%s", failed);
    return mik__result_ok_void(ctx);
}

JSValue js_matter_press(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
                        int magic) {
    MIKMatterHandle* h = mik__matter_handle(ctx, this_val);
    if (!h) return JS_EXCEPTION;
    if (!mik__matter_ready()) {
        return mik__result_err_named(ctx, "NotStarted",
                                     "a switch press needs matter.start() to have finished");
    }
    esp_err_t err = mik__matter_send_press(s_records[h->index].endpoint_id, magic);
    if (err != ESP_OK) {
        return mik__result_err_named(ctx, "UpdateFailed", "switch event failed: %s",
                                     esp_err_to_name(err));
    }
    return mik__result_ok_void(ctx);
}

const JSCFunctionListEntry kEndpointFuncs[] = {
    JS_CGETSET_DEF("id", js_matter_id, nullptr),
    JS_CGETSET_DEF("onIdentify", js_matter_on_identify, nullptr),
};

const JSCFunctionListEntry kStateFuncs[] = {
    JS_CGETSET_DEF("state", js_matter_state, nullptr),
    MIK_CFUNC_DEF("update", 1, js_matter_update),
};

const JSCFunctionListEntry kControlledFuncs[] = {
    JS_CGETSET_DEF("onChange", js_matter_on_change, nullptr),
};

const JSCFunctionListEntry kSwitchFuncs[] = {
    MIK_CFUNC_MAGIC_DEF("press", 0, js_matter_press, PRESS_SHORT),
    MIK_CFUNC_MAGIC_DEF("doublePress", 0, js_matter_press, PRESS_DOUBLE),
    MIK_CFUNC_MAGIC_DEF("longPress", 0, js_matter_press, PRESS_LONG),
};

/* ── Factories ────────────────────────────────────────────────────── */

JSValue mik__matter_new_handle(JSContext* ctx, int index) {
    MIKMatterRt* rt = mik__matter_rt_of(ctx);
    const MIKMatterType* type = &kTypes[s_records[index].type];
    JSValue obj = JS_NewObjectProtoClass(ctx, rt->protos[type->kind], s_class_id);
    if (JS_IsException(obj)) return obj;
    auto* h = mik_new<MIKMatterHandle>(ctx, "matter endpoint");
    if (!h) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    h->index = index;
    for (int i = 0; i < 3; i++) h->change[i] = h->identify[i] = JS_UNDEFINED;
    JS_SetOpaque(obj, h);
    MIK_KeepHandle(ctx, obj);
    rt->handles[index] = h;
    return mik__result_ok(ctx, obj);
}

/* Reads Thermostat()'s options into *out. Returns JS_UNDEFINED, an
 * InvalidValue Result, or JS_EXCEPTION. */
JSValue mik__matter_parse_limits(JSContext* ctx, JSValueConst options,
                                 MIKMatterSetpointLimits* out) {
    if (!JS_IsUndefined(options) && !JS_IsObject(options)) {
        return JS_ThrowTypeError(ctx, "Thermostat() expects an object of options");
    }
    JSValue limits =
        JS_IsUndefined(options) ? JS_UNDEFINED : JS_GetPropertyStr(ctx, options, "limits");
    if (JS_IsException(limits)) return limits;
    if (!JS_IsUndefined(limits) && !JS_IsObject(limits)) {
        JS_FreeValue(ctx, limits);
        return mik__result_err_named(ctx, "InvalidValue", "limits must be an object");
    }
    static const char* const kNames[] = {"heating", "cooling"};
    double ranges[2][2];
    bool given[2] = {false, false};
    JSValue result = JS_UNDEFINED;
    for (int i = 0; i < 2 && JS_IsObject(limits) && JS_IsUndefined(result); i++) {
        MIKValue range(ctx, JS_GetPropertyStr(ctx, limits, kNames[i]));
        int64_t len = 0;
        if (JS_IsException(range.get())) {
            result = JS_EXCEPTION;
        } else if (!JS_IsUndefined(range.get())) {
            given[i] = true;
            bool ok =
                JS_IsArray(range.get()) && JS_GetLength(ctx, range.get(), &len) == 0 && len == 2;
            for (uint32_t j = 0; ok && j < 2; j++) {
                MIKValue e(ctx, JS_GetPropertyUint32(ctx, range.get(), j));
                if (JS_IsException(e.get())) result = JS_EXCEPTION;
                ok = JS_IsNumber(e.get()) && JS_ToFloat64(ctx, &ranges[i][j], e.get()) == 0;
            }
            if (!ok && JS_IsUndefined(result)) {
                result = mik__result_err_named(ctx, "InvalidValue", "limits.%s must be [min, max]",
                                               kNames[i]);
            }
        }
    }
    JS_FreeValue(ctx, limits);
    if (!JS_IsUndefined(result)) return result;
    const char* why = mik__matter_setpoint_limits(given[0] ? ranges[0] : nullptr,
                                                  given[1] ? ranges[1] : nullptr, out);
    if (why) return mik__result_err_named(ctx, "InvalidValue", "limits %s", why);
    return JS_UNDEFINED;
}

JSValue js_matter_factory(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
                          int magic) {
    const MIKMatterType* type = &kTypes[magic];
    JSValueConst initial = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (!JS_IsUndefined(initial) && !JS_IsObject(initial)) {
        return JS_ThrowTypeError(ctx, "%s() expects an object of initial state", type->name);
    }
    if (s_start_state.load() != START_IDLE) {
        return mik__result_err_named(ctx, "AlreadyStarted", "%s() must run before matter.start()",
                                     type->name);
    }
    if (s_record_count >= kMaxEndpoints) {
        return mik__result_err_named(ctx, "TooManyEndpoints",
                                     "a Matter device has at most %d endpoints", kMaxEndpoints);
    }
    int index = s_record_count;
    MIKMatterRecord* rec = &s_records[index];
    *rec = MIKMatterRecord{};
    rec->type = static_cast<uint8_t>(magic);
    for (int k = 0; k < type->key_count; k++) rec->raw[k] = type->keys[k].initial;
    if (type->create == mik__matter_create_thermostat) {
        JSValue invalid =
            mik__matter_parse_limits(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &rec->limits);
        if (!JS_IsUndefined(invalid)) return invalid;
    }
    if (!JS_IsUndefined(initial)) {
        MIKMatterRaw raws[kMaxKeys];
        uint8_t given = 0;
        JSValue invalid = mik__matter_parse_state(ctx, rec, initial, raws, &given);
        if (!JS_IsUndefined(invalid)) return invalid;
        for (int k = 0; k < type->key_count; k++) {
            if (given & (1u << k)) rec->raw[k] = raws[k];
        }
        rec->pending = given;
    }
    if (!mik__matter_node()) {
        return mik__result_err_named(ctx, "CreateFailed", "the Matter node could not be created");
    }
    endpoint_t* ep = type->create(s_node, rec, index);
    if (!ep) {
        delete rec->valve;
        rec->valve = nullptr;
        return mik__result_err_named(ctx, "CreateFailed", "%s could not be added", type->name);
    }
    rec->endpoint_id = esp_matter::endpoint::get_id(ep);
    s_record_count++;
    return mik__matter_new_handle(ctx, index);
}

/* ── The matter object ────────────────────────────────────────────── */

JSValue mik__matter_start_info(JSContext* ctx) {
    char qr_buf[128];
    char manual_buf[32];
    chip::MutableCharSpan qr(qr_buf);
    chip::MutableCharSpan manual(manual_buf);
    CHIP_ERROR qr_err, manual_err;
    esp_err_t storage;
    bool provisioned_error;
    bool commissioned;
    {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        // The pairing window is also announced over mDNS once WiFi is up, so a
        // device the app put on WiFi can be paired without BLE.
        chip::RendezvousInformationFlags rendezvous(chip::RendezvousInformationFlag::kOnNetwork);
#if CONFIG_ENABLE_CHIPOBLE
        if (!s_ble_off) rendezvous.Set(chip::RendezvousInformationFlag::kBLE);
#endif
        qr_err = GetQRCode(qr, rendezvous);
        manual_err = GetManualPairingCode(manual, rendezvous);
        storage = s_pairing.storage_error();
        provisioned_error = s_pairing.provisioned_error();
        commissioned = chip::Server::GetInstance().GetFabricTable().FabricCount() > 0;
    }
    bool ble = false;
#if CONFIG_ENABLE_CHIPOBLE
    ble = !commissioned && !s_ble_off;
    if (s_ble_failed) mik__print_error_line("Matter: BLE did not start; pair over WiFi");
#endif
    CHIP_ERROR code_err = qr_err != CHIP_NO_ERROR ? qr_err : manual_err;
    if (code_err != CHIP_NO_ERROR) {
        char why[96];
        if (provisioned_error) {
            snprintf(why, sizeof(why), "provisioned code (%s); run `mikro matter provision`",
                     esp_err_to_name(storage));
        } else if (storage != ESP_OK) {
            snprintf(why, sizeof(why), "%s; decommission() resets the pairing data",
                     esp_err_to_name(storage));
        } else {
            snprintf(why, sizeof(why), "%" CHIP_ERROR_FORMAT, code_err.Format());
        }
        /* An unpaired device without a code cannot be added to a home. */
        if (!commissioned) {
            return mik__result_err_named(ctx, "StartFailed", "no pairing code: %s", why);
        }
        mik__print_error_line("Matter: no pairing code: %s", why);
    }
    JSValue info = JS_NewObject(ctx);
    if (JS_IsException(info)) return info;
    JS_SetPropertyStr(ctx, info, "commissioned", JS_NewBool(ctx, commissioned));
    JS_SetPropertyStr(ctx, info, "ble", JS_NewBool(ctx, ble));
    JS_SetPropertyStr(ctx, info, "manualCode",
                      JS_NewStringLen(ctx, manual.data(),
                                      manual_err == CHIP_NO_ERROR ? manual.size() : 0));
    JS_SetPropertyStr(ctx, info, "qrCode",
                      JS_NewStringLen(ctx, qr.data(), qr_err == CHIP_NO_ERROR ? qr.size() : 0));
    return mik__result_ok(ctx, info);
}

void mik__matter_settle_start(JSContext* ctx, MIKMatterRt* rt, int state) {
    rt->start_pending = false;
    JSValue result;
    if (state != START_FAILED) {
        result = mik__matter_start_info(ctx);
    } else if (s_server_failed) {
        result = mik__result_err_named(ctx, "StartFailed", "the Matter server did not start");
    } else {
        result = mik__result_err_named(ctx, "StartFailed", "esp_matter::start failed: %s",
                                       esp_err_to_name(s_start_err));
    }
    if (JS_IsException(result)) {
        JSValue exc = JS_GetException(ctx);
        MIK_RejectPromise(ctx, &rt->start, 1, &exc);
        return;
    }
    MIK_ResolvePromise(ctx, &rt->start, 1, &result);
}

JSValue js_matter_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    MIKMatterRt* rt = mik__matter_rt_of(ctx);
    JSValue failed = JS_UNDEFINED;
    if (s_start_state.load() != START_IDLE) {
        failed = mik__result_err_named(ctx, "AlreadyStarted", "matter.start() was already called");
    } else if (!mik__matter_node()) {
        failed = mik__result_err_named(ctx, "StartFailed", "the Matter node could not be created");
    }
    if (!JS_IsUndefined(failed)) {
        if (JS_IsException(failed)) return failed;
        return MIK_NewResolvedPromise(ctx, 1, &failed);
    }
    JSValue promise = MIK_InitPromise(ctx, &rt->start);
    if (JS_IsException(promise)) return promise;
    esp_matter::set_custom_commissionable_data_provider(&s_pairing);
    const MIKConfig& config = MIK_GetRuntime(ctx)->config;
    mik__matter_info().SetNames(config.matter_vendor_name, config.matter_product_name);
    esp_matter::set_custom_device_instance_info_provider(&mik__matter_info());
    s_start_state.store(START_RUNNING);
    if (xTaskCreate(mik__matter_start_task, "matter_start", kStartTaskStack, nullptr, 5,
                    nullptr) != pdPASS) {
        s_start_state.store(START_IDLE);
        JSValue err = mik__result_err_named(ctx, "StartFailed", "no memory for the start task");
        MIK_ResolvePromise(ctx, &rt->start, 1, &err);
        return promise;
    }
    rt->start_pending = true;
    return promise;
}

JSValue js_matter_decommission(JSContext* ctx, JSValueConst this_val, int argc,
                               JSValueConst* argv) {
    MIKMatterRt* rt = mik__matter_rt_of(ctx);
    if (!mik__matter_ready()) {
        JSValue failed =
            mik__result_err_named(ctx, "NotStarted", "matter.start() has not finished");
        if (JS_IsException(failed)) return failed;
        return MIK_NewResolvedPromise(ctx, 1, &failed);
    }
    if (rt->decommission_deadline_us) return JS_DupValue(ctx, rt->decommission.p);
    JSValue promise = MIK_InitPromise(ctx, &rt->decommission);
    if (JS_IsException(promise)) return promise;
    /* A decommissioned device gets a new pairing code on its next start(), so a
     * previous owner's photo of the old QR code stops working. A provisioned
     * code lives in mik.sys, which the reset keeps. */
    esp_err_t erase_err = mik__matter_pairing_erase();
    if (erase_err != ESP_OK) {
        JSValue err = mik__result_err_named(ctx, "DecommissionFailed",
                                            "could not erase the pairing code: %s",
                                            esp_err_to_name(erase_err));
        MIK_ResolvePromise(ctx, &rt->decommission, 1, &err);
        return promise;
    }
    /* The reset is scheduled even when esp-matter's own NVS erase fails, and it
     * finishes on the Matter task, which then restarts the device. */
    esp_err_t err = esp_matter::factory_reset();
    if (err != ESP_OK) {
        mik__print_error_line("Matter factory reset: %s", esp_err_to_name(err));
    }
    /* The promise settles only if the restart has not come by then. */
    rt->decommission_deadline_us = MIK_GetPlatform()->get_boot_us() + kRestartWaitUs;
    return promise;
}

JSValue js_matter_commissioned(JSContext* ctx, JSValueConst this_val) {
    if (s_start_state.load() != START_DONE) return JS_FALSE;
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return JS_NewBool(ctx, chip::Server::GetInstance().GetFabricTable().FabricCount() > 0);
}

JSValue js_matter_on_event(JSContext* ctx, JSValueConst this_val) {
    MIKMatterRt* rt = mik__matter_rt_of(ctx);
    if (JS_IsUndefined(rt->event[0]) &&
        mik__observable_multicast_new(ctx, &rt->event[0], &rt->event[1], &rt->event[2]) < 0) {
        return JS_EXCEPTION;
    }
    return JS_DupValue(ctx, rt->event[0]);
}

const JSCFunctionListEntry kMatterFuncs[] = {
    MIK_CFUNC_DEF("start", 0, js_matter_start),
    MIK_CFUNC_DEF("decommission", 0, js_matter_decommission),
    JS_CGETSET_DEF("commissioned", js_matter_commissioned, nullptr),
    JS_CGETSET_DEF("onEvent", js_matter_on_event, nullptr),
};

/* ── Module ───────────────────────────────────────────────────────── */

int mik__matter_module_init(JSContext* ctx, JSModuleDef* m) {
    JSValue matter = JS_NewObject(ctx);
    if (JS_IsException(matter)) return -1;
    JS_SetPropertyFunctionList(ctx, matter, kMatterFuncs, countof(kMatterFuncs));
    if (JS_SetModuleExport(ctx, m, "matter", matter) < 0) return -1;
    for (int i = 0; i < static_cast<int>(countof(kTypes)); i++) {
        JSValue fn = JS_NewCFunctionMagic(ctx, js_matter_factory, kTypes[i].name, 1,
                                          JS_CFUNC_generic_magic, i);
        if (JS_SetModuleExport(ctx, m, kTypes[i].name, fn) < 0) return -1;
    }
    return 0;
}

JSModuleDef* mik__matter_init(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    if (s_slot < 0) s_slot = MIK_ReserveModuleSlot();
    if (!s_queue) {
        s_queue = xQueueCreate(16, sizeof(MIKMatterMsg));
        if (!s_queue) {
            mik__panic_oom(ctx, "matter event queue");
            return nullptr;
        }
    }
    s_js_task = xTaskGetCurrentTaskHandle();

    JSRuntime* rt = JS_GetRuntime(ctx);
    MIK_NewClassID(rt, &s_class_id);
    JS_NewClass(rt, s_class_id, &s_class);

    auto* st = mik_new<MIKMatterRt>(ctx, "matter state");
    if (!st) return nullptr;
    st->start.p = st->start.rfuncs[0] = st->start.rfuncs[1] = JS_UNDEFINED;
    for (int i = 0; i < 3; i++) st->event[i] = JS_UNDEFINED;
    for (int i = 0; i < KIND_COUNT; i++) {
        st->protos[i] = JS_NewObject(ctx);
        JS_SetPropertyFunctionList(ctx, st->protos[i], kEndpointFuncs, countof(kEndpointFuncs));
    }
    for (int i : {KIND_STATE, KIND_CONTROLLED}) {
        JS_SetPropertyFunctionList(ctx, st->protos[i], kStateFuncs, countof(kStateFuncs));
    }
    JS_SetPropertyFunctionList(ctx, st->protos[KIND_CONTROLLED], kControlledFuncs,
                               countof(kControlledFuncs));
    JS_SetPropertyFunctionList(ctx, st->protos[KIND_SWITCH], kSwitchFuncs, countof(kSwitchFuncs));
    mik__matter_rt(mik_rt) = st;

    JSModuleDef* m = JS_NewCModule(ctx, "mikro/matter", mik__matter_module_init);
    if (!m) return nullptr;
    JS_AddModuleExport(ctx, m, "matter");
    for (const MIKMatterType& type : kTypes) JS_AddModuleExport(ctx, m, type.name);
    return m;
}

void mik__matter_consume(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    MIKMatterRt* rt = mik_rt ? mik__matter_rt(mik_rt) : nullptr;
    if (!rt) return;
    int state = s_start_state.load();
    if (state == START_DONE) mik__matter_ready();
    if (rt->start_pending && (state == START_DONE || state == START_FAILED)) {
        mik__matter_settle_start(ctx, rt, state);
    }
    if (rt->decommission_deadline_us &&
        MIK_GetPlatform()->get_boot_us() >= rt->decommission_deadline_us) {
        rt->decommission_deadline_us = 0;
        JSValue err = mik__result_err_named(ctx, "DecommissionFailed",
                                            "the device did not restart after the reset");
        MIK_ResolvePromise(ctx, &rt->decommission, 1, &err);
    }
    /* Once a stop is requested, deliver nothing more (a subscriber may request it). */
    MIKMatterMsg msg;
    while (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
        if (MIK_IsStopRequested(mik_rt)) continue;
        if (msg.kind == MSG_STACK) {
            if (JS_IsUndefined(rt->event[1]) ||
                msg.code >= static_cast<int>(countof(kEventNames))) {
                continue;
            }
            JSValue event = JS_NewObject(ctx);
            if (JS_IsException(event)) continue;
            JS_SetPropertyStr(ctx, event, "type", JS_NewString(ctx, kEventNames[msg.code]));
            mik__matter_emit(ctx, rt->event[1], event);
        } else if (msg.index < kMaxEndpoints) {
            MIKMatterHandle* h = rt->handles[msg.index];
            if (!h || JS_IsUndefined(h->identify[1])) continue;
            JSValue request = JS_NewObject(ctx);
            if (!JS_IsException(request)) {
                JS_SetPropertyStr(ctx, request, "on", JS_NewBool(ctx, msg.code != 0));
                if (msg.effect) {
                    JS_SetPropertyStr(ctx, request, "effect",
                                      JS_NewString(ctx, kEffectNames[msg.effect - 1]));
                }
                mik__matter_emit(ctx, h->identify[1], request);
            }
        }
    }

    if (state != START_DONE) return;
    for (int i = 0; i < s_record_count; i++) {
        MIKMatterRecord* rec = &s_records[i];
        /* Cleared per record: a subscriber's update() of a later record must still
         * find its bit set, or the controller change it absorbs is never emitted. */
        bool dirty = s_dirty.fetch_and(~(1u << i)) & (1u << i);
        if (!dirty && !rec->emit) continue;
        bool changed = mik__matter_refresh(rec) || rec->emit;
        rec->emit = false;
        if (!changed || MIK_IsStopRequested(mik_rt)) continue;
        MIKMatterHandle* h = rt->handles[i];
        if (!h || JS_IsUndefined(h->change[1])) continue;
        JSValue obj = mik__matter_state_object(ctx, &s_records[i]);
        if (JS_IsException(obj)) {
            mik_dump_error(ctx);
            continue;
        }
        mik__matter_emit(ctx, h->change[1], obj);
    }
}

void mik__matter_destroy(JSContext* ctx) {
    MIKRuntime* mik_rt = MIK_GetRuntime(ctx);
    CHECK_NOT_NULL(mik_rt);
    MIKMatterRt* rt = mik__matter_rt(mik_rt);
    if (!rt) return;
    if (rt->start_pending) MIK_FreePromise(ctx, &rt->start);
    if (rt->decommission_deadline_us) MIK_FreePromise(ctx, &rt->decommission);
    for (int i = 0; i < 3; i++) JS_FreeValue(ctx, rt->event[i]);
    for (JSValue& proto : rt->protos) JS_FreeValue(ctx, proto);
    delete rt;
    mik__matter_rt(mik_rt) = nullptr;

    /* Queued events belonged to this runtime. */
    MIKMatterMsg discard;
    while (xQueueReceive(s_queue, &discard, 0) == pdTRUE) {
    }
    /* Before start() the node can go too, so the next runtime (a `mikro test`
     * file) numbers its endpoints from 1 again. A started stack cannot stop. */
    if (s_start_state.load() == START_IDLE && s_node) {
        esp_matter::node::destroy();
        s_node = nullptr;
        for (int i = 0; i < s_record_count; i++) delete s_records[i].valve;
        s_record_count = 0;
    }
}

}  // namespace

/* MIK_CMD_MATTER_DECOMMISSION (`mikro matter decommission`): the reset decommission()
 * does, sent from the host. Runs on the JS task, as decommission() does. */
bool mik__matter_handle_decommission(MIKReplTransport* transport, uint32_t payload_len) {
    mik__proto_drain(transport, payload_len);
    if (s_start_state.load() != START_DONE) {
        mik__proto_send_err(transport, "NotStarted");
        return true;
    }
    esp_err_t erase_err = mik__matter_pairing_erase();
    if (erase_err != ESP_OK) {
        char why[96];
        snprintf(why, sizeof(why), "could not erase the pairing code: %s",
                 esp_err_to_name(erase_err));
        mik__proto_send_err(transport, why);
        return true;
    }
    /* Reply before the reset: it ends in a restart with no delay, which can
     * drop a reply still in the TX buffer. */
    mik__proto_send_ok(transport);
    printf("[mikrojs] Matter decommission requested by host\n");
    fflush(stdout);
    mik__console_drain_tx();
    /* The reset is scheduled even when esp-matter's own NVS erase fails. */
    esp_err_t err = esp_matter::factory_reset();
    if (err != ESP_OK) {
        mik__print_error_line("Matter factory reset: %s", esp_err_to_name(err));
    }
    /* Removing the fabrics takes seconds. Answer nothing meanwhile, so the host
     * does not reconnect to the device before it restarts. */
    vTaskDelay(pdMS_TO_TICKS(kRestartWaitUs / 1000));
    mik__print_error_line("Matter factory reset did not restart the device");
    return true;
}

MIK__REGISTER_PUBLIC_MODULE(matter, "mikro/matter", mik__matter_init, mik__matter_consume,
                            mik__matter_destroy)
