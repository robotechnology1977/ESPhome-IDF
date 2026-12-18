/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright (c) 2026 Dragos Poenaru (robotechnology1977) */

#include "espdm.h"
#include "espdm_mbus.h"
#include "espdm_dlms.h"
#include "espdm_obis.h"
#if defined(ESP8266)
#include <bearssl/bearssl.h>
#endif

namespace esphome
{
    namespace espdm
    {
        // No explicit constructor: use compiler-generated default (uart parent is set
        // by ESPHome's uart.register_uart_device() via set_uart_parent()).

        void DlmsMeter::setup()
        {
            ESP_LOGI(TAG, "DLMS smart meter component v%s started", ESPDM_VERSION);
        }

        void DlmsMeter::loop()
        {
            unsigned long currentTime = esphome::millis();

            while (available()) // Read while data is available
            {
                uint8_t c;
                this->read_byte(&c);
                this->receiveBuffer.push_back(c);

                this->lastRead = currentTime;
                // fix for ESPHOME 2022.12 -> added 10ms delay
                delay(10);
            }

            if (!this->receiveBuffer.empty() && currentTime - this->lastRead > this->readTimeout)
            {
                log_packet(this->receiveBuffer);

                // ---------------------------------------------------------------
                // HDLC + GBT reassembly
                // Replace the original M-Bus frame parser.
                // The E450 sends one or more HDLC frames (framed by 0x7E flags).
                // Each frame may carry a GBT (General Block Transfer) block.
                // We collect the GBT payload across all blocks to obtain the
                // general-glo-ciphering APDU (0xDB ...) that the DLMS decoder below
                // expects in mbusPayload.
                // ---------------------------------------------------------------

                ESP_LOGV(TAG, "Parsing HDLC frames");

                std::vector<uint8_t> mbusPayload; // Will hold the reassembled DLMS APDU

                size_t pos = 0;
                const size_t bufSize = this->receiveBuffer.size();

                while (pos < bufSize)
                {
                    // --- Find opening 0x7E flag ---
                    if (this->receiveBuffer[pos] != HDLC_FLAG)
                    {
                        pos++;
                        continue;
                    }
                    size_t frameStart = pos;
                    pos++; // consume opening flag

                    if (pos + 2 >= bufSize)
                    {
                        ESP_LOGE(TAG, "HDLC: Truncated frame header");
                        return abort();
                    }

                    // --- Frame format field: A0 <len_hi nibble> <len_lo> ---
                    // Byte 1 (after flag): 0xA0 | (length_hi & 0x07)
                    // Byte 2: length_lo
                    // Total HDLC frame length = ((byte1 & 0x07) << 8) | byte2
                    // This length includes everything between the two 0x7E flags
                    // (i.e. the frame without the flags themselves).
                    uint8_t fmt_hi = this->receiveBuffer[pos];
                    uint8_t fmt_lo = this->receiveBuffer[pos + 1];
                    if ((fmt_hi & 0xF8) != 0xA0)
                    {
                        ESP_LOGE(TAG, "HDLC: Unexpected frame format byte 0x%02X", fmt_hi);
                        return abort();
                    }
                    uint16_t frameLen = (((uint16_t)(fmt_hi & 0x07)) << 8) | fmt_lo;
                    pos += 2; // consumed format bytes

                    // frameLen bytes follow, then closing 0x7E
                    size_t frameEnd = frameStart + 1 + frameLen + 1; // start_flag + body + end_flag
                    if (frameEnd > bufSize)
                    {
                        ESP_LOGE(TAG, "HDLC: Frame extends beyond buffer");
                        return abort();
                    }
                    if (this->receiveBuffer[frameEnd - 1] != HDLC_FLAG)
                    {
                        ESP_LOGE(TAG, "HDLC: Missing closing 0x7E");
                        return abort();
                    }

                    // frameBody: the bytes between the two flags (length = frameLen)
                    // Layout: fmt_hi, fmt_lo, dst_addr..., src_addr..., ctrl, HCS_lo, HCS_hi, [information]
                    // We already consumed fmt_hi and fmt_lo; pos now points to dst_addr.

                    // --- Skip variable-length destination and source addresses ---
                    // HDLC addresses are encoded with the LSB = 1 marking the last byte.
                    // Destination address
                    while (pos < frameEnd - 1)
                    {
                        uint8_t b = this->receiveBuffer[pos++];
                        if (b & 0x01)
                            break; // last address byte
                    }
                    // Source address
                    while (pos < frameEnd - 1)
                    {
                        uint8_t b = this->receiveBuffer[pos++];
                        if (b & 0x01)
                            break;
                    }

                    if (pos + 3 > frameEnd - 1) // need ctrl + HCS(2)
                    {
                        ESP_LOGE(TAG, "HDLC: Frame too short after addresses");
                        return abort();
                    }

                    uint8_t ctrl = this->receiveBuffer[pos++]; // control field
                    (void)ctrl;
                    pos += 2; // skip HCS (2 bytes)

                    // pos now points to start of Information field (if any)
                    // Information field ends 2 bytes before closing flag (FCS = 2 bytes)
                    size_t infoStart = pos;
                    size_t infoEnd = frameEnd - 1 - 2; // exclude closing flag and FCS

                    if (infoStart >= infoEnd)
                    {
                        // No information field (keep-alive / supervisory frame) — skip
                        pos = frameEnd;
                        continue;
                    }

                    // --- Strip LLC PDU header (E6 E7 00) if present ---
                    // Present on I-frames (ctrl bit0 == 0) and UI-frames (ctrl == 0x03)
                    size_t dataStart = infoStart;
                    if (infoEnd - infoStart >= 3 && this->receiveBuffer[infoStart] == HDLC_LLC_TAG && this->receiveBuffer[infoStart + 1] == HDLC_LLC_RESP && this->receiveBuffer[infoStart + 2] == HDLC_LLC_CTRL)
                    {
                        dataStart += 3; // skip LLC PDU header
                    }

                    if (dataStart >= infoEnd)
                    {
                        pos = frameEnd;
                        continue;
                    }

                    // --- Handle GBT (General Block Transfer, tag 0xE0) ---
                    if (this->receiveBuffer[dataStart] == GBT_TAG)
                    {
                        // GBT APDU structure (IEC 62056-53):
                        //   dataStart+0: 0xE0  tag
                        //   dataStart+1: block-control   (1 byte)
                        //   dataStart+2..3: block-number (Unsigned16, big-endian)
                        //   dataStart+4..5: block-number-ack (Unsigned16, big-endian)
                        //   dataStart+6: BER length of block-data OCTET STRING
                        //     < 0x80: single byte, data starts at dataStart+7
                        //     == 0x82: next 2 bytes are length, data starts at dataStart+9
                        //   dataStart+7...: block-data bytes
                        if (dataStart + 7 > infoEnd)
                        {
                            ESP_LOGE(TAG, "GBT: Header too short");
                            return abort();
                        }

                        size_t blockPayloadStart;
                        size_t blockPayloadLen;
                        uint8_t lenByte = this->receiveBuffer[dataStart + 6];

                        if (lenByte < 0x80)
                        {
                            blockPayloadLen = lenByte;
                            blockPayloadStart = dataStart + 7;
                        }
                        else if (lenByte == 0x82)
                        {
                            if (dataStart + 9 > infoEnd)
                            {
                                ESP_LOGE(TAG, "GBT: Truncated long-form BER length");
                                return abort();
                            }
                            blockPayloadLen = ((size_t)this->receiveBuffer[dataStart + 7] << 8) | this->receiveBuffer[dataStart + 8];
                            blockPayloadStart = dataStart + 9;
                        }
                        else
                        {
                            ESP_LOGE(TAG, "GBT: Unsupported BER length form 0x%02X", lenByte);
                            return abort();
                        }

                        size_t blockPayloadEnd = blockPayloadStart + blockPayloadLen;
                        if (blockPayloadEnd > infoEnd)
                            blockPayloadEnd = infoEnd; // clamp to frame boundary

                        mbusPayload.insert(mbusPayload.end(),
                                           this->receiveBuffer.begin() + blockPayloadStart,
                                           this->receiveBuffer.begin() + blockPayloadEnd);
                    }
                    else
                    {
                        // No GBT wrapper — payload is the information field directly
                        mbusPayload.insert(mbusPayload.end(),
                                           this->receiveBuffer.begin() + dataStart,
                                           this->receiveBuffer.begin() + infoEnd);
                    }

                    pos = frameEnd; // advance past closing flag to next frame
                }

                if (mbusPayload.empty())
                {
                    ESP_LOGE(TAG, "HDLC: No payload extracted");
                    return abort();
                }

                ESP_LOGV(TAG, "HDLC: Reassembled %u bytes of DLMS APDU", (unsigned)mbusPayload.size());

                // ---------------------------------------------------------------
                // From here on: original DLMS header parsing and AES-GCM decryption
                // (unchanged from DomiStyle/esphome-dlms-meter)
                // ---------------------------------------------------------------

                ESP_LOGV(TAG, "Parsing DLMS header");

                if (mbusPayload.size() < 20) // If the payload is too short we need to abort
                {
                    ESP_LOGE(TAG, "DLMS: Payload too short");
                    return abort();
                }

                if (mbusPayload[DLMS_CIPHER_OFFSET] != 0xDB) // Only general-glo-ciphering is supported (0xDB)
                {
                    ESP_LOGE(TAG, "DLMS: Unsupported cipher");
                    return abort();
                }

                uint8_t systitleLength = mbusPayload[DLMS_SYST_OFFSET];

                if (systitleLength != 0x08) // Only system titles with length of 8 are supported
                {
                    ESP_LOGE(TAG, "DLMS: Unsupported system title length");
                    return abort();
                }

                uint16_t messageLength = mbusPayload[DLMS_LENGTH_OFFSET];
                int headerOffset = 0;

                if (messageLength == 0x82)
                {
                    ESP_LOGV(TAG, "DLMS: Message length > 127");

                    memcpy(&messageLength, &mbusPayload[DLMS_LENGTH_OFFSET + 1], 2);
                    messageLength = swap_uint16(messageLength);

                    headerOffset = DLMS_HEADER_EXT_OFFSET; // Header is now 2 bytes longer due to length > 127
                }
                else
                {
                    ESP_LOGV(TAG, "DLMS: Message length <= 127");
                }

                messageLength -= DLMS_LENGTH_CORRECTION; // Correct message length due to part of header being included in length

                if (mbusPayload.size() - DLMS_HEADER_LENGTH - headerOffset != messageLength)
                {
                    ESP_LOGE(TAG, "DLMS: Message has invalid length");
                    return abort();
                }

                uint8_t secByte = mbusPayload[headerOffset + DLMS_SECBYTE_OFFSET];
                // 0x21 = encryption only (Kaifa MA309M, Wiener Netze)
                // 0x30 = authenticated + encrypted (Landis+Gyr E450, Energienetz Steiermark)
                // Both use AES-128-GCM suite 0; for 0x30 the auth tag (12 bytes) is
                // appended to the ciphertext, so we trim it before decrypting.
                bool hasAuthTag = (secByte == 0x30);
                if (secByte != 0x21 && secByte != 0x30)
                {
                    ESP_LOGE(TAG, "DLMS: Unsupported security control byte 0x%02X", secByte);
                    return abort();
                }

                static const size_t GCM_TAG_SIZE = 12;
                if (hasAuthTag)
                {
                    if (messageLength < GCM_TAG_SIZE)
                    {
                        ESP_LOGE(TAG, "DLMS: Payload too short to contain GCM authentication tag");
                        return abort();
                    }
                    messageLength -= GCM_TAG_SIZE; // exclude trailing auth tag from ciphertext length
                }

                // Decryption

                ESP_LOGV(TAG, "Decrypting payload");

                uint8_t iv[12]; // Reserve space for the IV, always 12 bytes
                // Copy system title to IV (System title is before length; no header offset needed!)
                // Add 1 to the offset in order to skip the system title length byte
                memcpy(&iv[0], &mbusPayload[DLMS_SYST_OFFSET + 1], systitleLength);
                memcpy(&iv[8], &mbusPayload[headerOffset + DLMS_FRAMECOUNTER_OFFSET], DLMS_FRAMECOUNTER_LENGTH); // Copy frame counter to IV

                uint8_t plaintext[messageLength];

#if defined(ESP8266)
                memcpy(plaintext, &mbusPayload[headerOffset + DLMS_PAYLOAD_OFFSET], messageLength);
                br_gcm_context gcmCtx;
                br_aes_ct_ctr_keys bc;
                br_aes_ct_ctr_init(&bc, this->key, this->keyLength);
                br_gcm_init(&gcmCtx, &bc.vtable, br_ghash_ctmul32);
                br_gcm_reset(&gcmCtx, iv, sizeof(iv));
                br_gcm_flip(&gcmCtx);
                br_gcm_run(&gcmCtx, 0, plaintext, messageLength);
#elif defined(ESP_PLATFORM)
                mbedtls_gcm_init(&this->aes);
                mbedtls_gcm_setkey(&this->aes, MBEDTLS_CIPHER_ID_AES, this->key, this->keyLength * 8);

                // mbedTLS 3.x multi-step GCM API (mbedtls_gcm_auth_decrypt was removed)
                uint8_t gcm_tag[16];
                size_t out_len = 0, finish_len = 0;
                mbedtls_gcm_starts(&this->aes, MBEDTLS_GCM_DECRYPT, iv, sizeof(iv));
                mbedtls_gcm_update_ad(&this->aes, NULL, 0);
                mbedtls_gcm_update(&this->aes, &mbusPayload[headerOffset + DLMS_PAYLOAD_OFFSET], messageLength, plaintext, messageLength, &out_len);
                mbedtls_gcm_finish(&this->aes, plaintext + out_len, messageLength - out_len, &finish_len, gcm_tag, sizeof(gcm_tag));

                mbedtls_gcm_free(&this->aes);
#else
#error "Invalid Platform"
#endif

                if (plaintext[0] != 0x0F || plaintext[5] != 0x0C)
                {
                    ESP_LOGE(TAG, "OBIS: Packet was decrypted but data is invalid");
                    return abort();
                }

                // Decoding

                ESP_LOGV(TAG, "Decoding payload");

                int currentPosition = DECODER_START_OFFSET;

                // Skip initial clock/datetime element if present.
                // E450 format: first struct element is OctetString(12) — a COSEM datetime.
                // Kaifa MA309M: first element is already OctetString(6) — an OBIS code.
                if (currentPosition + 1 < (int)messageLength && plaintext[currentPosition] == DataType::OctetString && plaintext[currentPosition + 1] == 0x0C) // 0x0C = 12 = COSEM datetime length
                {
                    currentPosition += 2 + 12; // skip type(1) + length(1) + datetime(12)
                    ESP_LOGV(TAG, "OBIS: Skipped initial datetime element, OBIS decode starts at %d", currentPosition);
                }

                do
                {
                    if (currentPosition >= (int)messageLength)
                        break;

                    if (plaintext[currentPosition + OBIS_TYPE_OFFSET] != DataType::OctetString)
                    {
                        ESP_LOGE(TAG, "OBIS: Unsupported OBIS header type");
                        return abort();
                    }

                    uint8_t obisCodeLength = plaintext[currentPosition + OBIS_LENGTH_OFFSET];

                    if (obisCodeLength != 0x06)
                    {
                        ESP_LOGE(TAG, "OBIS: Unsupported OBIS header length");
                        return abort();
                    }

                    uint8_t obisCode[obisCodeLength];
                    memcpy(&obisCode[0], &plaintext[currentPosition + OBIS_CODE_OFFSET], obisCodeLength); // Copy OBIS code to array

                    currentPosition += obisCodeLength + 2; // Advance past code, position and type

                    uint8_t dataType = plaintext[currentPosition];
                    currentPosition++; // Advance past data type

                    uint8_t dataLength = 0x00;

                    CodeType codeType = CodeType::Unknown;

                    if (obisCode[OBIS_A] == Medium::Electricity)
                    {
                        // Compare C and D against code
                        if (memcmp(&obisCode[OBIS_C], ESPDM_VOLTAGE_L1, 2) == 0)
                        {
                            codeType = CodeType::VoltageL1;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_VOLTAGE_L2, 2) == 0)
                        {
                            codeType = CodeType::VoltageL2;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_VOLTAGE_L3, 2) == 0)
                        {
                            codeType = CodeType::VoltageL3;
                        }

                        else if (memcmp(&obisCode[OBIS_C], ESPDM_CURRENT_L1, 2) == 0)
                        {
                            codeType = CodeType::CurrentL1;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_CURRENT_L2, 2) == 0)
                        {
                            codeType = CodeType::CurrentL2;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_CURRENT_L3, 2) == 0)
                        {
                            codeType = CodeType::CurrentL3;
                        }

                        else if (memcmp(&obisCode[OBIS_C], ESPDM_ACTIVE_POWER_PLUS, 2) == 0)
                        {
                            codeType = CodeType::ActivePowerPlus;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_ACTIVE_POWER_MINUS, 2) == 0)
                        {
                            codeType = CodeType::ActivePowerMinus;
                        }

                        // For energy codes (D=8) only match the total (E=0x00),
                        // not tariff-specific variants (E=0x01, 0x02, ...).
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_ACTIVE_ENERGY_PLUS, 2) == 0 && obisCode[OBIS_E] == 0x00)
                        {
                            codeType = CodeType::ActiveEnergyPlus;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_ACTIVE_ENERGY_MINUS, 2) == 0 && obisCode[OBIS_E] == 0x00)
                        {
                            codeType = CodeType::ActiveEnergyMinus;
                        }

                        else if (memcmp(&obisCode[OBIS_C], ESPDM_REACTIVE_ENERGY_PLUS, 2) == 0 && obisCode[OBIS_E] == 0x00)
                        {
                            codeType = CodeType::ReactiveEnergyPlus;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_REACTIVE_ENERGY_MINUS, 2) == 0 && obisCode[OBIS_E] == 0x00)
                        {
                            codeType = CodeType::ReactiveEnergyMinus;
                        }
                        else
                        {
                            ESP_LOGD(TAG, "OBIS: Skipping non-total or unsupported code %02X.%02X.%02X.%02X.%02X.%02X",
                                     obisCode[0], obisCode[1], obisCode[2], obisCode[3], obisCode[4], obisCode[5]);
                        }
                    }
                    else if (obisCode[OBIS_A] == Medium::Abstract)
                    {
                        if (memcmp(&obisCode[OBIS_C], ESPDM_TIMESTAMP, 2) == 0)
                        {
                            codeType = CodeType::Timestamp;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_SERIAL_NUMBER, 2) == 0)
                        {
                            codeType = CodeType::SerialNumber;
                        }
                        else if (memcmp(&obisCode[OBIS_C], ESPDM_DEVICE_NAME, 2) == 0)
                        {
                            codeType = CodeType::DeviceName;
                        }
                        else
                        {
                            ESP_LOGW(TAG, "OBIS: Unsupported OBIS code");
                        }
                    }
                    else
                    {
                        ESP_LOGE(TAG, "OBIS: Unsupported OBIS medium");
                        return abort();
                    }

                    uint8_t uint8Value;
                    uint16_t uint16Value;
                    uint32_t uint32Value;
                    float floatValue;

                    switch (dataType)
                    {
                    case DataType::DoubleLongUnsigned:
                        dataLength = 4;

                        memcpy(&uint32Value, &plaintext[currentPosition], 4); // Copy bytes to integer
                        uint32Value = swap_uint32(uint32Value);               // Swap bytes

                        floatValue = uint32Value; // Ignore decimal digits for now

                        if (codeType == CodeType::ActivePowerPlus && this->active_power_plus != nullptr && this->active_power_plus->state != floatValue)
                            this->active_power_plus->publish_state(floatValue);
                        else if (codeType == CodeType::ActivePowerMinus && this->active_power_minus != nullptr && this->active_power_minus->state != floatValue)
                            this->active_power_minus->publish_state(floatValue);

                        else if (codeType == CodeType::ActiveEnergyPlus && this->active_energy_plus != nullptr && this->active_energy_plus->state != floatValue)
                            this->active_energy_plus->publish_state(floatValue);
                        else if (codeType == CodeType::ActiveEnergyMinus && this->active_energy_minus != nullptr && this->active_energy_minus->state != floatValue)
                            this->active_energy_minus->publish_state(floatValue);

                        else if (codeType == CodeType::ReactiveEnergyPlus && this->reactive_energy_plus != nullptr && this->reactive_energy_plus->state != floatValue)
                            this->reactive_energy_plus->publish_state(floatValue);
                        else if (codeType == CodeType::ReactiveEnergyMinus && this->reactive_energy_minus != nullptr && this->reactive_energy_minus->state != floatValue)
                            this->reactive_energy_minus->publish_state(floatValue);

                        break;
                    case DataType::LongUnsigned:
                        dataLength = 2;

                        memcpy(&uint16Value, &plaintext[currentPosition], 2); // Copy bytes to integer
                        uint16Value = swap_uint16(uint16Value);               // Swap bytes

                        if (plaintext[currentPosition + 5] == Accuracy::SingleDigit)
                            floatValue = uint16Value / 10.0; // Divide by 10 to get decimal places
                        else if (plaintext[currentPosition + 5] == Accuracy::DoubleDigit)
                            floatValue = uint16Value / 100.0; // Divide by 100 to get decimal places
                        else
                            floatValue = uint16Value; // No decimal places

                        if (codeType == CodeType::VoltageL1 && this->voltage_l1 != nullptr && this->voltage_l1->state != floatValue)
                            this->voltage_l1->publish_state(floatValue);
                        else if (codeType == CodeType::VoltageL2 && this->voltage_l2 != nullptr && this->voltage_l2->state != floatValue)
                            this->voltage_l2->publish_state(floatValue);
                        else if (codeType == CodeType::VoltageL3 && this->voltage_l3 != nullptr && this->voltage_l3->state != floatValue)
                            this->voltage_l3->publish_state(floatValue);

                        else if (codeType == CodeType::CurrentL1 && this->current_l1 != nullptr && this->current_l1->state != floatValue)
                            this->current_l1->publish_state(floatValue);
                        else if (codeType == CodeType::CurrentL2 && this->current_l2 != nullptr && this->current_l2->state != floatValue)
                            this->current_l2->publish_state(floatValue);
                        else if (codeType == CodeType::CurrentL3 && this->current_l3 != nullptr && this->current_l3->state != floatValue)
                            this->current_l3->publish_state(floatValue);

                        break;
                    case DataType::OctetString:
                        dataLength = plaintext[currentPosition];
                        currentPosition++; // Advance past string length

                        if (codeType == CodeType::Timestamp) // Handle timestamp generation
                        {
                            char timestamp[21]; // 0000-00-00T00:00:00Z

                            uint16_t year;
                            uint8_t month;
                            uint8_t day;

                            uint8_t hour;
                            uint8_t minute;
                            uint8_t second;

                            memcpy(&uint16Value, &plaintext[currentPosition], 2);
                            year = swap_uint16(uint16Value);

                            memcpy(&month, &plaintext[currentPosition + 2], 1);
                            memcpy(&day, &plaintext[currentPosition + 3], 1);

                            memcpy(&hour, &plaintext[currentPosition + 5], 1);
                            memcpy(&minute, &plaintext[currentPosition + 6], 1);
                            memcpy(&second, &plaintext[currentPosition + 7], 1);

                            sprintf(timestamp, "%04u-%02u-%02uT%02u:%02u:%02uZ", year, month, day, hour, minute, second);

                            this->timestamp->publish_state(timestamp);
                        }

                        break;
                    default:
                        ESP_LOGE(TAG, "OBIS: Unsupported OBIS data type");
                        return abort();
                        break;
                    }

                    currentPosition += dataLength;

                    // E450 compact format: next byte is directly 0x09 (OctetString) for the next OBIS entry.
                    // Kaifa MA309M format: 2 padding bytes follow value, then optionally 6 scaler/unit bytes.
                    if (currentPosition < (int)messageLength && plaintext[currentPosition] != DataType::OctetString)
                    {
                        currentPosition += 2; // Skip Kaifa padding bytes after value

                        if (currentPosition < (int)messageLength && plaintext[currentPosition] == 0x0F)
                            currentPosition += 6; // Skip Kaifa scaler/unit data
                    }
                } while (currentPosition < (int)messageLength);

                this->receiveBuffer.clear(); // Reset buffer

                ESP_LOGD(TAG, "Received valid data");
            }
        }

        void DlmsMeter::abort()
        {
            this->receiveBuffer.clear();
        }

        uint16_t DlmsMeter::swap_uint16(uint16_t val)
        {
            return (val << 8) | (val >> 8);
        }

        uint32_t DlmsMeter::swap_uint32(uint32_t val)
        {
            val = ((val << 8) & 0xFF00FF00) | ((val >> 8) & 0xFF00FF);
            return (val << 16) | (val >> 16);
        }

        void DlmsMeter::set_key(std::array<uint8_t, 16> key)
        {
            memcpy(&this->key[0], key.data(), 16);
            this->keyLength = 16;
        }

        void DlmsMeter::set_voltage_sensors(sensor::Sensor *voltage_l1, sensor::Sensor *voltage_l2, sensor::Sensor *voltage_l3)
        {
            this->voltage_l1 = voltage_l1;
            this->voltage_l2 = voltage_l2;
            this->voltage_l3 = voltage_l3;
        }

        void DlmsMeter::set_current_sensors(sensor::Sensor *current_l1, sensor::Sensor *current_l2, sensor::Sensor *current_l3)
        {
            this->current_l1 = current_l1;
            this->current_l2 = current_l2;
            this->current_l3 = current_l3;
        }

        void DlmsMeter::set_active_power_sensors(sensor::Sensor *active_power_plus, sensor::Sensor *active_power_minus)
        {
            this->active_power_plus = active_power_plus;
            this->active_power_minus = active_power_minus;
        }

        void DlmsMeter::set_active_energy_sensors(sensor::Sensor *active_energy_plus, sensor::Sensor *active_energy_minus)
        {
            this->active_energy_plus = active_energy_plus;
            this->active_energy_minus = active_energy_minus;
        }

        void DlmsMeter::set_reactive_energy_sensors(sensor::Sensor *reactive_energy_plus, sensor::Sensor *reactive_energy_minus)
        {
            this->reactive_energy_plus = reactive_energy_plus;
            this->reactive_energy_minus = reactive_energy_minus;
        }

        void DlmsMeter::set_timestamp_sensor(text_sensor::TextSensor *timestamp)
        {
            this->timestamp = timestamp;
        }

        void DlmsMeter::log_packet(std::vector<uint8_t> data)
        {
            ESP_LOGV(TAG, format_hex_pretty(data).c_str());
        }
    }
}
