/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <cstdint>
#include <tlm>
#include <tlm-extensions/request-context.h>
#include <tlm-extensions/qemu-memtx-attrs.h>

inline int ni710ae_security(const tlm::tlm_generic_payload& trans)
{
    auto* unspecified = trans.get_extension<gs::QemuMemTxUnspecifiedTlmExtension>();
    if (!unspecified || !unspecified->value) {
        if (auto* space = trans.get_extension<gs::QemuMemTxSpaceTlmExtension>()) {
            switch (space->value) {
            case gs::QemuSecuritySpace::Secure: return 1;
            case gs::QemuSecuritySpace::NonSecure: return 0;
            default: return -1; // Root and Realm have no two-state APU permission.
            }
        }
        if (auto* secure = trans.get_extension<gs::QemuMemTxSecureTlmExtension>())
            return secure->value;
    }
    auto* context = trans.get_extension<RequestContextTlmExtension>();
    return context && context->get_context().secure_valid ? int(context->get_context().secure) : -1;
}

class ni710ae_policy
{
public:
    virtual ~ni710ae_policy() = default;
    virtual bool has_cfg2_apu(uint32_t base) const = 0;
    virtual bool grant_dmi(uint32_t base, int requester, int alt_requester, bool secure_only,
                           const tlm::tlm_dmi& dmi, tlm::tlm_bw_direct_mem_if& client) = 0;
    virtual bool permits(uint32_t base, int apuid, int secure, tlm::tlm_generic_payload& trans,
                 bool* dmi_candidate) = 0;
};
