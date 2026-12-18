/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (c) 2026 Dragos Poenaru (robotechnology1977) */

#pragma once

#include <array>
#include <vector>

#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/uart/uart.h"

#if defined(ESP_PLATFORM)
#include "mbedtls/gcm.h"
#endif

static const char *ESPDM_VERSION = "0.9.0";
static const char *TAG = "espdm";

namespace esphome
{
    namespace espdm
    {
        class DlmsMeter : public Component, public uart::UARTDevice
        {
        public:
            DlmsMeter() = default;

            void setup() override;
            void loop() override;

            void set_voltage_sensors(sensor::Sensor *voltage_l1, sensor::Sensor *voltage_l2, sensor::Sensor *voltage_l3);
            void set_current_sensors(sensor::Sensor *current_l1, sensor::Sensor *current_l2, sensor::Sensor *current_l3);

            void set_active_power_sensors(sensor::Sensor *active_power_plus, sensor::Sensor *active_power_minus);
            void set_active_energy_sensors(sensor::Sensor *active_energy_plus, sensor::Sensor *active_energy_minus);
            void set_reactive_energy_sensors(sensor::Sensor *reactive_energy_plus, sensor::Sensor *reactive_energy_minus);
            void set_timestamp_sensor(text_sensor::TextSensor *timestamp);

            void set_key(std::array<uint8_t, 16> key);

        private:
            std::vector<uint8_t> receiveBuffer; // Stores the packet currently being received
            unsigned long lastRead = 0;         // Timestamp when data was last read
            int readTimeout = 100;              // Time to wait after last byte before considering data complete

            uint8_t key[16];      // Stores the decryption key
            size_t keyLength = 0; // Stores the decryption key length

            const char *topic; // Stores the MQTT topic

#if defined(ESP_PLATFORM)
            mbedtls_gcm_context aes; // AES context used for decryption
#endif

            sensor::Sensor *voltage_l1 = nullptr;
            sensor::Sensor *voltage_l2 = nullptr;
            sensor::Sensor *voltage_l3 = nullptr;

            sensor::Sensor *current_l1 = nullptr;
            sensor::Sensor *current_l2 = nullptr;
            sensor::Sensor *current_l3 = nullptr;

            sensor::Sensor *active_power_plus = nullptr;
            sensor::Sensor *active_power_minus = nullptr;

            sensor::Sensor *active_energy_plus = nullptr;
            sensor::Sensor *active_energy_minus = nullptr;

            sensor::Sensor *reactive_energy_plus = nullptr;
            sensor::Sensor *reactive_energy_minus = nullptr;

            text_sensor::TextSensor *timestamp = nullptr;

            uint16_t swap_uint16(uint16_t val);
            uint32_t swap_uint32(uint32_t val);
            void log_packet(std::vector<uint8_t> data);
            void abort();
        };
    }
}
