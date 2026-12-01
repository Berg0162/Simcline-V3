#include "BleWriteObserverHub.h"

// Unsigned little endian base 128 (ULEB128) implementation, 
// which stores arbitrarily large unsigned integers in a variable length format. 
#include <uleb128.h>

#define UUID16_SVC_FITNESS_MACHINE NimBLEUUID((uint16_t)0x1826)
#define UUID16_FTMS_CONTROL_POINT NimBLEUUID((uint16_t)0x2AD9)
#define FTMS_OP_SET_INDOOR_BIKE_SIMULATION_PARAMETERS 0x11

#define UUID16_SVC_CYCLING_POWER NimBLEUUID((uint16_t)0x1818)
#define WAHOO_CYCLING_POWER_CONTROL_POINT_UUID NimBLEUUID("a026e005-0a7d-4ab3-97fa-f1500f9feb8b")
#define WAHOO_OP_SET_SIM_GRADE 0x46

#define TACX_FEC_PRIMARY_SERVICE_UUID NimBLEUUID("6e40fec1-b5a3-f393-e0a9-e50e24dcca9e")
#define TACX_FEC_TXD_CHARACTERISTIC_UUID NimBLEUUID("6e40fec3-b5a3-f393-e0a9-e50e24dcca9e")
#define TACX_FEC_PACKET_SIZE 13
#define TACX_FEC_HEADER_SIZE 4
#define TACX_FEC_PAGE_TRACK_RESISTANCE 0x33

#define ZWIFT_OLD_SERVICE_UUID NimBLEUUID("00000001-19ca-4651-86e5-fa29dcdd09d1")
#define ZWIFT_NEW_SERVICE_UUID NimBLEUUID((uint16_t)0xFC82)
#define ZWIFT_SYNCRX_CHARACTERISTIC_UUID NimBLEUUID("00000003-19ca-4651-86e5-fa29dcdd09d1")

#define DEBUG
#include "config/configDebug.h"

namespace
{
bool readProtobufVarint(
    const uint8_t* data,
    size_t length,
    size_t& offset,
    uint64_t& value)
{
    if(data == nullptr || offset >= length) {
        return false;
    }

    const size_t consumed =
        bfs::DecodeUleb128(data + offset, length - offset, &value);

    if(consumed == 0 || consumed > length - offset) {
        return false;
    }

    offset += consumed;
    return true;
}

bool skipProtobufField(
    const uint8_t* data,
    size_t length,
    size_t& offset,
    uint8_t wireType)
{
    uint64_t value = 0;

    switch(wireType) {
        case 0: // Varint
            return readProtobufVarint(data, length, offset, value);

        case 1: // 64-bit value
            if(length - offset < 8) {
                return false;
            }
            offset += 8;
            return true;

        case 2: // Length-delimited value
            if(!readProtobufVarint(data, length, offset, value)) {
                return false;
            }
            if(value > length - offset) {
                return false;
            }
            offset += static_cast<size_t>(value);
            return true;

        case 5: // 32-bit value
            if(length - offset < 4) {
                return false;
            }
            offset += 4;
            return true;

        default:
            // Groups and invalid wire types are unsupported.
            return false;
    }
}

int64_t decodeProtobufZigZag64(uint64_t value)
{
    return static_cast<int64_t>(value >> 1) ^
           -static_cast<int64_t>(value & 1U);
}
} // namespace

// Constructor
BleWriteObserverHub::BleWriteObserverHub() 
{
    // Create instance of the Operations class
    operations = OPS::getInstance();
}

// Destructor
BleWriteObserverHub::~BleWriteObserverHub() 
{}

void BleWriteObserverHub::observeWrite(
    const NimBLEUUID& service,
    const NimBLEUUID& characteristic,
    const uint8_t* data,
    size_t length,
    BleWriteKind kind)
{
    (void)kind;

    if(data == nullptr && length > 0) {
        return;
    }

#ifdef DEBUG
LOG("BleWriteObserverHub::observeWrite [%u] %s", static_cast<unsigned>(length), characteristic.toString().c_str());

Serial.print(" data:");
for(size_t i = 0; i < length; ++i) {
    Serial.printf(" %02X", data[i]);
}
Serial.println();
#endif

    if(service.equals(UUID16_SVC_FITNESS_MACHINE) &&
       characteristic.equals(UUID16_FTMS_CONTROL_POINT)) {
        observeFTMSWriteRequest(data, length);
        return;
    }

    if(service.equals(UUID16_SVC_CYCLING_POWER) &&
       characteristic.equals(WAHOO_CYCLING_POWER_CONTROL_POINT_UUID)) {
        observeWahooControlPointWrite(data, length);
        return;
    }

    if(service.equals(TACX_FEC_PRIMARY_SERVICE_UUID) &&
       characteristic.equals(TACX_FEC_TXD_CHARACTERISTIC_UUID)) {
        observeTacxFecTxdWrite(data, length);
        return;
    }

    if(service.equals(ZWIFT_OLD_SERVICE_UUID) &&
       characteristic.equals(ZWIFT_SYNCRX_CHARACTERISTIC_UUID)) {
        if(length > 0 && data[0] == 0x04) {
            observeZwiftOldSyncRxWriteHubOne(data, length);
            return;
        } 
        if(length > 0 && data[0] == 0x3F) {
            observeZwiftSyncRxWriteMessage3F(data, length);
            return;
        }
        return;
    }

    if(service.equals(ZWIFT_NEW_SERVICE_UUID) &&
        characteristic.equals(ZWIFT_SYNCRX_CHARACTERISTIC_UUID)) {
            if(length > 0 && data[0] == 0x3F) { 
                observeZwiftSyncRxWriteMessage3F(data, length);
                return;
            }
            // Final test: Zwift ZAP protocol used with the original Zwift Custom Service,
            // 0x04 is the documented ZAP TRAINER_CONFIG_SET opcode, client-to-trainer 
            // configuration command
            if(length > 0 && data[0] == 0x04) {
                observeZwiftSyncRxWriteMessage04(data, length);
                return;
            }
        }
}

// Shortest version
void BleWriteObserverHub::observeFTMSWriteRequest(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
LOG(" -> observeFTMSWriteRequest");
#endif

    // FTMS Set Indoor Bike Simulation Parameters:
    // opcode + wind speed(2) + grade(2) + crr(1) + cw(1)
    if(length != 7 || data[0] != FTMS_OP_SET_INDOOR_BIKE_SIMULATION_PARAMETERS) {
        LOG("BleWriteObserverHub: Undecoded len: %d opcode: 0x%02X", length, data[0]);
        return;
    }

    const int16_t ftmsGrade = static_cast<int16_t>(static_cast<uint16_t>(data[3]) | \
                                                  (static_cast<uint16_t>(data[4]) << 8));
    const float grade = ftmsGrade / 100.0f;

    operations->setNewGrade(grade);
}

void BleWriteObserverHub::observeWahooControlPointWrite(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
LOG(" -> observeWahooControlPointWrite");
#endif

    // Wahoo proprietary CPS control point: opcode + parameters.
    // Opcode 0x46 is Set Simulation Grade, with a uint16 parameter mapped to
    // -100.0% .. +100.0%.
    if(length < 3 || data[0] != WAHOO_OP_SET_SIM_GRADE) {
        return;
    }

    const uint16_t rawGrade = static_cast<uint16_t>(data[1]) | (static_cast<uint16_t>(data[2]) << 8);
    const float grade = 100.0f * ((static_cast<float>(rawGrade) * 2.0f / 65535.0f) - 1.0f);

    operations->setNewGrade(grade);
}

void BleWriteObserverHub::observeTacxFecTxdWrite(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
LOG(" -> observeTacxFecTxdWrite");
#endif

    // TACX FE-C transports a generic 13-byte ANT+ packet:
    // header(4) + body(8) + checksum(1). Body[0] is the FE-C data page.
    if(length != TACX_FEC_PACKET_SIZE) {
        return;
    }

    const uint8_t* body = data + TACX_FEC_HEADER_SIZE;
    if(body[0] != TACX_FEC_PAGE_TRACK_RESISTANCE) {
        return;
    }

    // Data Page 51 / 0x33 Track Resistance:
    // body[5..6] = grade with 20000 offset, units 0.01%.
    const uint16_t rawGrade =
        static_cast<uint16_t>(body[5]) |
        (static_cast<uint16_t>(body[6]) << 8);
    const float grade = (static_cast<float>(rawGrade) - 20000.0f) / 100.0f;

    operations->setNewGrade(grade);
}

// Handle very first generation trainer (Zwift Hub One) that implemented ZVS with 128-bit UUID
void BleWriteObserverHub::observeZwiftOldSyncRxWriteHubOne(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
LOG(" -> observeZwiftOldSyncRxWriteHubOne");
#endif

    // Accept Zwift Hub One legacy request (0x04)
    if(length < 5 || data[0] != 0x04) {
        return;
    }

    // Notice that Zwift implemented ZVS at first in the Zwift Hub One and redesigned it completely 
    // in later versions! This is a One-Off,
    // Zwift Hub One legacy road grade messages:
    // 8-bit  [04 22 02 10 xx]       scale 0.025%
    // 16-bit [04 22 03 10 xx xx]    scale 0.0025%
    if(data[0] == 0x04 && data[1] == 0x22 && data[3] == 0x10) {
        float grade = 0.0f;
        bool decoded = false;

        if(data[2] == 0x02 && length >= 5) {
            grade = static_cast<float>(data[4]) * 0.025f;
            decoded = true;
        } else if(data[2] == 0x03 && length >= 6) {
            const uint16_t value =
                static_cast<uint16_t>(data[4]) |
                (static_cast<uint16_t>(data[5]) << 8);
            grade = static_cast<float>(value) * 0.0025f;
            decoded = true;
        }

        if(decoded) {
            operations->setNewGrade(grade);
        }
        return;
    }
}

void BleWriteObserverHub::observeZwiftSyncRxWriteMessage3F(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
    LOG(" -> observeZwiftSyncRxWriteMessage3F");
#endif

    // Restrict decoding to Message ID 0x3F.
    if(length < 2 || data[0] != 0x3F) {
        return;
    }

    size_t outerOffset = 1;

    while(outerOffset < length) {
        uint64_t outerKey = 0;

        if(!readProtobufVarint(data, length, outerOffset, outerKey) ||
           outerKey == 0) {
            return;
        }

        const uint32_t fieldNumber =
            static_cast<uint32_t>(outerKey >> 3);
        const uint8_t wireType =
            static_cast<uint8_t>(outerKey & 0x07);

        // Outer field 4 (key 0x22) contains the nested control message.
        if(fieldNumber == 4 && wireType == 2) {
            uint64_t nestedLength64 = 0;

            if(!readProtobufVarint(
                    data,
                    length,
                    outerOffset,
                    nestedLength64)) {
                return;
            }

            if(nestedLength64 > length - outerOffset) {
                return;
            }

            const size_t nestedLength =
                static_cast<size_t>(nestedLength64);
            const uint8_t* nestedData = data + outerOffset;
            size_t nestedOffset = 0;

            while(nestedOffset < nestedLength) {
                uint64_t nestedKey = 0;

                if(!readProtobufVarint(
                        nestedData,
                        nestedLength,
                        nestedOffset,
                        nestedKey) ||
                        nestedKey == 0) {
                    return;
                }

                const uint32_t nestedFieldNumber =
                    static_cast<uint32_t>(nestedKey >> 3);
                const uint8_t nestedWireType =
                    static_cast<uint8_t>(nestedKey & 0x07);

                // Nested field 5 (key 0x28) contains road grade.
                if(nestedFieldNumber == 5 && nestedWireType == 0) {
                    uint64_t encodedGrade = 0;

                    if(!readProtobufVarint(
                            nestedData,
                            nestedLength,
                            nestedOffset,
                            encodedGrade)) {
                        return;
                    }

                    // Grade is ZigZag-encoded and scaled in units of 0.01%.
                    const int64_t rawGrade =
                        decodeProtobufZigZag64(encodedGrade);
                    const float grade =
                        static_cast<float>(rawGrade) / 100.0f;

                    operations->setNewGrade(grade);
                    return;
                }

                if(!skipProtobufField(
                        nestedData,
                        nestedLength,
                        nestedOffset,
                        nestedWireType)) {
                    return;
                }
            }

            // The complete nested field has been inspected.
            outerOffset += nestedLength;
            continue;
        }

        if(!skipProtobufField(
                data,
                length,
                outerOffset,
                wireType)) {
            return;
        }
    }
}

void BleWriteObserverHub::observeZwiftSyncRxWriteMessage04(const uint8_t* data, size_t length)
{
    if(data == nullptr || operations == nullptr) {
        return;
    }

#ifdef DEBUG
    LOG(" -> observeZwiftSyncRxWriteMessage04");
#endif

    // Restrict decoding to ZAP TRAINER_CONFIG_SET (0x04).
    if(length < 2 || data[0] != 0x04) {
        return;
    }

    size_t outerOffset = 1;

    while(outerOffset < length) {
        uint64_t outerKey = 0;

        if(!readProtobufVarint(data, length, outerOffset, outerKey) ||
           outerKey == 0) {
            return;
        }

        const uint32_t fieldNumber = static_cast<uint32_t>(outerKey >> 3);
        const uint8_t wireType = static_cast<uint8_t>(outerKey & 0x07);

        // HubCommand field 4 (key 0x22) contains SimulationParam.
        if(fieldNumber == 4 && wireType == 2) {
            uint64_t nestedLength64 = 0;

            if(!readProtobufVarint(
                    data,
                    length,
                    outerOffset,
                    nestedLength64)) {
                return;
            }

            if(nestedLength64 > length - outerOffset) {
                return;
            }

            const size_t nestedLength = static_cast<size_t>(nestedLength64);
            const uint8_t* nestedData = data + outerOffset;
            size_t nestedOffset = 0;

            while(nestedOffset < nestedLength) {
                uint64_t nestedKey = 0;

                if(!readProtobufVarint(
                        nestedData,
                        nestedLength,
                        nestedOffset,
                        nestedKey) ||
                   nestedKey == 0) {
                    return;
                }

                const uint32_t nestedFieldNumber = static_cast<uint32_t>(nestedKey >> 3);
                const uint8_t nestedWireType = static_cast<uint8_t>(nestedKey & 0x07);

                // SimulationParam field 2 (key 0x10) is ZigZag inclination
                // scaled in units of 0.01%.
                if(nestedFieldNumber == 2 && nestedWireType == 0) {
                    uint64_t encodedGrade = 0;

                    if(!readProtobufVarint(
                            nestedData,
                            nestedLength,
                            nestedOffset,
                            encodedGrade)) {
                        return;
                    }

                    const int64_t rawGrade = decodeProtobufZigZag64(encodedGrade);
                    const float grade = static_cast<float>(rawGrade) / 100.0f;

                    operations->setNewGrade(grade);
                    return;
                }

                if(!skipProtobufField(
                        nestedData,
                        nestedLength,
                        nestedOffset,
                        nestedWireType)) {
                    return;
                }
            }

            outerOffset += nestedLength;
            continue;
        }

        if(!skipProtobufField(
                data,
                length,
                outerOffset,
                wireType)) {
            return;
        }
    }
}
