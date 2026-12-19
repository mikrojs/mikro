/* Staged builds (`mikro deploy`): the adopt path of the ESP32's mik_ota.cpp.
 * CMD_DEPLOY_BUILD verifies the streamed .tgz and stages it; the next session
 * installs it before its runtime exists, so the 32 KB inflate window comes
 * from a clean heap. The outcome is read once by CMD_DEPLOY_RESULT. State
 * lives in the key store under the NVS namespace and keys the ESP32 uses. */

#include "rp2_boot.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "mikrojs/build_install.h"
#include "rp2_fs.h"
#include "rp2_kv.h"

namespace {

// Verified, awaiting install. Outside .deploy-tmp, which MIK_DeployRecover clears.
constexpr const char* kPending = MIK_RP2_FS_MOUNT "/.ota-pending.tgz";

constexpr const char* kNs = "mik.ota";
constexpr const char* kKeyPending = "pending";    // u8: 1 = .ota-pending.tgz awaits install
constexpr const char* kKeyInstLeft = "instLeft";  // u8: install-attempt budget
constexpr const char* kKeyPendChk = "pendChk";    // str: pending checksum
constexpr const char* kKeyDRes = "dRes";          // u8: 1 ok, 2 fail
constexpr const char* kKeyDChk = "dChk";          // str: staged checksum
constexpr const char* kKeyDRsn = "dRsn";          // str: failure reason
constexpr const char* kKeyDDetail = "dDetail";    // str: failure detail

bool path_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

uint8_t kv_u8(const char* key, uint8_t def) {
    uint8_t v = def;
    return mik__rp2_kv_get(kNs, key, &v, 1) == 1 ? v : def;
}

bool kv_set_u8(const char* key, uint8_t v) {
    return mik__rp2_kv_set(kNs, key, &v, 1);
}

// Read a string key into `buf`. Returns true and a non-empty string on success.
bool kv_str(const char* key, char* buf, size_t cap) {
    int len = mik__rp2_kv_get(kNs, key, reinterpret_cast<uint8_t*>(buf), cap - 1);
    if (len <= 0 || static_cast<size_t>(len) >= cap) {
        buf[0] = '\0';
        return false;
    }
    buf[len] = '\0';
    return true;
}

void kv_set_str(const char* key, const char* s) {
    mik__rp2_kv_set(kNs, key, reinterpret_cast<const uint8_t*>(s), strlen(s));
}

void kv_erase(const char* key) {
    mik__rp2_kv_delete(kNs, key);
}

void erase_deploy_result(void) {
    kv_erase(kKeyDRes);
    kv_erase(kKeyDChk);
    kv_erase(kKeyDRsn);
    kv_erase(kKeyDDetail);
}

// Resolve a failed install: drop the pending build, record the outcome for
// MIK_CMD_DEPLOY_RESULT, and leave the previous /app running. No retry: the
// developer is on the cable and re-pushes.
void adopt_fail(const char* chk, const char* reason, const char* detail) {
    // First, so the writes below have room on a full filesystem.
    unlink(kPending);
    kv_set_u8(kKeyPending, 0);
    kv_erase(kKeyPendChk);
    kv_erase(kKeyInstLeft);
    kv_set_str(kKeyDChk, chk);
    kv_set_str(kKeyDRsn, reason);
    kv_set_str(kKeyDDetail, detail);
    kv_set_u8(kKeyDRes, 2);
}

}  // namespace

bool mik__rp2_stage_build(const char* tgz_path, const char* checksum, const char** err) {
    if (!path_exists(tgz_path)) {
        *err = "build not staged";
        return false;
    }
    if (checksum && checksum[0]) {
        char got[65];
        if (!mik__sha256_file(tgz_path, got)) {
            *err = "read staged build";
            return false;
        }
        if (strcmp(got, checksum) != 0) {
            *err = "checksum mismatch (corrupt build)";
            return false;
        }
    }
    // Move the .tgz out of the deploy tmp tree before acking: MIK_DeployRecover
    // cleans that tree at boot, before the reconcile would read it.
    unlink(kPending);
    if (rename(tgz_path, kPending) != 0) {
        *err = "stage pending build";
        return false;
    }
    // Each key is its own file write, so the flag that arms the install goes
    // last: a power cut before it leaves nothing armed.
    erase_deploy_result();
    kv_set_str(kKeyPendChk, checksum ? checksum : "");
    kv_set_u8(kKeyInstLeft, 1);  // one attempt: the developer is on the cable
    kv_set_u8(kKeyPending, 1);
    return true;
}

void mik__rp2_take_deploy_result(MIKDeployResult* out) {
    memset(out, 0, sizeof(*out));
    out->status = kv_u8(kKeyDRes, 0);
    kv_str(kKeyDChk, out->checksum, sizeof(out->checksum));
    kv_str(kKeyDRsn, out->reason, sizeof(out->reason));
    kv_str(kKeyDDetail, out->detail, sizeof(out->detail));
    if (out->status != 0) erase_deploy_result();
}

// Install a build staged by MIK_CMD_DEPLOY_BUILD. On ESP32 this runs at boot
// and restarts into the new app; here the next session starts on the heap the
// install just freed, so it goes straight on to load the app.
void mik__rp2_build_reconcile(void) {
    if (kv_u8(kKeyPending, 0) != 1) return;
    char chk[96] = {0};
    kv_str(kKeyPendChk, chk, sizeof(chk));
    if (!path_exists(kPending)) {
        adopt_fail(chk, "install-failed", "staged build missing");
        return;
    }
    // Charged before the attempt: an install that crashes the chip never
    // returns, and the next boot must not retry it forever.
    uint8_t left = kv_u8(kKeyInstLeft, 1);
    if (left == 0) {
        adopt_fail(chk, "install-failed", "install did not complete (device restarted)");
        return;
    }
    if (!kv_set_u8(kKeyInstLeft, static_cast<uint8_t>(left - 1))) {
        adopt_fail(chk, "install-failed", "could not record the install attempt");
        return;
    }

    const char* err = nullptr;
    MIKBuildErr kind = MIK_BUILD_ERR_TRANSIENT;
    if (!mik__install_build(MIK_RP2_FS_MOUNT, kPending, &err, &kind)) {
        adopt_fail(chk, kind == MIK_BUILD_ERR_CORRUPT ? "install-corrupt" : "install-failed",
                   err != nullptr ? err : "install failed");
        return;
    }
    unlink(kPending);
    kv_set_u8(kKeyPending, 0);
    kv_erase(kKeyPendChk);
    kv_erase(kKeyInstLeft);
    kv_set_str(kKeyDChk, chk);
    kv_erase(kKeyDRsn);
    kv_erase(kKeyDDetail);
    kv_set_u8(kKeyDRes, 1);
}
