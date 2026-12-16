/** @file
 *  @brief GATT service, report publication, and authenticated connection lifecycle.
 */

#include "BattMonBle.h"
#include "BatteryEstimate.h"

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
constexpr int64_t secondUs = 1000000;  ///< Microseconds per second.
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
 * | 1 | Bits 0 through 4 mark voltage, current, power, charge and runtime as present. Bit 5 marks an unmeasured gap and bit 6 marks reserve reached. |
 * | 2 | Charge direction |
 * | 3 | Reserved |
 * | 4 | Voltage in millivolts, unsigned 16-bit |
 * | 6 | Current in hundredths of an ampere, signed 16-bit |
 * | 8 | Power in milliwatts, signed 32-bit |
 * | 12 | Charge in hundredths of a percent, unsigned 16-bit |
 * | 14 | Runtime in hundredths of an hour, unsigned 32-bit |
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
    AttributeCount        ///< Number of entries expected from Bluedroid.
};
/// State of the report characteristic update.
enum class AttributeUpdate {
    Idle,     ///< Ready for the next submission.
    Pending,  ///< Waiting for Bluedroid to confirm the update.
    Retry     ///< Resubmit after a failed update.
};

char deviceName[16] = "BattMon";  ///< Boot-lifetime name initialized from the Bluetooth MAC.

/// Protects enrollment state and queued settings shared by the loop and Bluetooth tasks.
portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
int64_t pairingDeadlineUs = 0;        ///< Monotonic time when enrollment closes, or zero when canceled.
uint32_t pairingPasskey = noPasskey;  ///< Display code for the current enrollment attempt.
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
uint8_t settingsUuid[16]{};  ///< Binary settings UUID in Bluetooth byte order.
/// Phones can read the current settings and write a replacement with a response.
uint8_t settingsProperties = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_WRITE;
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
                          1, 1, &settingsProperties}},
    {{ESP_GATT_RSP_BY_APP}, {sizeof(settingsUuid), settingsUuid,
                            ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM,
                            sizeof(BatterySettings), 0, nullptr}},
};
static_assert(sizeof(attributes) / sizeof(attributes[0]) == AttributeCount, "Invalid GATT table");

// GAP and GATTS events run on the Bluedroid callback task. Only that task owns
// connection and subscription state, including when it queues notifications.
uint16_t handles[AttributeCount]{};  ///< Native handles returned at attribute table creation.
bool serviceStarted = false;       ///< The service can answer GATT discovery once set.
bool hasReport = false;             ///< The first report commit is complete and advertising can start.
/// State for the single active link, reset on disconnect.
struct Peer {
    uint16_t id = noConnection;         ///< Native connection ID used for GATT responses and reports.
    esp_bd_addr_t address{};           ///< Remote address used to request physical link teardown.
    int64_t subscribeDeadlineUs = 0;   ///< Deadline for a descriptor write, or zero once verified.
    int64_t enrollmentDeadlineUs = 0;  ///< Window captured at passkey display, or zero with no pending bond.
    bool subscribed = false;           ///< Latest accepted notification setting for this connection.
};
Peer peer;  ///< Owned by Bluedroid callbacks.

// Keep Preferences I/O and all access to the estimator on the measurement loop.
// ATT requests with responses are serialized by the single connected phone.
struct SettingsRequest {
    esp_gatt_if_t interface;  ///< GATT server interface that received the request.
    uint16_t connection;      ///< Connection ID for the response.
    uint32_t transaction;     ///< ATT transaction ID to echo in the response.
    uint16_t offset;          ///< First byte to read, always zero for a write.
    bool write;               ///< True to apply settings, false to read them.
    BatterySettings value;    ///< Copy of the phone's settings payload for a write.
};
SettingsRequest pendingSettings{};  ///< Request shared with the measurement loop under stateLock.
bool settingsPending = false;  ///< True while pendingSettings holds an unclaimed request.

/// Validate a settings operation before handing it to the measurement loop.
/// @param interface GATT server interface used for the reply.
/// @param data Bluedroid callback parameters valid during this event.
/// @param write Select the write event fields instead of the read fields.
void queueSettings(esp_gatt_if_t interface, const esp_ble_gatts_cb_param_t& data, bool write) {
    if (write ? !data.write.need_rsp : !data.read.need_rsp) {
        return;
    }
    const uint16_t connection = write ? data.write.conn_id : data.read.conn_id;  ///< Requesting link.
    const uint32_t transaction = write ? data.write.trans_id : data.read.trans_id;  ///< Reply identifier.
    const uint16_t offset = write ? data.write.offset : data.read.offset;  ///< Requested byte offset.
    esp_gatt_status_t status = ESP_GATT_OK;  ///< Validation or queue error to return immediately.
    if (connection != peer.id || !peer.subscribed || peer.enrollmentDeadlineUs != 0) {
        status = ESP_GATT_INSUF_AUTHORIZATION;
    } else if (write && data.write.is_prep) {
        status = ESP_GATT_REQ_NOT_SUPPORTED;
    } else if (offset > sizeof(BatterySettings) || (write && offset != 0)) {
        status = ESP_GATT_INVALID_OFFSET;
    } else if (write && data.write.len != sizeof(BatterySettings)) {
        status = ESP_GATT_INVALID_ATTR_LEN;
    } else {
        /// Self-contained request that survives the end of the callback.
        SettingsRequest request{interface, connection, transaction, offset, write, {}};
        if (write) {
            memcpy(&request.value, data.write.value, sizeof(request.value));
        }
        portENTER_CRITICAL(&stateLock);
        if (settingsPending) {
            status = ESP_GATT_BUSY;
        } else {
            pendingSettings = request;
            settingsPending = true;
        }
        portEXIT_CRITICAL(&stateLock);
    }
    if (status != ESP_GATT_OK) {
        esp_ble_gatts_send_response(interface, connection, transaction, status, nullptr);
    }
}

/** @brief Disable notifications and keep requesting teardown until Bluedroid reports disconnect. */
void disconnectPeer() {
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
    if (peer.id == noConnection) {
        return;
    }
    if (event == ESP_GAP_BLE_PASSKEY_NOTIF_EVT) {
        const int64_t now = esp_timer_get_time();  ///< Passkey notification time in microseconds.
        portENTER_CRITICAL(&stateLock);
        const bool windowOpen = now < pairingDeadlineUs;  ///< Local enrollment is still permitted.
        if (windowOpen) {
            peer.enrollmentDeadlineUs = pairingDeadlineUs;
            pairingPasskey = data->ble_security.key_notif.passkey;
        }
        portEXIT_CRITICAL(&stateLock);
        if (windowOpen) {
            peer.subscribeDeadlineUs = now + passkeyTimeoutUs;
        } else {
            disconnectPeer();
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
            disconnectPeer();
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
    if (request.offset == 0 && request.conn_id == peer.id && peer.subscribed) {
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
    if (request.conn_id != peer.id || peer.enrollmentDeadlineUs != 0 ||
        (peer.subscribeDeadlineUs != 0 && esp_timer_get_time() >= peer.subscribeDeadlineUs)) {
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
        peer.subscribed = request.value[0] != 0;
        peer.subscribeDeadlineUs = 0;
        awaitingSubscription = false;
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
            BLEDevice::startAdvertising();
        }
    }
    if (peer.id == noConnection) {
        return;
    }
    const int64_t now = esp_timer_get_time();  ///< Monotonic microseconds for the link timeout check.
    if (peer.subscribeDeadlineUs != 0 &&
        (now >= peer.subscribeDeadlineUs ||
         (peer.enrollmentDeadlineUs != 0 && pairingSeconds() == 0))) {
        disconnectPeer();
    } else if (peer.subscribed) {
        const uint8_t* value = nullptr;  ///< Committed report bytes owned by Bluedroid.
        uint16_t length = 0;             ///< Committed value length in bytes.
        if (esp_ble_gatts_get_attr_value(handles[ReportValue], &length, &value) == ESP_GATT_OK &&
            length == frameSize && value != nullptr) {
            uint8_t frame[frameSize];  ///< Snapshot submitted for this notification.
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
                BLEDevice::startAdvertising();
            }
            break;
        case ESP_GATTS_CONNECT_EVT:
            if (peer.id != noConnection) {
                esp_ble_gap_disconnect(data->connect.remote_bda);
                break;
            }
            peer.id = data->connect.conn_id;
            memcpy(peer.address, data->connect.remote_bda, sizeof(peer.address));
            peer.subscribeDeadlineUs = esp_timer_get_time() + subscribeTimeoutUs;
            awaitingSubscription = true;
            break;
        case ESP_GATTS_DISCONNECT_EVT:
            if (data->disconnect.conn_id == peer.id) {
                peer = Peer{};
                awaitingSubscription = false;
                portENTER_CRITICAL(&stateLock);
                settingsPending = false;
                pairingPasskey = noPasskey;
                portEXIT_CRITICAL(&stateLock);
                BLEDevice::startAdvertising();
            }
            break;
        case ESP_GATTS_READ_EVT:
            if (data->read.handle == handles[SettingsValue]) {
                queueSettings(interface, *data, false);
            } else {
                readSubscription(interface, *data);
            }
            break;
        case ESP_GATTS_WRITE_EVT:
            if (data->write.handle == handles[SettingsValue]) {
                queueSettings(interface, *data, true);
            } else {
                writeSubscription(interface, *data);
            }
            break;
        case ESP_GATTS_SET_ATTR_VAL_EVT:
            if (data->set_attr_val.attr_handle == handles[ReportValue]) {
                if (data->set_attr_val.status == ESP_GATT_OK) {
                    reportUpdated(interface);
                    attributeUpdate = AttributeUpdate::Idle;
                } else {
                    attributeUpdate = AttributeUpdate::Retry;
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
}  // namespace

void begin() {
    uint8_t address[6]{};  ///< Bluetooth MAC whose final two bytes distinguish this monitor.
    esp_read_mac(address, ESP_MAC_BT);
    snprintf(deviceName, sizeof(deviceName), "BattMon-%02X%02X", address[4], address[5]);
    BLEDevice::init(deviceName);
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
    BLEUUID settings(settingsId);  ///< Parsed UUID for the settings characteristic.
    memcpy(serviceUuid, service.getNative()->uuid.uuid128, sizeof(serviceUuid));
    memcpy(reportUuid, report.getNative()->uuid.uuid128, sizeof(reportUuid));
    memcpy(settingsUuid, settings.getNative()->uuid.uuid128, sizeof(settingsUuid));

    BLEAdvertisementData advertisement;  ///< Discovery flags and service UUID for passive scans.
    advertisement.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
    advertisement.setCompleteServices(service);
    BLEAdvertisementData scanResponse;  ///< Device name returned to active scanners.
    scanResponse.setName(deviceName);
    auto* advertising = BLEDevice::getAdvertising();  ///< BLE library's advertising controller.
    advertising->setAdvertisementData(advertisement);
    advertising->setScanResponseData(scanResponse);
    advertising->setMinInterval(800);  // 500 ms, in 0.625 ms units.
    advertising->setMaxInterval(1200);
    BLEDevice::setCustomGattsHandler(handleGatts);
    if (esp_ble_gatts_app_register(0) != ESP_OK) {
        Serial.println("Could not register the BattMon BLE service");
    }
}

void publish(const Report& report, ChargeDirection direction) {
    /// Versioned report with the supplied direction and all presence flags initially clear.
    uint8_t frame[frameSize]{1, 0, static_cast<uint8_t>(direction), 0};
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
        writeLittleEndian(frame + 12, lround(report.chargePercent * 100), 2);
    }
    if (isfinite(report.runtimeHours)) {
        frame[1] |= 1 << 4;
        writeLittleEndian(frame + 14, static_cast<uint32_t>(
            round(fmin(report.runtimeHours * 100, UINT32_MAX))), 4);
    }
    if (report.unmeasuredGap) {
        frame[1] |= 1 << 5;
    }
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
    const AttributeUpdate state = attributeUpdate.load();  ///< Snapshot of the last submission's state.
    /// A timeout check or retry is due even if no new report has been queued.
    const bool checkDue = now >= nextCheckUs &&
                          (awaitingSubscription.load() || state == AttributeUpdate::Retry);
    if (handle == 0 || state == AttributeUpdate::Pending || (!reportDirty && !checkDue)) {
        return;
    }
    // Submit one attribute update at a time. Its completion event sends the
    // committed value, so an overlapping poll cannot advance the notification.
    reportDirty = false;
    nextCheckUs = now + secondUs;
    attributeUpdate = AttributeUpdate::Pending;
    if (esp_ble_gatts_set_attr_value(handle, sizeof(latestFrame), latestFrame) != ESP_OK) {
        attributeUpdate = AttributeUpdate::Retry;
    }
}

bool processSettings(BatteryEstimate& estimate) {
    SettingsRequest request;  ///< Local request copy for processing outside the critical section.
    portENTER_CRITICAL(&stateLock);
    const bool pending = settingsPending;  ///< A request was waiting when the loop acquired the lock.
    if (pending) {
        request = pendingSettings;
        settingsPending = false;
    }
    portEXIT_CRITICAL(&stateLock);
    if (!pending) {
        return false;
    }
    if (request.write) {
        /// The estimator accepted the complete settings update.
        const bool saved = estimate.applySettings(request.value, esp_timer_get_time());
        esp_ble_gatts_send_response(request.interface, request.connection, request.transaction,
                                    saved ? ESP_GATT_OK : ESP_GATT_ERR_UNLIKELY, nullptr);
        return saved;
    }

    const BatterySettings settings = estimate.settings();  ///< Current configuration and live estimate.
    esp_gatt_rsp_t response{};  ///< Read reply containing the bytes from the requested offset.
    response.attr_value.handle = handles[SettingsValue];
    response.attr_value.offset = request.offset;
    response.attr_value.len = sizeof(settings) - request.offset;
    memcpy(response.attr_value.value, reinterpret_cast<const uint8_t*>(&settings) + request.offset,
           response.attr_value.len);
    esp_ble_gatts_send_response(request.interface, request.connection, request.transaction,
                                ESP_GATT_OK, &response);
    return false;
}

void startPairing() {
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
uint32_t passkey() {
    portENTER_CRITICAL(&stateLock);
    const uint32_t value = pairingPasskey;  ///< Display code or noPasskey copied under the lock.
    portEXIT_CRITICAL(&stateLock);
    return value;
}

}  // namespace battmonBle
