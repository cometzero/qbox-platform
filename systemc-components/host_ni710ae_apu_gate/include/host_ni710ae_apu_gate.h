/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <cstdint>
#include <string>
#include <cci_configuration>
#include <module_factory_registery.h>
#include <systemc>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>
#include <ni710ae_policy.h>

class host_ni710ae_apu_gate : public sc_core::sc_module
{
    ni710ae_policy* m_policy = nullptr;

    bool resolve_policy()
    {
        std::string name = p_nci.get_value();
        if (name.find('.') == std::string::npos && get_parent_object())
            name = std::string(get_parent_object()->name()) + "." + name;
        auto* nci = dynamic_cast<ni710ae_policy*>(sc_core::sc_find_object(name.c_str()));
        if (!nci || !nci->has_cfg2_apu(p_apu_offset) || p_apuid < -1 || p_apuid > 255 ||
            p_alt_apuid < -1 || p_alt_apuid > 255 ||
            (p_alt_domain == UINT32_MAX) != (p_alt_apuid == -1) ||
            (p_alt_apuid >= 0 && p_apuid < 0) || p_output_secure < -1 || p_output_secure > 1)
            return false;
        m_policy = nci;
        return true;
    }

    bool allowed(tlm::tlm_generic_payload& trans, bool* dmi_candidate = nullptr)
    {
        trans.set_dmi_allowed(false);
        if (!trans.get_data_ptr() || !trans.get_data_length() || (!trans.is_read() && !trans.is_write())) {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return false;
        }
        // The image loader may issue debug transactions from an elaboration
        // callback before the kernel visits this module.
        if (!m_policy && !resolve_policy()) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return false;
        }
        int requester = p_apuid.get_value();
        if (const auto* extension = trans.get_extension<RequestContextTlmExtension>()) {
            const auto& ctx = extension->get_context();
            if (p_alt_apuid >= 0 && ctx.domain_valid && ctx.domain_id == p_alt_domain)
                requester = p_alt_apuid;
            else if (requester == -1 && ctx.requester_valid && ctx.requester_id <= 255)
                requester = ctx.requester_id;
        }
        const int secure = p_output_secure == -1 ? ni710ae_security(trans) : p_output_secure.get_value();
        return m_policy->permits(p_apu_offset, requester, secure, trans, dmi_candidate);
    }

public:
    cci::cci_param<std::string> p_nci;
    cci::cci_param<uint32_t> p_apu_offset;
    cci::cci_param<int> p_apuid, p_alt_apuid, p_output_secure;
    cci::cci_param<uint32_t> p_alt_domain;
    cci::cci_param<bool> p_dual_pas_dmi, p_secure_atu_dmi;
    tlm_utils::simple_target_socket<host_ni710ae_apu_gate, DEFAULT_TLM_BUSWIDTH> target_socket;
    tlm_utils::simple_initiator_socket<host_ni710ae_apu_gate, DEFAULT_TLM_BUSWIDTH> initiator_socket;

    explicit host_ni710ae_apu_gate(sc_core::sc_module_name name)
        : sc_core::sc_module(name), p_nci("nci", ""), p_apu_offset("apu_offset", 0),
          p_apuid("apuid", -1), p_alt_apuid("alt_apuid", -1), p_output_secure("output_secure", -1),
          p_alt_domain("alt_domain", UINT32_MAX),
          p_dual_pas_dmi("dual_pas_dmi", false), p_secure_atu_dmi("secure_atu_dmi", false),
          target_socket("target_socket"), initiator_socket("initiator_socket")
    {
        initiator_socket.register_invalidate_direct_mem_ptr(this, &host_ni710ae_apu_gate::invalidate_direct_mem_ptr);
        target_socket.register_b_transport(this, &host_ni710ae_apu_gate::b_transport);
        target_socket.register_transport_dbg(this, &host_ni710ae_apu_gate::transport_dbg);
        target_socket.register_get_direct_mem_ptr(this, &host_ni710ae_apu_gate::get_direct_mem_ptr);
    }

    void before_end_of_elaboration() override { resolve_policy(); }

    void end_of_elaboration() override
    {
        if (!resolve_policy())
            SC_REPORT_FATAL(name(), "Invalid NI-710AE APU, requester ID or output security");
        if (p_dual_pas_dmi || p_secure_atu_dmi) {
            p_apuid.lock();
            p_alt_apuid.lock();
            p_alt_domain.lock();
            p_apu_offset.lock();
        }
        p_dual_pas_dmi.lock();
        p_secure_atu_dmi.lock();
    }

    void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
    {
        // Before BL2 programs the APU, ordinary transfers are possible but
        // the gate cannot grant a mapping. Suppress per-word DMI retries.
        bool candidate = false;
        if (allowed(trans, &candidate)) {
            initiator_socket->b_transport(trans, delay);
            if (!candidate || (!p_dual_pas_dmi && !p_secure_atu_dmi) || p_apuid < 0)
                trans.set_dmi_allowed(false);
        }
    }

    unsigned transport_dbg(tlm::tlm_generic_payload& trans)
    {
        if (!allowed(trans))
            return trans.is_response_ok() ? trans.get_data_length() : 0;
        const unsigned n = initiator_socket->transport_dbg(trans);
        trans.set_dmi_allowed(false);
        return n;
    }

    void invalidate_direct_mem_ptr(sc_dt::uint64 start, sc_dt::uint64 end)
    {
        if (p_dual_pas_dmi || p_secure_atu_dmi)
            target_socket->invalidate_direct_mem_ptr(start, end);
    }

    bool get_direct_mem_ptr(tlm::tlm_generic_payload& trans, tlm::tlm_dmi& dmi)
    {
        trans.set_dmi_allowed(false);
        const int secure = ni710ae_security(trans);
        if (p_apuid < 0 || !m_policy || secure < 0 ||
            (p_secure_atu_dmi ? secure != 1 : !p_dual_pas_dmi) ||
            (!trans.is_read() && !trans.is_write()))
            return false;

        tlm::tlm_dmi grant;
        const auto addr = trans.get_address();
        if (!initiator_socket->get_direct_mem_ptr(trans, grant) || !grant.is_read_write_allowed() ||
            !grant.get_dmi_ptr() || addr < grant.get_start_address() || addr > grant.get_end_address() ||
            !m_policy->grant_dmi(p_apu_offset, p_apuid, p_alt_apuid, p_secure_atu_dmi,
                                 grant, *target_socket.operator->()))
            return false;
        dmi = grant;
        return true;
    }
};
