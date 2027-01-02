/** @file
 *  @brief GATT service, report publication, and authenticated connection lifecycle.
 */

#include "BattMonBle.h"
#include "Ota.h"
#include "BatteryEstimate.h"
#include "SharedSettings.h"
#include "AlertJournal.h"
#include "AlertProtocol.h"
#include "ModuleName.h"
#include "ChargeTime.h"
#include "MonitorClock.h"
#include "Pairings.h"

#include <Arduino.h>
#include <BLEDevice.h>
#include <atomic>
#include <esp_mac.h>
#include <esp_timer.h>

namespace battmonBle {
namespace {
constexpr char serviceId[] = "6fc1c0a0-38de-4be4-bc17-c459c77d9960";  ///< Advertised service UUID.
constexpr char reportId[] = "6fc1c0a1-38de-4be4-bc17-c459c77d9960";  ///< Read and notify characteristic UUID.
constexpr char settingsId[] = "6fc1c0a2-38de-4be4-bc17-c459c77d9960";  ///< Settings characteristic UUID.
constexpr char alertsId[] = "6fc1c0a3-38de-4be4-bc17-c459c77d9960";
constexpr char nameId[] = "6fc1c0a4-38de-4be4-bc17-c459c77d9960";
constexpr char otaId[] = "6fc1c0a6-38de-4be4-bc17-c459c77d9960";
constexpr char phonesId[] = "6fc1c0a5-38de-4be4-bc17-c459c77d9960";
using Address = AlertJournal::Address;
using Directory = PhoneDirectory<Address, AlertJournal::maxPeers>;
Directory directory;
std::atomic<bool> reenrolled{false};
std::atomic<bool> removing{false};
ClearStatus localStatus = ClearStatus::Idle;
constexpr size_t maxConnections = 5;
static_assert(maxConnections <= CONFIG_BT_ACL_CONNECTIONS, "Increase the Bluetooth link capacity");
static_assert(maxConnections + 1 <= CONFIG_BT_CTRL_BLE_MAX_ACT, "Reserve one BLE activity for advertising");
static_assert(maxConnections <= AlertJournal::maxPeers, "Allow a bond for each connected device");
constexpr int64_t secondUs = 1000000;  ///< Microseconds per second.
constexpr int64_t reconnectWindowUs = 5 * secondUs;
constexpr int64_t pauseTimeoutUs = 250000;
constexpr int64_t pairingDurationUs = 120 * secondUs;  ///< Lifetime of one locally opened window.
/// Time allowed to verify a connection by writing the protected subscription descriptor.
constexpr int64_t subscribeTimeoutUs = 15 * secondUs;
/// Extra time to enter a passkey, bounded by the local enrollment deadline.
constexpr int64_t passkeyTimeoutUs = 60 * secondUs;
constexpr uint16_t noConnection = UINT16_MAX;  ///< Peer ID before connect and after disconnect.

/**
 * @brief Number of bytes in a version 1 report.
 *
 * The little-endian frame fits one notification at the default ATT MTU.
 * The Android decoder uses the same layout.
 *
 * | Offset | Field |
 * | ------ | ----- |
 * | 0 | Protocol version |
 * | 1 | Bits 0 through 4 mark voltage, current, power, charge and runtime as present. Bit 5 marks an unmeasured gap and bit 6 marks reserve reached. Bit 7 marks low charge. |
 * | 2 | Charge direction in bits 0–6. Bit 7 marks a voltage estimate. |
 * | 3 | Voltage warning (0 clear, 1 low, 2 high) |
 * | 4 | Voltage in millivolts, unsigned 16-bit |
 * | 6 | Current in hundredths of an ampere, signed 16-bit |
 * | 8 | Power in milliwatts, signed 32-bit |
 * | 12 | Charge in hundredths of a percent, unsigned 16-bit |
 * | 14 | With flag 4, runtime in hundredths of an hour. Otherwise, charging uses bit 31 and minutes to full. Idle uses bit 30 and the extended poll interval in seconds. |
 */
constexpr size_t frameSize = 18;

/// Indices shared by the attribute table and Bluedroid's returned handles.
enum Attribute {
    Service,              ///< Primary BattMon service.
    Declaration,          ///< Report characteristic properties.
    ReportValue,          ///< Latest committed battery report.
    Subscription,         ///< Client notification configuration descriptor.
    SettingsDeclaration,  ///< Settings characteristic properties.
    SettingsValue,        ///< Protected battery configuration.
    AlertsDeclaration,    ///< Per-phone pending warning IDs and acknowledgements.
    AlertsValue,
    NameDeclaration,
    NameValue,
    PhonesDeclaration,
    PhonesValue,
    OtaDeclaration,
    OtaValue,
    AttributeCount        ///< Number of entries expected from Bluedroid.
};
/// State of the report characteristic update.
enum class AttributeUpdate {
    Idle,     ///< Ready for the next submission.
    Pending,  ///< Publishing a real sample.
    Checking, ///< Link timeout check only. Do not mark an old sample as fresh.
    Retry     ///< Resubmit after a failed update.
};

ModuleName moduleName;   ///< Owned by the measurement loop.
char deviceName[16] = "BattMon";  ///< Boot-lifetime name initialized from the Bluetooth MAC.

/// Protects enrollment, advertising, link count and requests shared between tasks.
portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
int64_t pairingDeadlineUs = 0;        ///< Monotonic time when enrollment closes, or zero when canceled.
uint32_t pairingPasskey = noPasskey;  ///< Display code for the current enrollment attempt.
// Only the loop starts/stops advertising. Callbacks report completion and
// link changes. Count links from CONNECT, including pre-authentication links.
enum class Advertising { WaitingForReport, Ready, Starting, Running, Stopping, Paused };
Advertising advertisingState = Advertising::WaitingForReport;
unsigned connected = 0;
int64_t startRetryUs = 0;
int64_t stayAwakeUntilUs = 0;
bool stopOutstanding = false;  // A late stop event must never confirm a later pause.
std::atomic<bool> deferredReport{false}; // Only re-send if removal actually interrupted a report.
uint8_t latestFrame[frameSize]{1};    ///< Latest loop-owned frame. Bluedroid copies it on submission.
bool reportDirty = false;              ///< Loop-owned flag for a report awaiting submission.
std::atomic<uint16_t> reportHandle{0};  ///< Callback publishes the handle to the loop once allocated.
std::atomic<AttributeUpdate> attributeUpdate{AttributeUpdate::Idle};  ///< Coordinates one async update.
std::atomic<bool> awaitingSubscription{false};  ///< Keep checking the peer until verified or disconnected.

// The native table stores pointers to these byte buffers. Keep them alive for
// asynchronous registration and fill the 128-bit UUIDs before registering.
uint16_t primaryUuid = ESP_GATT_UUID_PRI_SERVICE;  ///< Primary service declaration type.
uint16_t declarationUuid = ESP_GATT_UUID_CHAR_DECLARE;  ///< Characteristic declaration type.
uint16_t subscriptionUuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;  ///< Subscription descriptor type.
/// The report characteristic supports reads and notifications.
uint8_t reportProperties = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
uint8_t serviceUuid[16]{};  ///< Binary service UUID in Bluetooth byte order.
uint8_t reportUuid[16]{};   ///< Binary report UUID in Bluetooth byte order.
uint8_t nameUuid[16]{};
uint8_t otaUuid[16]{};
uint8_t phonesUuid[16]{};
uint8_t alertsUuid[16]{};
uint8_t settingsUuid[16]{};  ///< Binary settings UUID in Bluetooth byte order.
/// Phones can read the current settings and write a replacement with a response.
uint8_t readWriteProperties = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_WRITE;
uint8_t initialFrame[frameSize]{1};  ///< Version 1 with every field unavailable until first publication.
uint8_t initialSubscription[2]{};   ///< Disabled subscription at registration.

/**
 * @brief GATT database for protected report reads and per-connection subscriptions.
 *
 * Bluedroid handles reads of the committed report. The application handles
 * the Client Characteristic Configuration Descriptor so each new connection
 * starts with notifications disabled.
 */
const esp_gatts_attr_db_t attributes[] = {
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&primaryUuid), ESP_GATT_PERM_READ,
                          sizeof(serviceUuid), sizeof(serviceUuid), serviceUuid}},
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &reportProperties}},
    {{ESP_GATT_AUTO_RSP}, {sizeof(reportUuid), reportUuid, ESP_GATT_PERM_READ_ENC_MITM,
                          sizeof(initialFrame), sizeof(initialFrame), initialFrame}},
    {{ESP_GATT_RSP_BY_APP}, {2, reinterpret_cast<uint8_t*>(&subscriptionUuid),
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            sizeof(initialSubscription), sizeof(initialSubscription), initialSubscription}},
    // Append the settings characteristic so existing report and CCCD handles stay stable.
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &readWriteProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(settingsUuid), settingsUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            sizeof(SharedSettings), 0, nullptr}},
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &readWriteProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(alertsUuid), alertsUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            alertProtocol::frameSize, 0, nullptr}},
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &readWriteProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(nameUuid), nameUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            ModuleName::maxPacket, 0, nullptr}},
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &readWriteProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(phonesUuid), phonesUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            Directory::maxBytes, 0, nullptr}},
    {{ESP_GATT_AUTO_RSP}, {2, reinterpret_cast<uint8_t*>(&declarationUuid), ESP_GATT_PERM_READ,
                          1, 1, &readWriteProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(otaUuid), otaUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            ota::maxPacket, 0, nullptr}},
};
static_assert(sizeof(attributes) / sizeof(attributes[0]) == AttributeCount, "Invalid GATT table");

// GAP and GATTS events run on the Bluedroid callback task. The measurement
// loop inspects link IDs, sessions and addresses only while holding stateLock.
uint16_t handles[AttributeCount]{};  ///< Native handles returned at attribute table creation.
bool serviceStarted = false;       ///< The service can answer GATT discovery once set.
bool hasReport = false;             ///< The first report commit is complete and advertising can start.
/// Link state lives on the Bluetooth task. A connection ID can be reused.
struct Peer {
    uint16_t id = noConnection;         ///< Native connection ID used for GATT responses and reports.
    esp_bd_addr_t address{};           ///< Remote address used to request physical link teardown.
    int64_t subscribeDeadlineUs = 0;   ///< Deadline for a descriptor write, or zero once verified.
    int64_t enrollmentDeadlineUs = 0;  ///< Window captured at passkey display, or zero with no pending bond.
    bool subscribed = false;           ///< Latest accepted notification setting for this connection.
    uint32_t session = 0;
};
uint32_t nextSession = 0;
Peer peers[maxConnections];
std::atomic<bool> bondsChanged{true};
int64_t retryBondsAt = 0;  ///< Loop-owned deadline for retrying the bond directory.
bool alertsSaved = false;  ///< Avoid sleeping with a failed alert journal write.

void enableAdvertising() {
    portENTER_CRITICAL(&stateLock);
    if (advertisingState == Advertising::WaitingForReport) advertisingState = Advertising::Ready;
    portEXIT_CRITICAL(&stateLock);
}

void serviceAdvertising(int64_t now) {
    portENTER_CRITICAL(&stateLock);
    const bool start = !removing && connected < maxConnections && now >= startRetryUs &&
                       (advertisingState == Advertising::Ready || advertisingState == Advertising::Starting);
    if (start) {
        advertisingState = Advertising::Starting;
        // The Arduino wrapper does not return a status for an enqueue failure.
        startRetryUs = now + secondUs;
    }
    portEXIT_CRITICAL(&stateLock);
    if (start) BLEDevice::startAdvertising();
}

Peer* findPeer(uint16_t connection) {
    for (Peer& peer : peers) {
        if (peer.id == connection) return &peer;
    }
    return nullptr;
}

Peer* findAddress(const uint8_t* address) {
    for (Peer& peer : peers) {
        if (peer.id != noConnection && !memcmp(peer.address, address, sizeof(peer.address))) return &peer;
    }
    return nullptr;
}

void checkSubscriptionDeadlines() {
    for (const Peer& peer : peers) {
        if (peer.subscribeDeadlineUs) {
            awaitingSubscription = true;
            return;
        }
    }
    awaitingSubscription = false;
}

// A request carries the authenticated caller's address. The phone cannot
// select another phone's pending alerts by sending a different payload.
struct Request {
    esp_gatt_if_t interface;
    uint16_t connection;
    uint32_t transaction;
    uint16_t offset;
    bool write;
    Attribute attribute;
    uint16_t length;
    esp_bd_addr_t address;
    uint8_t value[ota::maxPacket];
    uint32_t session;
};
// Only the measurement loop owns this operation. GAP reports completion
// under stateLock so an unrelated callback cannot acknowledge a deletion.
struct Removal {
    bool all;
    bool started;
    Address target;
    Request caller;
    int64_t deadline;
    int64_t retryAt;
};
Removal removal{};
enum class Erase { Idle, Sent, Success, Failure };
Erase eraseState = Erase::Idle;
Address erasing{};
static_assert(ModuleName::maxPacket <= sizeof(SharedSettings) && alertProtocol::frameSize <= sizeof(SharedSettings), "Increase request buffer");

// ATT transactions are serialized per connection, but multiple devices may read or
// write concurrently. Move flash work out of the Bluedroid callback.
struct RequestSlot {
    bool pending = false;
    Request request{};
};
RequestSlot requests[maxConnections];  // Shared under stateLock.

void queueRequest(esp_gatt_if_t interface, const esp_ble_gatts_cb_param_t& data, bool write) {
    const uint16_t handle = write ? data.write.handle : data.read.handle;
    const Attribute attribute = handle == handles[SettingsValue] ? SettingsValue :
                                handle == handles[OtaValue] ? OtaValue :
                                handle == handles[PhonesValue] ? PhonesValue :
                                handle == handles[AlertsValue] ? AlertsValue : NameValue;
    if (handle != handles[attribute]) return;
    if (write ? !data.write.need_rsp : !data.read.need_rsp) return;
    const uint16_t connection = write ? data.write.conn_id : data.read.conn_id;
    const uint32_t transaction = write ? data.write.trans_id : data.read.trans_id;
    const uint16_t offset = write ? data.write.offset : data.read.offset;
    const size_t maximum = attribute == OtaValue ? ota::maxPacket :
                           attribute == AlertsValue ? alertProtocol::frameSize :
                           attribute == PhonesValue ? (write ? Directory::commandBytes : Directory::maxBytes) :
                           attribute == NameValue ? ModuleName::maxPacket : sizeof(SharedSettings);
    const uint16_t length = write ? data.write.len : 0;
    Peer* peer = findPeer(connection);
    esp_gatt_status_t status = ESP_GATT_OK;
    if (!peer || !peer->subscribed || peer->enrollmentDeadlineUs) {
        status = ESP_GATT_INSUF_AUTHORIZATION;
    } else if (removing) {
        status = ESP_GATT_BUSY;
    } else if (write && data.write.is_prep) {
        status = ESP_GATT_REQ_NOT_SUPPORTED;
    } else if (offset > maximum || (write && offset != 0)) {
        status = ESP_GATT_INVALID_OFFSET;
    } else if (write && (length > maximum || !length ||
               (attribute != OtaValue && attribute != NameValue && attribute != SettingsValue && length != maximum))) {
        status = ESP_GATT_INVALID_ATTR_LEN;
    } else {
        Request request{interface, connection, transaction, offset, write, attribute, length, {}, {}, peer->session};
        memcpy(request.address, peer->address, sizeof(request.address));
        if (write) memcpy(request.value, data.write.value, length);
        RequestSlot& slot = requests[peer - peers];
        portENTER_CRITICAL(&stateLock);
        if (slot.pending) {
            status = ESP_GATT_BUSY;
        } else {
            slot.request = request;
            slot.pending = true;
        }
        portEXIT_CRITICAL(&stateLock);
    }
    if (status != ESP_GATT_OK) {
        esp_ble_gatts_send_response(interface, connection, transaction, status, nullptr);
    }
}

/** @brief Disable notifications and keep requesting teardown until Bluedroid reports disconnect. */
void disconnectPeer(Peer& peer) {
    peer.subscribed = false;
    peer.subscribeDeadlineUs = esp_timer_get_time();
    awaitingSubscription = true;
    esp_ble_gap_disconnect(peer.address);
}

/**
 * @brief Admit a new bond only when authentication completes in the same local window.
 *
 * A previously bonded phone can verify its connection through the protected
 * subscription descriptor without a new passkey.
 * @param event GAP event identifying the pairing stage.
 * @param data Event-specific passkey or authentication information.
 */
void handleGap(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* data) {
    if (event == ESP_GAP_BLE_ADV_START_COMPLETE_EVT) {
        portENTER_CRITICAL(&stateLock);
        if (advertisingState == Advertising::Starting && data->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            advertisingState = Advertising::Running;
            stayAwakeUntilUs = esp_timer_get_time() + reconnectWindowUs;
        }
        portEXIT_CRITICAL(&stateLock);
        return;
    }
    if (event == ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT) {
        portENTER_CRITICAL(&stateLock);
        stopOutstanding = false;
        if (advertisingState == Advertising::Stopping) {
            advertisingState = data->adv_stop_cmpl.status == ESP_BT_STATUS_SUCCESS
                                   ? Advertising::Paused : Advertising::Ready;
        }
        portEXIT_CRITICAL(&stateLock);
        return;
    }
    if (event == ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT || event == ESP_GAP_BLE_CLEAR_BOND_DEV_COMPLETE_EVT) {
        if (event == ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT) {
            const auto& result = data->remove_bond_dev_cmpl;
            portENTER_CRITICAL(&stateLock);
            if (eraseState == Erase::Sent && !memcmp(result.bd_addr, erasing.bytes, sizeof(erasing.bytes))) {
                eraseState = result.status == ESP_BT_STATUS_SUCCESS ? Erase::Success : Erase::Failure;
            }
            portEXIT_CRITICAL(&stateLock);
        }
        bondsChanged = true;
        return;
    }
    if (event != ESP_GAP_BLE_PASSKEY_NOTIF_EVT && event != ESP_GAP_BLE_AUTH_CMPL_EVT) return;
    const bool passkeyEvent = event == ESP_GAP_BLE_PASSKEY_NOTIF_EVT;
    if (!passkeyEvent && data->ble_security.auth_cmpl.success) bondsChanged = true;
    Peer* link = findAddress(passkeyEvent ? data->ble_security.key_notif.bd_addr
                                         : data->ble_security.auth_cmpl.bd_addr);
    if (!link) return;
    Peer& peer = *link;
    if (passkeyEvent) {
        const int64_t now = esp_timer_get_time();  ///< Passkey notification time in microseconds.
        portENTER_CRITICAL(&stateLock);
        const bool windowOpen = now < pairingDeadlineUs && pairingPasskey == noPasskey;  ///< Local enrollment is still permitted.
        if (windowOpen) {
            peer.enrollmentDeadlineUs = pairingDeadlineUs;
            pairingPasskey = data->ble_security.key_notif.passkey;
        }
        portEXIT_CRITICAL(&stateLock);
        if (windowOpen) {
            peer.subscribeDeadlineUs = now + passkeyTimeoutUs;
        } else {
            disconnectPeer(peer);
        }
    } else if (event == ESP_GAP_BLE_AUTH_CMPL_EVT && peer.enrollmentDeadlineUs != 0) {
        const auto& result = data->ble_security.auth_cmpl;  ///< Authentication outcome and peer address.
        const int64_t now = esp_timer_get_time();  ///< Authentication completion time in microseconds.
        portENTER_CRITICAL(&stateLock);
        /// Authentication succeeded within the original enrollment and passkey deadlines.
        const bool accepted = result.success && peer.enrollmentDeadlineUs == pairingDeadlineUs &&
                              now < pairingDeadlineUs && now < peer.subscribeDeadlineUs;
        if (peer.enrollmentDeadlineUs == pairingDeadlineUs) {
            pairingPasskey = noPasskey;
            if (accepted) {
                reenrolled = true;
                pairingDeadlineUs = 0;
            }
        }
        portEXIT_CRITICAL(&stateLock);
        peer.enrollmentDeadlineUs = 0;
        if (accepted) {
            peer.subscribeDeadlineUs = now + subscribeTimeoutUs;
        } else {
            if (result.success) {
                esp_bd_addr_t bondedAddress;  ///< Address of the out-of-window bond to remove.
                memcpy(bondedAddress, result.bd_addr, sizeof(bondedAddress));
                esp_ble_remove_bond_device(bondedAddress);
            }
            disconnectPeer(peer);
        }
    }
}

/// Return the notification setting for the requesting link.
/// @param interface GATT server interface used for the reply.
/// @param data Bluedroid read event containing the requested descriptor and offset.
void readSubscription(esp_gatt_if_t interface, const esp_ble_gatts_cb_param_t& data) {
    const auto& request = data.read;  ///< Read parameters for this ATT transaction.
    if (request.handle != handles[Subscription] || !request.need_rsp) {
        return;
    }
    if (request.offset > sizeof(initialSubscription)) {
        esp_ble_gatts_send_response(interface, request.conn_id, request.trans_id,
                                    ESP_GATT_INVALID_OFFSET, nullptr);
        return;
    }
    esp_gatt_rsp_t response{};  ///< Descriptor bytes from the requested offset, initially disabled.
    response.attr_value.handle = request.handle;
    response.attr_value.offset = request.offset;
    response.attr_value.len = sizeof(initialSubscription) - request.offset;
    const Peer* peer = findPeer(request.conn_id);
    if (request.offset == 0 && peer && peer->subscribed) {
        response.attr_value.value[0] = 1;
    }
    esp_ble_gatts_send_response(interface, request.conn_id, request.trans_id, ESP_GATT_OK, &response);
}

/**
 * @brief Apply an authenticated subscription write to the active connection.
 *
 * The characteristic supports notifications. The descriptor accepts 0x0000
 * to disable them and 0x0001 to enable them.
 * @param interface GATT server interface used for the reply.
 * @param data Bluedroid write event containing the descriptor value.
 */
void writeSubscription(esp_gatt_if_t interface, const esp_ble_gatts_cb_param_t& data) {
    const auto& request = data.write;  ///< Descriptor write parameters and payload.
    if (request.handle != handles[Subscription]) {
        return;
    }
    esp_gatt_status_t status = ESP_GATT_OK;  ///< ATT result of validating the subscription.
    Peer* peer = findPeer(request.conn_id);
    if (removing || !peer || peer->enrollmentDeadlineUs != 0 ||
        (peer->subscribeDeadlineUs != 0 && esp_timer_get_time() >= peer->subscribeDeadlineUs)) {
        status = ESP_GATT_INSUF_AUTHORIZATION;
    } else if (request.is_prep) {
        status = ESP_GATT_REQ_NOT_SUPPORTED;
    } else if (request.offset != 0) {
        status = ESP_GATT_INVALID_OFFSET;
    } else if (request.len != 2) {
        status = ESP_GATT_INVALID_ATTR_LEN;
    } else if (request.value[0] > 1 || request.value[1] != 0) {
        status = ESP_GATT_CCC_CFG_ERR;
    } else {
        // An accepted write to this MITM-protected descriptor also verifies
        // a bonded reconnect, which does not need a new passkey event.
        peer->subscribed = request.value[0] != 0;
        peer->subscribeDeadlineUs = 0;
        if (peer->subscribed) bondsChanged = true;
        checkSubscriptionDeadlines();
    }
    if (request.need_rsp) {
        esp_ble_gatts_send_response(interface, request.conn_id, request.trans_id, status, nullptr);
    }
}

/**
 * @brief Handle a report commit on the task that owns the peer state.
 *
 * Timeout checks also run through this callback. When the peer is subscribed,
 * the outgoing frame is copied from the committed GATT value before another
 * update can begin.
 * @param interface GATT server interface used to notify the subscribed phone.
 */
void reportUpdated(esp_gatt_if_t interface) {
    if (!hasReport) {
        hasReport = true;
        if (serviceStarted) {
            enableAdvertising();
        }
    }
    const int64_t now = esp_timer_get_time();
    const uint8_t* value = nullptr;
    uint16_t length = 0;
    const bool fresh = attributeUpdate == AttributeUpdate::Pending &&
                       esp_ble_gatts_get_attr_value(handles[ReportValue], &length, &value) == ESP_GATT_OK &&
                       length == frameSize && value;
    for (Peer& peer : peers) {
        if (peer.id == noConnection) continue;
        if (peer.subscribeDeadlineUs && (now >= peer.subscribeDeadlineUs ||
            (peer.enrollmentDeadlineUs && pairingSeconds() == 0))) {
            disconnectPeer(peer);
        } else if (fresh && peer.subscribed) {
            if (removing) {
                deferredReport = true;
                continue;
            }
            uint8_t frame[frameSize];
            memcpy(frame, value, sizeof(frame));
            esp_ble_gatts_send_indicate(interface, peer.id, handles[ReportValue], sizeof(frame), frame, false);
        }
    }
}

/// Dispatch service, connection, and attribute events on the Bluetooth task.
/// @param event GATT server event selecting the callback parameters.
/// @param interface Registered server interface for this event.
/// @param data Bluedroid-owned parameters for the current callback.
void handleGatts(esp_gatts_cb_event_t event, esp_gatt_if_t interface, esp_ble_gatts_cb_param_t* data) {
    switch (event) {
        case ESP_GATTS_REG_EVT:
            if (data->reg.status == ESP_GATT_OK) {
                esp_ble_gatts_create_attr_tab(attributes, interface, AttributeCount, 0);
            }
            break;
        case ESP_GATTS_CREAT_ATTR_TAB_EVT:
            if (data->add_attr_tab.status == ESP_GATT_OK && data->add_attr_tab.num_handle == AttributeCount) {
                memcpy(handles, data->add_attr_tab.handles, sizeof(handles));
                esp_ble_gatts_start_service(handles[Service]);
                reportHandle = handles[ReportValue];
            }
            break;
        case ESP_GATTS_START_EVT:
            serviceStarted = data->start.status == ESP_GATT_OK;
            if (serviceStarted && hasReport) {
                enableAdvertising();
            }
            break;
        case ESP_GATTS_CONNECT_EVT: {
            Peer* peer = findPeer(noConnection);
            portENTER_CRITICAL(&stateLock);
            ++connected;
            if (peer) {
                peer->id = data->connect.conn_id;
                peer->session = ++nextSession;
                memcpy(peer->address, data->connect.remote_bda, sizeof(peer->address));
            }
            // A new link stops connectable advertising. If a pause is in
            // progress let its completion arrive before restarting.
            if (advertisingState != Advertising::Stopping) advertisingState = Advertising::Ready;
            startRetryUs = 0;
            portEXIT_CRITICAL(&stateLock);
            if (!peer || removing) {
                esp_ble_gap_disconnect(data->connect.remote_bda);
                break;
            }
            peer->subscribeDeadlineUs = esp_timer_get_time() + subscribeTimeoutUs;
            awaitingSubscription = true;
            break;
        }
        case ESP_GATTS_DISCONNECT_EVT: {
            Peer* peer = findPeer(data->disconnect.conn_id);
            portENTER_CRITICAL(&stateLock);
            if (connected) --connected;
            stayAwakeUntilUs = esp_timer_get_time() + reconnectWindowUs;
            if (peer) {
                requests[peer - peers].pending = false;
                if (peer->enrollmentDeadlineUs && peer->enrollmentDeadlineUs == pairingDeadlineUs) {
                    pairingPasskey = noPasskey;
                }
                *peer = Peer{};
            }
            portEXIT_CRITICAL(&stateLock);
            if (!peer) break;
            checkSubscriptionDeadlines();
            break;
        }
        case ESP_GATTS_READ_EVT:
            if (data->read.handle == handles[Subscription]) readSubscription(interface, *data);
            else queueRequest(interface, *data, false);
            break;
        case ESP_GATTS_WRITE_EVT:
            if (data->write.handle == handles[Subscription]) writeSubscription(interface, *data);
            else queueRequest(interface, *data, true);
            break;
        case ESP_GATTS_SET_ATTR_VAL_EVT:
            if (data->set_attr_val.attr_handle == handles[ReportValue]) {
                if (data->set_attr_val.status == ESP_GATT_OK) {
                    reportUpdated(interface);
                    attributeUpdate = AttributeUpdate::Idle;
                } else {
                    attributeUpdate = attributeUpdate == AttributeUpdate::Checking
                                          ? AttributeUpdate::Idle : AttributeUpdate::Retry;
                }
            }
            break;
        default:
            break;
    }
}

/// Encode a report field least significant byte first.
/// @param[out] field First destination byte in the report.
/// @param value Integer bits to encode, including the sign bits for signed fields.
/// @param width Number of low-order bytes to copy, either two or four.
void writeLittleEndian(uint8_t* field, uint32_t value, size_t width) {
    /// The byte index selects both the output position and the shift in the source value.
    for (size_t byte = 0; byte < width; ++byte) {
        field[byte] = static_cast<uint8_t>(value >> (8 * byte));
    }
}
// The loop owns the journal and bond directory. Bluedroid can report either
// the saved bond address or its resolved identity on a later connection.
// Keep only addresses in the directory, never duplicate bond keys in NVS.
AlertJournal journal;
Address identities[AlertJournal::maxPeers]{};
Address aliases[AlertJournal::maxPeers]{};
size_t identityCount = 0;

bool refreshBonds() {
    // Use static scratch space to avoid a large allocation on the Arduino stack.
    static esp_ble_bond_dev_t bonds[AlertJournal::maxPeers];
    memset(bonds, 0, sizeof(bonds));
    int count = esp_ble_get_bond_device_num();
    if (count < 0 || count > static_cast<int>(AlertJournal::maxPeers)) return false;
    if (count && esp_ble_get_bond_device_list(&count, bonds) != ESP_OK) return false;
    if (count != esp_ble_get_bond_device_num()) return false;

    Address unique[AlertJournal::maxPeers]{};
    const Address empty{};
    size_t size = 0;
    identityCount = 0;
    for (int i = 0; i < count; ++i) {
        const auto& bond = bonds[i];
        if (!memcmp(bond.bd_addr, empty.bytes, sizeof(Address))) return false;
        const auto& keys = bond.bond_key;
        const bool hasIdentity = (keys.key_mask & ESP_BLE_ID_KEY_MASK) &&
                                 memcmp(keys.pid_key.static_addr, empty.bytes, sizeof(Address));
        memcpy(aliases[i].bytes, bond.bd_addr, sizeof(Address));
        memcpy(identities[i].bytes, hasIdentity ? keys.pid_key.static_addr : bond.bd_addr, sizeof(Address));
        // A re-pair can leave two stack entries for the same phone.
        bool known = false;
        for (size_t j = 0; j < size; ++j) {
            if (!memcmp(unique[j].bytes, identities[i].bytes, sizeof(Address))) known = true;
        }
        if (!known) unique[size++] = identities[i];
    }
    memset(bonds, 0, sizeof(bonds));
    if (!journal.setPeers(unique, size)) return false;
    directory.update(unique, size, esp_random(), reenrolled.exchange(false));
    identityCount = count;
    return true;
}

const uint8_t* identityFor(const uint8_t* address) {
    for (size_t i = 0; i < identityCount; ++i) {
        if (!memcmp(address, aliases[i].bytes, sizeof(Address)) ||
            !memcmp(address, identities[i].bytes, sizeof(Address))) return identities[i].bytes;
    }
    return nullptr;
}

void recordAlerts(bool lowCharge, uint8_t voltage) {
    alertsSaved = journal.update(alertProtocol::mask(lowCharge, voltage));
    if (!alertsSaved) {
        Serial.println("Could not save pending alerts. Retrying on next sample.");
    }
}

void reply(const Request& request, esp_gatt_status_t status, const uint8_t* value = nullptr,
           size_t length = 0) {
    esp_gatt_rsp_t response{};
    if (value && request.offset > length) {
        esp_ble_gatts_send_response(request.interface, request.connection, request.transaction,
                                    ESP_GATT_INVALID_OFFSET, nullptr);
        return;
    }
    if (value) {
        response.attr_value.handle = handles[request.attribute];
        response.attr_value.offset = request.offset;
        response.attr_value.len = length - request.offset;
        memcpy(response.attr_value.value, value + request.offset, response.attr_value.len);
    }
    esp_ble_gatts_send_response(request.interface, request.connection, request.transaction,
                                status, value ? &response : nullptr);
}

bool callerConnected(const Request& request) {
    portENTER_CRITICAL(&stateLock);
    const Peer* peer = findPeer(request.connection);
    const bool match = peer && peer->session == request.session;
    portEXIT_CRITICAL(&stateLock);
    return match;
}

void finishRemoval(bool success) {
    portENTER_CRITICAL(&stateLock);
    eraseState = Erase::Idle;
    portEXIT_CRITICAL(&stateLock);
    removing = false;
    bondsChanged = true;
    if (removal.all) {
        localStatus = success ? ClearStatus::Cleared : ClearStatus::Failed;
    } else if (callerConnected(removal.caller)) {
        reply(removal.caller, success ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY);
    }
}

// Disconnect before deleting the link keys. A bond may have multiple saved
// aliases. Wait for each GAP completion, then re-enumerate and reconcile the
// durable alert journal before acknowledging the operation.
void serviceRemoval() {
    const int64_t now = esp_timer_get_time();
    if (now >= removal.deadline) return finishRemoval(false);
    if (now < removal.retryAt) return;
    removal.retryAt = now + 50000;
    portENTER_CRITICAL(&stateLock);
    const Erase status = eraseState;
    portEXIT_CRITICAL(&stateLock);
    if (status == Erase::Sent) return;
    if (status == Erase::Failure) return finishRemoval(false);
    if (!refreshBonds()) return;
    // Revalidate before changing anything. A pairing could have completed
    // between the original request and this pass through the measurement loop.
    if (!removal.all && !removal.started) {
        const auto& request = removal.caller;
        Address target{};
        if (!callerConnected(request) ||
            directory.select(identityFor(request.address), request.value, request.length, target) !=
                Directory::Result::Ok ||
            memcmp(&target, &removal.target, sizeof(target))) return finishRemoval(false);
    }

    Address kick[maxConnections]{};
    size_t count = 0;
    bool unknownLink = false;
    portENTER_CRITICAL(&stateLock);
    for (const Peer& peer : peers) {
        if (peer.id == noConnection || (!removal.all && peer.session == removal.caller.session)) continue;
        const uint8_t* id = identityFor(peer.address);
        if (!removal.all && !id) {
            unknownLink = true;
            break;
        }
        if (removal.all || !memcmp(id, removal.target.bytes, sizeof(Address))) {
            memcpy(kick[count++].bytes, peer.address, sizeof(Address));
        }
    }
    portEXIT_CRITICAL(&stateLock);
    // A connecting peer can precede the bond directory. Never guess whom
    // to disconnect. Retry until resolved or the operation times out.
    if (unknownLink) return;
    for (size_t i = 0; i < count; ++i) esp_ble_gap_disconnect(kick[i].bytes);
    if (count) return;

    for (size_t i = 0; i < identityCount; ++i) {
        if (!removal.all && memcmp(identities[i].bytes, removal.target.bytes, sizeof(Address))) continue;
        // Allow time for the controller's directory to reflect the event.
        if (status == Erase::Success && !memcmp(aliases[i].bytes, erasing.bytes, sizeof(Address))) return;
        portENTER_CRITICAL(&stateLock);
        erasing = aliases[i];
        eraseState = Erase::Sent;
        portEXIT_CRITICAL(&stateLock);
        removal.started = true;
        if (esp_ble_remove_bond_device(erasing.bytes) != ESP_OK) finishRemoval(false);
        return;
    }
    finishRemoval(true);
}

void servePhones(const Request& request) {
    if (!refreshBonds()) return reply(request, ESP_GATT_ERR_UNLIKELY);
    const uint8_t* caller = identityFor(request.address);
    if (!request.write) {
        uint8_t list[Directory::maxBytes]{};
        const size_t size = directory.encode(caller, list);
        if (!size) return reply(request, ESP_GATT_INSUF_AUTHORIZATION);
        return reply(request, ESP_GATT_OK, list, size);
    }
    Address target{};
    switch (directory.select(caller, request.value, request.length, target)) {
        case Directory::Result::Invalid: return reply(request, ESP_GATT_INVALID_PDU);
        case Directory::Result::Denied: return reply(request, ESP_GATT_INSUF_AUTHORIZATION);
        case Directory::Result::Stale: return reply(request, static_cast<esp_gatt_status_t>(0x9f));
        case Directory::Result::Ok: break;
    }
    if (!callerConnected(request)) return;
    if (pairingSeconds()) return reply(request, ESP_GATT_BUSY);
    removal = {false, false, target, request, esp_timer_get_time() + 10 * secondUs, 0};
    removing = true;
}

void serveAlerts(const Request& request) {
    const uint8_t* address = identityFor(request.address);
    if (!address) {
        // Bond storage can lag the authentication callback on a new pairing.
        bondsChanged = true;
        reply(request, ESP_GATT_INSUF_AUTHORIZATION);
        return;
    }
    uint32_t ids[3]{};
    if (request.write) {
        const bool saved = alertProtocol::decodeAck(request.value, alertProtocol::frameSize, ids) &&
                           journal.acknowledge(address, ids);
        reply(request, saved ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY);
    } else if (journal.pending(address, ids)) {
        uint8_t frame[alertProtocol::frameSize];
        alertProtocol::encode(frame, journal.activeMask(), ids);
        reply(request, ESP_GATT_OK, frame, sizeof(frame));
    } else {
        reply(request, ESP_GATT_ERR_UNLIKELY);
    }
}

/// Keep the stable service UUID and address. The scan response has room
/// for up to 24 UTF-8 bytes plus its Bluetooth length and type.
void updateAdvertisedName() {
    const char* name = *moduleName.value() ? moduleName.value() : deviceName;
    esp_ble_gap_set_device_name(name);
    BLEAdvertisementData response;
    response.setName(name);
    BLEDevice::getAdvertising()->setScanResponseData(response);
}
}  // namespace

void begin(const BatteryEstimate& estimate) {
    uint8_t address[6]{};  ///< Bluetooth MAC whose final two bytes distinguish this monitor.
    esp_read_mac(address, ESP_MAC_BT);
    snprintf(deviceName, sizeof(deviceName), "BattMon-%02X%02X", address[4], address[5]);
    if (!moduleName.restore()) Serial.println("Could not restore module name");
    BLEDevice::init(deviceName);
    // Reconcile a checkpoint taken between a warning transition and the last
    // journal write, before the first new sample can clear that warning.
    bondsChanged = !refreshBonds();
    recordAlerts(estimate.lowChargeWarning(), estimate.voltageWarning());
    BLEDevice::setMTU(247);  // 244-byte update packets with ATT response.
    BLEDevice::setCustomGapHandler(handleGap);

    BLESecurity security;  ///< Pairing, passkey display, and key exchange configuration.
    security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
    security.setCapability(ESP_IO_CAP_OUT);
    security.setKeySize();
    security.setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    security.setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    /// Instruct GAP to accept only the authentication mode configured above.
    uint8_t requireAuthenticatedPairing = ESP_BLE_ONLY_ACCEPT_SPECIFIED_AUTH_ENABLE;
    esp_ble_gap_set_security_param(ESP_BLE_SM_ONLY_ACCEPT_SPECIFIED_SEC_AUTH,
                                   &requireAuthenticatedPairing, sizeof(requireAuthenticatedPairing));

    BLEUUID service(serviceId);    ///< Parsed UUID for service registration and advertising.
    BLEUUID report(reportId);      ///< Parsed UUID for the report characteristic.
    BLEUUID alerts(alertsId);
    BLEUUID name(nameId);
    BLEUUID firmware(otaId);
    memcpy(otaUuid, firmware.getNative()->uuid.uuid128, sizeof(otaUuid));
    BLEUUID phones(phonesId);
    BLEUUID settings(settingsId);  ///< Parsed UUID for the settings characteristic.
    memcpy(serviceUuid, service.getNative()->uuid.uuid128, sizeof(serviceUuid));
    memcpy(reportUuid, report.getNative()->uuid.uuid128, sizeof(reportUuid));
    memcpy(nameUuid, name.getNative()->uuid.uuid128, sizeof(nameUuid));
    memcpy(phonesUuid, phones.getNative()->uuid.uuid128, sizeof(phonesUuid));
    memcpy(alertsUuid, alerts.getNative()->uuid.uuid128, sizeof(alertsUuid));
    memcpy(settingsUuid, settings.getNative()->uuid.uuid128, sizeof(settingsUuid));

    BLEAdvertisementData advertisement;  ///< Discovery flags and service UUID for passive scans.
    advertisement.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
    advertisement.setCompleteServices(service);
    auto* advertising = BLEDevice::getAdvertising();  ///< BLE library's advertising controller.
    advertising->setAdvertisementData(advertisement);
    updateAdvertisedName();
    advertising->setMinInterval(800);  // 500 ms, in 0.625 ms units.
    advertising->setMaxInterval(1200);
    BLEDevice::setCustomGattsHandler(handleGatts);
    if (esp_ble_gatts_app_register(0) != ESP_OK) {
        Serial.println("Could not register the BattMon BLE service");
    }
}

void publish(const Report& report, ChargeDirection direction) {
    recordAlerts(report.lowChargeWarning, report.voltageWarning);
    /// Versioned report with the supplied direction and all presence flags initially clear.
    uint8_t frame[frameSize]{1, 0, static_cast<uint8_t>(direction), report.voltageWarning};
    if (isfinite(report.voltage)) {
        frame[1] |= 1 << 0;
        writeLittleEndian(frame + 4, lroundf(report.voltage * 1000), 2);
    }
    if (isfinite(report.current)) {
        frame[1] |= 1 << 1;
        writeLittleEndian(frame + 6, lroundf(report.current * 100), 2);
    }
    if (isfinite(report.power)) {
        frame[1] |= 1 << 2;
        writeLittleEndian(frame + 8, lroundf(report.power * 1000), 4);
    }
    if (isfinite(report.chargePercent)) {
        frame[1] |= 1 << 3;
        if (report.voltageEstimate) frame[2] |= 0x80;
        writeLittleEndian(frame + 12, lround(report.chargePercent * 100), 2);
    }
    if (direction == ChargeDirection::Charging) {
        writeLittleEndian(frame + 14, chargeTime::encode(report.hoursToFull), 4);
    } else if (direction == ChargeDirection::Idle && report.pollSeconds > 30) {
        // Older receivers ignore this field while the runtime flag is clear.
        writeLittleEndian(frame + 14, 0x40000000u | report.pollSeconds, 4);
    } else if (isfinite(report.runtimeHours)) {
        frame[1] |= 1 << 4;
        writeLittleEndian(frame + 14, chargeTime::runtimeHundredths(report.runtimeHours), 4);
    }
    if (report.unmeasuredGap) {
        frame[1] |= 1 << 5;
    }
    if (report.lowChargeWarning) frame[1] |= 1 << 7;
    if (report.reserveReached) {
        frame[1] |= 1 << 6;
    }
    memcpy(latestFrame, frame, sizeof(frame));
    reportDirty = true;
}

void update() {
    /// Earliest monotonic time in microseconds for another timeout check or retry.
    static int64_t nextCheckUs = 0;
    const uint16_t handle = reportHandle.load();  ///< Report attribute handle, zero until registration.
    const int64_t now = esp_timer_get_time();  ///< Current monotonic time in microseconds.
    serviceAdvertising(now);
    if (!removing && deferredReport.exchange(false)) reportDirty = true;
    const AttributeUpdate state = attributeUpdate.load();  ///< Snapshot of the last submission's state.
    /// A timeout check or retry is due even if no new report has been queued.
    const bool checkDue = now >= nextCheckUs &&
                          (awaitingSubscription.load() || state == AttributeUpdate::Retry);
    if (handle == 0 || state == AttributeUpdate::Pending || state == AttributeUpdate::Checking ||
        (!reportDirty && !checkDue)) {
        return;
    }
    // Submit one attribute update at a time. Its completion event sends the
    // committed value, so an overlapping poll cannot advance the notification.
    const bool fresh = reportDirty || state == AttributeUpdate::Retry;
    reportDirty = false;
    nextCheckUs = now + secondUs;
    attributeUpdate = fresh ? AttributeUpdate::Pending : AttributeUpdate::Checking;
    if (esp_ble_gatts_set_attr_value(handle, sizeof(latestFrame), latestFrame) != ESP_OK) {
        attributeUpdate = fresh ? AttributeUpdate::Retry : AttributeUpdate::Idle;
    }
}

// The measurement loop owns pending reports and flash work. Only the
// Bluedroid callbacks change link count or confirm advertising transitions.
static bool readyForSleep(Advertising required) {
    if (ota::busy() || removing || reportDirty || attributeUpdate != AttributeUpdate::Idle || !alertsSaved ||
        bondsChanged || retryBondsAt) return false;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&stateLock);
    const bool ready = advertisingState == required && !stopOutstanding && !connected &&
                       now >= pairingDeadlineUs && now >= stayAwakeUntilUs;
    portEXIT_CRITICAL(&stateLock);
    return ready;
}

bool canSleep() { return readyForSleep(Advertising::Running); }

void cancelSleep() {
    portENTER_CRITICAL(&stateLock);
    if (advertisingState == Advertising::Paused || advertisingState == Advertising::Stopping) {
        advertisingState = Advertising::Ready;
        startRetryUs = 0;
    }
    portEXIT_CRITICAL(&stateLock);
    // update() restarts advertising when a link slot is free. A timed-out
    // stop remains outstanding until its callback, blocking further pauses.
}

bool pauseForSleep() {
    if (!canSleep()) return false;
    portENTER_CRITICAL(&stateLock);
    const bool stopping = advertisingState == Advertising::Running && !connected;
    if (stopping) {
        advertisingState = Advertising::Stopping;
        stopOutstanding = true;
    }
    portEXIT_CRITICAL(&stateLock);
    if (!stopping) return false;
    const int64_t deadline = esp_timer_get_time() + pauseTimeoutUs;
    if (esp_ble_gap_stop_advertising() != ESP_OK) {
        portENTER_CRITICAL(&stateLock);
        stopOutstanding = false;
        advertisingState = connected ? Advertising::Ready : Advertising::Running;
        stayAwakeUntilUs = esp_timer_get_time() + reconnectWindowUs;
        portEXIT_CRITICAL(&stateLock);
        return false;
    }
    while (esp_timer_get_time() < deadline) {
        portENTER_CRITICAL(&stateLock);
        const bool waiting = stopOutstanding;
        portEXIT_CRITICAL(&stateLock);
        if (!waiting) break;
        delay(1);
    }
    if (readyForSleep(Advertising::Paused)) {
        // A central can win a link just as GAP disables advertising. Send a
        // non-notifying GATT update through the callback queue after the stop
        // so that any earlier CONNECT event is visible before the final check.
        attributeUpdate = AttributeUpdate::Checking;
        if (esp_ble_gatts_set_attr_value(reportHandle.load(), sizeof(latestFrame), latestFrame) == ESP_OK) {
            while (attributeUpdate == AttributeUpdate::Checking && esp_timer_get_time() < deadline) {
                delay(1);
            }
            if (readyForSleep(Advertising::Paused)) return true;
        } else {
            attributeUpdate = AttributeUpdate::Idle;
        }
    }
    cancelSleep();
    return false;
}

bool shutdownForSleep() {
    if (!readyForSleep(Advertising::Paused)) {
        cancelSleep();
        return false;
    }
    BLEDevice::deinit(false);
    return true;
}

bool processRequests(BatteryEstimate& estimate, double (*measureRestedPercent)(uint8_t)) {
    bool ownerConnected = false;
    portENTER_CRITICAL(&stateLock);
    for (const Peer& peer : peers) {
        if (peer.id != noConnection && ota::ownedBy(peer.session)) ownerConnected = true;
    }
    const bool advertising = advertisingState == Advertising::Running || connected != 0;
    portEXIT_CRITICAL(&stateLock);
    ota::service(advertising && alertsSaved && !retryBondsAt && !bondsChanged, ownerConnected);
    if (removing) {
        serviceRemoval();
        return false;
    }
    if (bondsChanged.exchange(false) || (retryBondsAt && esp_timer_get_time() >= retryBondsAt)) {
        retryBondsAt = refreshBonds() ? 0 : esp_timer_get_time() + secondUs;
    }

    // Apply at most one configuration change before the next measurement.
    // Rotate first priority so a busy phone cannot starve another phone.
    static size_t nextSlot = 0;
    for (size_t i = 0; i < maxConnections; ++i) {
        RequestSlot& slot = requests[nextSlot];
        nextSlot = (nextSlot + 1) % maxConnections;
        Request request;
        portENTER_CRITICAL(&stateLock);
        const bool pending = slot.pending;
        if (pending) {
            request = slot.request;
            slot.pending = false;
        }
        portEXIT_CRITICAL(&stateLock);
        if (!pending || !callerConnected(request)) continue;
        if (request.attribute == OtaValue) {
            if (retryBondsAt || !identityFor(request.address)) {
                reply(request, ESP_GATT_INSUF_AUTHORIZATION);
            } else if (!request.write) {
                uint8_t info[9];
                ota::status(info);
                reply(request, ESP_GATT_OK, info, sizeof(info));
            } else if (request.value[0] == 1 && (ota::busy() || pairingSeconds())) {
                reply(request, ESP_GATT_BUSY);
            } else {
                const bool ok = (request.value[0] != 3 || alertsSaved) &&
                                ota::write(request.session, request.value, request.length);
                reply(request, ok ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY);
            }
            return false;
        }
        if (ota::busy() && request.write && request.attribute != AlertsValue) {
            reply(request, ESP_GATT_BUSY);
            return false;
        }
        if (request.attribute == PhonesValue) {
            servePhones(request);
            return false;
        } else if (request.attribute == NameValue) {
            if (request.write) {
                const bool saved = moduleName.apply(request.value, request.length);
                if (saved) updateAdvertisedName();
                reply(request, saved ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY);
                return saved;  // Fresh report prompts every subscriber to re-read the name.
            }
            uint8_t packet[ModuleName::maxPacket]{};
            const size_t size = moduleName.encode(packet);
            reply(request, ESP_GATT_OK, packet, size);
        } else if (request.attribute == AlertsValue) {
            serveAlerts(request);
        } else if (request.write) {
            BatterySettings settings{};
            // Reject stale and unversioned edits before sampling rested voltage
            // or touching flash. USB and BLE writes share this single loop.
            if (!SharedSettings::decode(request.value, request.length, estimate, settings)) {
                reply(request, static_cast<esp_gatt_status_t>(0x9c));
                return false;
            }
            // Application ATT errors distinguish a rejected starting point from
            // a transport failure or a failed flash commit on the phone.
            double restedPercent = NAN;
            if (settings.version >= 6 && settings.chargePercent100 == BatteryEstimate::restedCharge) {
                restedPercent = measureRestedPercent(settings.profile);
                if (!isfinite(restedPercent)) {
                    reply(request, static_cast<esp_gatt_status_t>(0x9d));
                    return false;
                }
            }
            if (settings.version >= 6 && !settings.detectionSeconds &&
                (settings.chargePercent100 == BatteryEstimate::waitForFull ||
                 (settings.chargePercent100 == BatteryEstimate::keepCharge && estimate.pending()))) {
                reply(request, static_cast<esp_gatt_status_t>(0x9e));
                return false;
            }
            const bool saved = estimate.applySettings(settings, monitorTimeUs(), restedPercent);
            reply(request, saved ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY);
            return saved;
        } else {
            const auto settings = SharedSettings::read(estimate);
            reply(request, ESP_GATT_OK, reinterpret_cast<const uint8_t*>(&settings), sizeof(settings));
        }
    }
    return false;
}

ClearStatus clearStatus() { return localStatus; }

bool clearPairings() {
    if (ota::busy() || removing) return false;
    stopPairing();
    removal = {true, false, {}, {}, esp_timer_get_time() + 15 * secondUs, 0};
    localStatus = ClearStatus::Clearing;
    removing = true;
    return true;
}

void startPairing() {
    if (ota::busy() || removing) return;
    /// Monotonic expiration time in microseconds for the new pairing window.
    const int64_t deadline = esp_timer_get_time() + pairingDurationUs;
    portENTER_CRITICAL(&stateLock);
    pairingPasskey = noPasskey;
    pairingDeadlineUs = deadline;
    portEXIT_CRITICAL(&stateLock);
}

void stopPairing() {
    portENTER_CRITICAL(&stateLock);
    pairingDeadlineUs = 0;
    pairingPasskey = noPasskey;
    portEXIT_CRITICAL(&stateLock);
}

uint32_t pairingSeconds() {
    portENTER_CRITICAL(&stateLock);
    const int64_t deadline = pairingDeadlineUs;  ///< Enrollment deadline copied under the lock.
    portEXIT_CRITICAL(&stateLock);
    const int64_t remaining = deadline - esp_timer_get_time();  ///< Microseconds until the window closes.
    return remaining > 0 ? (remaining + secondUs - 1) / secondUs : 0;
}

const char* identifier() { return deviceName; }
const char* displayName() { return moduleName.printableAscii() ? moduleName.value() : ""; }
uint32_t passkey() {
    portENTER_CRITICAL(&stateLock);
    const uint32_t value = pairingPasskey;  ///< Display code or noPasskey copied under the lock.
    portEXIT_CRITICAL(&stateLock);
    return value;
}

}  // namespace battmonBle
