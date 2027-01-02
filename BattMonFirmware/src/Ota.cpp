#include "Ota.h"
#include "OtaPublicKey.h"
#include <Arduino.h>
#include <algorithm>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_timer.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>

#ifndef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error OTA requires a rollback-capable bootloader
#endif
// Arduino otherwise accepts a trial image before setup runs.
extern "C" bool verifyRollbackLater() { return true; }
extern bool checkpointForUpdate();

namespace ota {
namespace {
constexpr char buildId[] = "BattMon-RevTFT-S3-v2!";
uint32_t version() { return strtoul(strrchr(buildId, 'v') + 1, nullptr, 10); }
uint32_t word(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

struct Manifest {
    uint8_t target[4];
    uint32_t build, size;
    uint8_t digest[32];
    uint8_t signature[64];
};
static_assert(sizeof(Manifest) == 108, "Unexpected manifest padding");
Manifest manifest{};
const esp_partition_t* slot = nullptr;
esp_ota_handle_t handle = 0;
uint32_t owner = 0, offset = 0, attempted = 0;
int64_t deadline = 0, restartAt = 0;
esp_timer_handle_t watchdog = nullptr;

bool authentic(const Manifest& m) {
    uint8_t hash[32];
    if (mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(&m), 44, hash, 0)) return false;
    mbedtls_ecp_group group;
    mbedtls_ecp_point key;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&key);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    const bool ok = !mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) &&
        !mbedtls_ecp_point_read_binary(&group, &key, otaPublicKey, sizeof(otaPublicKey)) &&
        !mbedtls_mpi_read_binary(&r, m.signature, 32) &&
        !mbedtls_mpi_read_binary(&s, m.signature + 32, 32) &&
        !mbedtls_ecdsa_verify(&group, hash, sizeof(hash), &key, &r, &s);
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&key);
    mbedtls_ecp_group_free(&group);
    return ok;
}

// Hash the actual bytes in flash, including the ESP image trailer.
bool verified() {
    static uint8_t buf[1024];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = !mbedtls_sha256_starts_ret(&ctx, 0);
    for (size_t pos = 0; ok && pos < manifest.size; pos += sizeof(buf)) {
        const size_t n = std::min(sizeof(buf), size_t(manifest.size - pos));
        ok = esp_partition_read(slot, pos, buf, n) == ESP_OK &&
             !mbedtls_sha256_update_ret(&ctx, buf, n);
    }
    uint8_t digest[32];
    ok = ok && !mbedtls_sha256_finish_ret(&ctx, digest) &&
         !memcmp(digest, manifest.digest, sizeof(digest));
    mbedtls_sha256_free(&ctx);
    return ok;
}
void cancel() {
    if (owner) esp_ota_abort(handle);
    owner = offset = 0;
}
}

void printStatus() {
    const auto* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    const auto result = esp_ota_get_state_partition(running, &state);
    const char* boot = result != ESP_OK ? "unknown" :
                       state == ESP_OTA_IMG_VALID ? "confirmed" :
                       state == ESP_OTA_IMG_PENDING_VERIFY ? "trial" :
                       state == ESP_OTA_IMG_UNDEFINED ? "USB" : "unconfirmed";
    Serial.printf("%s slot=%s boot=%s lastAttempt=%lu busy=%d\n", buildId, running->label,
                  boot, (unsigned long)attempted, busy());
}
void startBootCheck() {
    esp_ota_img_states_t state;
    const auto result = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state);
    if (result == ESP_OK && (state == ESP_OTA_IMG_PENDING_VERIFY || state == ESP_OTA_IMG_NEW)) {
        esp_timer_create_args_t args{};
        args.callback = [](void*) { esp_restart(); };
        args.name = "ota-trial";
        if (esp_timer_create(&args, &watchdog) != ESP_OK ||
            esp_timer_start_once(watchdog, 30000000) != ESP_OK) esp_restart();
    }
    Preferences prefs;
    if (prefs.begin("bm-ota", true)) attempted = prefs.getUInt("attempt", 0);
}
void service(bool healthy, bool ownerConnected) {
    const auto now = esp_timer_get_time();
    if (restartAt && now >= restartAt) esp_restart();
    if (owner && (!ownerConnected || now > deadline)) cancel();
    if (watchdog && healthy && now >= 3000000) {
        if (attempted != version() || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
            esp_ota_mark_app_invalid_rollback_and_reboot();
            esp_restart();
        }
        esp_timer_stop(watchdog);
        esp_timer_delete(watchdog);
        watchdog = nullptr;
        printStatus();
    }
}
bool busy() { return owner || restartAt || watchdog; }
bool ownedBy(uint32_t session) { return owner && owner == session; }
int progress() { return restartAt ? 100 : owner ? int(offset * 99 / manifest.size) : -1; }
void status(uint8_t out[9]) {
    const auto current = version();
    memcpy(out, &current, 4);
    memcpy(out + 4, &attempted, 4);
    out[8] = busy();
}

bool write(uint32_t session, const uint8_t* packet, size_t length) {
    if (!length || !session || watchdog || restartAt) return false;
    if (*packet == 1) {
        if (owner || length != 1 + sizeof(Manifest)) return false;
        memcpy(&manifest, packet + 1, sizeof(manifest));
        slot = esp_ota_get_next_update_partition(nullptr);
        if (!slot || slot == esp_ota_get_running_partition() ||
            memcmp(manifest.target, "BMS3", 4) || manifest.build <= version() ||
            !manifest.size || manifest.size > slot->size || !authentic(manifest) ||
            esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) return false;
        owner = session;
        offset = 0;
    } else if (!ownedBy(session)) {
        return false;
    } else if (*packet == 4 && length == 1) {
        cancel();
        return true;
    } else if (*packet == 2 && length > 5 && word(packet + 1) == offset &&
               length - 5 <= manifest.size - offset) {
        if (esp_ota_write(handle, packet + 5, length - 5) != ESP_OK) {
            cancel();
            return false;
        }
        offset += length - 5;
    } else if (*packet == 3 && length == 1 && offset == manifest.size) {
        owner = 0;
        if (esp_ota_end(handle) != ESP_OK || !verified() || !checkpointForUpdate()) return false;
        Preferences prefs;
        if (!prefs.begin("bm-ota", false) || prefs.putUInt("attempt", manifest.build) != 4 ||
            esp_ota_set_boot_partition(slot) != ESP_OK) return false;
        restartAt = esp_timer_get_time() + 1500000;
        return true;
    } else {
        cancel();
        return false;
    }
    deadline = esp_timer_get_time() + 30000000;
    return true;
}
}
