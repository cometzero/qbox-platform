/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <async_event.h>
#include <cci_configuration>
#include <cciutils.h>
#include <module_factory_registery.h>
#include <ports/initiator-signal-socket.h>
#include <ports/multiinitiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <scp/report.h>
#include <systemc>
#include <tlm>
#include <tlm-extensions/request-context.h>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

class mhu320ae : public sc_core::sc_module
{
    SCP_LOGGER();

    static constexpr uint64_t REG_SPACE_SIZE = 0x30000;
    static constexpr uint64_t SECURITY_BLOCK_SIZE = 0x10000;
    static constexpr uint64_t SECURITY_GROUP = 0x110;
    static constexpr uint64_t CTRL_BLK_ID = 0x000;
    static constexpr uint64_t CTRL_FEAT_SPT0 = 0x010;
    static constexpr uint64_t CTRL_FEAT_SPT1 = 0x014;
    static constexpr uint64_t CTRL_DBCH_CFG0 = 0x020;
    static constexpr uint64_t CTRL_FCH_CFG0 = 0x040;
    static constexpr uint64_t FCH_CTRL = 0x140;
    static constexpr uint64_t FCG_INT_EN = 0x144;
    static constexpr uint64_t FCG_INT_ST = 0x470;
    static constexpr uint64_t FCH_GRP_INT_ST = 0x480;
    static constexpr uint64_t FCW0 = 0x3000;
    static constexpr uint64_t FCW_END = 0x4000;
    static constexpr uint64_t RAS_BASE = 0x10000;
    static constexpr uint64_t DB_ERRINS = 0xf010;
    static constexpr uint64_t FST_ERRINS = 0xf018;
    static constexpr uint64_t RAS_VALID = 1ULL << 30;
    static constexpr uint64_t RAS_UE = 1ULL << 29;
    static constexpr uint64_t RAS_OF = 1ULL << 27;
    static constexpr uint64_t CTRL_OP = 0x100;
    static constexpr uint64_t CTRL_DBCH_INT_ST0 = 0x400;
    static constexpr uint64_t CTRL_IIDR = 0xfc8;
    static constexpr uint64_t CTRL_AIDR = 0xfcc;

    static constexpr uint64_t DBCW0 = 0x1000;
    static constexpr uint64_t DBCW_STRIDE = 0x20;
    static constexpr unsigned int DBCH_CHANNELS = 128;
    static constexpr uint64_t DBCW_END = DBCW0 + (DBCW_STRIDE * DBCH_CHANNELS);
    static constexpr uint64_t DBCW_ST = 0x00;
    static constexpr uint64_t DBCW_ST_MSK = 0x04;
    static constexpr uint64_t DBCW_CLR = 0x08;
    static constexpr uint64_t DBCW_SET = 0x0c;
    static constexpr uint64_t DBCW_INT_ST = 0x10;
    static constexpr uint64_t DBCW_INT_CLR = 0x14;
    static constexpr uint64_t DBCW_INT_EN = 0x18;
    static constexpr uint64_t DBCW_CTRL = 0x1c;
    static constexpr unsigned int DBCW_NOTIFY_CHANNEL = DBCH_CHANNELS - 1;
    static constexpr uint32_t MHU_NOTIFY_VALUE = 1234;
    static constexpr uint64_t PBX_DBCW_ST = DBCW0 + 0x00;
    static constexpr uint64_t PBX_DBCW_SET = DBCW0 + 0x0c;
    static constexpr uint64_t PBX_DBCW_INT_ST = DBCW0 + 0x10;
    static constexpr uint64_t PBX_DBCW_INT_CLR = DBCW0 + 0x14;
    static constexpr uint64_t PBX_DBCW_INT_EN = DBCW0 + 0x18;
    static constexpr uint64_t PBX_DBCW_CTRL = DBCW0 + 0x1c;

    static constexpr uint64_t MBX_DBCW_ST = DBCW0 + 0x00;
    static constexpr uint64_t MBX_DBCW_ST_MSK = DBCW0 + 0x04;
    static constexpr uint64_t MBX_DBCW_CLR = DBCW0 + 0x08;
    static constexpr uint64_t MBX_DBCW_MSK_ST = DBCW0 + 0x10;
    static constexpr uint64_t MBX_DBCW_MSK_SET = DBCW0 + 0x14;
    static constexpr uint64_t MBX_DBCW_MSK_CLR = DBCW0 + 0x18;
    static constexpr uint64_t MBX_DBCW_CTRL = DBCW0 + 0x1c;

    static constexpr uint64_t SCMI_CHAN_STATUS = 0x04;
    static constexpr uint64_t SCMI_FLAGS = 0x10;
    static constexpr uint64_t SCMI_LENGTH = 0x14;
    static constexpr uint64_t SCMI_HEADER = 0x18;
    static constexpr uint64_t SCMI_PAYLOAD = 0x1c;
    static constexpr uint32_t SCMI_CHAN_FREE = 1u;
    static constexpr uint32_t SCMI_MAX_MESSAGE_LENGTH = 128u;
    static constexpr uint32_t SCMI_SUCCESS = 0;
    static constexpr uint32_t SCMI_ERR_SUPPORT = static_cast<uint32_t>(-1);
    static constexpr uint32_t SCMI_ERR_PROTOCOL = static_cast<uint32_t>(-10);
    static constexpr uint8_t SCMI_PROTOCOL_BASE = 0x10;
    static constexpr uint8_t SCMI_PROTOCOL_POWER_DOMAIN = 0x11;
    static constexpr uint8_t SCMI_PROTOCOL_SYS_POWER = 0x12;
    static constexpr uint8_t SCMI_PROTOCOL_PERFORMANCE = 0x13;
    static constexpr uint8_t SCMI_PROTOCOL_PFDI_MONITOR = 0x90;
    static constexpr uint8_t SCMI_MSG_PROTOCOL_MESSAGE_ATTRIBUTES = 0x2;
    static constexpr uint8_t SCMI_SYS_POWER_STATE_SET = 0x3;
    static constexpr uint8_t SCMI_SYS_POWER_STATE_NOTIFY = 0x5;
    static constexpr uint32_t SCMI_SYS_POWER_SHUTDOWN = 0;
    static constexpr uint32_t SCMI_SYS_POWER_COLD_RESET = 1;
    static constexpr uint32_t SCMI_SYS_POWER_WARM_RESET = 2;
    static constexpr uint32_t SCMI_PERFORMANCE_VERSION = 0x00040000;
    static constexpr uint8_t SCMI_PERF_DOMAIN_ATTRIBUTES = 0x3;
    static constexpr uint8_t SCMI_PERF_DESCRIBE_LEVELS = 0x4;
    static constexpr uint8_t SCMI_PERF_LIMITS_SET = 0x5;
    static constexpr uint8_t SCMI_PERF_LIMITS_GET = 0x6;
    static constexpr uint8_t SCMI_PERF_LEVEL_SET = 0x7;
    static constexpr uint8_t SCMI_PERF_LEVEL_GET = 0x8;
    static constexpr uint8_t SCMI_PERF_NOTIFY_LIMITS = 0x9;
    static constexpr uint8_t SCMI_PERF_NOTIFY_LEVEL = 0xa;
    static constexpr unsigned int SCMI_PERF_MAX_DOMAINS = 4;
    static constexpr unsigned int SCMI_PERF_OPP_COUNT = 3;
    static constexpr uint32_t SCMI_PERF_MIN_LEVEL = 1800;
    static constexpr uint32_t SCMI_PERF_MAX_LEVEL = 2500;
    static constexpr uint32_t SCMI_PERF_SUSTAINED_FREQ_KHZ = 2500000;
    static constexpr uint32_t SCMI_PERF_DOMAIN_SUPPORTS_SET_LIMITS = 1u << 31;
    static constexpr uint32_t SCMI_PERF_DOMAIN_SUPPORTS_SET_LEVEL = 1u << 30;
    static constexpr uint32_t SCMI_PERF_DOMAIN_SUPPORTS_LIMIT_NOTIFY = 1u << 29;
    static constexpr uint32_t SCMI_PERF_DOMAIN_SUPPORTS_LEVEL_NOTIFY = 1u << 28;
    static constexpr uint32_t SCMI_PFDI_MONITOR_VERSION = 0x00020000;
    static constexpr uint32_t SCMI_ERR_PARAM = static_cast<uint32_t>(-2);
    static constexpr uint8_t RSE_COMMS_PROTOCOL_EMBED = 0;
    static constexpr uint8_t RSE_COMMS_PROTOCOL_POINTER_ACCESS = 1;
    static constexpr unsigned int PSA_MAX_IOVEC = 4;
    static constexpr uint32_t PSA_SUCCESS = 0;
    static constexpr uint32_t TFM_PROTECTED_STORAGE_SERVICE_HANDLE = 0x40000101;
    static constexpr uint32_t TFM_PS_SET = 1001;
    static constexpr uint32_t TFM_PS_GET = 1002;
    static constexpr uint32_t TFM_PS_GET_INFO = 1003;
    static constexpr uint32_t TFM_PS_REMOVE = 1004;
    static constexpr uint32_t TFM_PS_GET_SUPPORT = 1005;
    static constexpr uint32_t TFM_MEASURED_BOOT_HANDLE = 0x40000110;
    static constexpr uint32_t TFM_MEASURED_BOOT_READ = 1001;
    static constexpr uint32_t TFM_MEASURED_BOOT_EXTEND = 1002;
    static constexpr uint32_t TFM_FIRMWARE_UPDATE_SERVICE_HANDLE = 0x40000104;
    static constexpr uint32_t TFM_FWU_QUERY = 1010;
    static constexpr unsigned int TFM_FWU_COMPONENT_COUNT = 5;
    static constexpr unsigned int PSA_FWU_COMPONENT_INFO_SIZE = 44;
    static constexpr uint32_t PSA_FWU_READY = 0;
    static constexpr uint32_t PSA_FWU_FLAG_VOLATILE_STAGING = 0x00000001;
    static constexpr uint32_t ESRT_FW_TYPE_SYSTEMFIRMWARE = 0x00000001;
    static constexpr unsigned int TFM_MEASUREMENT_SLOT_COUNT = 32;
    static constexpr unsigned int TFM_MEASUREMENT_VALUE_MAX_SIZE = 64;
    static constexpr unsigned int TFM_SIGNER_ID_MAX_SIZE = 64;
    static constexpr unsigned int TFM_VERSION_MAX_SIZE = 14;
    static constexpr unsigned int TFM_SW_TYPE_MAX_SIZE = 32;
    static constexpr int32_t PSA_ERROR_NOT_SUPPORTED = -134;
    static constexpr int32_t PSA_ERROR_INVALID_ARGUMENT = -135;
    static constexpr int32_t PSA_ERROR_DOES_NOT_EXIST = -140;
    static constexpr int32_t PSA_ERROR_COMMUNICATION_FAILURE = -145;
    static constexpr uint16_t VRING_DESC_F_WRITE = 2;
    static constexpr uint64_t VRING_DESC_SIZE = 16;
    static constexpr uint64_t VRING_AVAIL_HEADER_SIZE = 4;
    static constexpr uint64_t VRING_USED_HEADER_SIZE = 4;
    static constexpr uint64_t VRING_USED_ELEM_SIZE = 8;
    static constexpr uint32_t RPMSG_NS_ADDR = 53;
    static constexpr uint32_t RPMSG_NS_CREATE = 0;
    static constexpr size_t RPMSG_NAME_SIZE = 32;
    static constexpr uint16_t RPMSG_NS_MSG_SIZE = RPMSG_NAME_SIZE + 8;
    static constexpr uint16_t RPMSG_HDR_SIZE = 16;

public:
    struct runtime_doorbell_fault_state {
        bool armed = false;
        unsigned int channel = 0;
        uint64_t match_count = 0;
    };

    class mhu320ae_frame_model
    {
        std::array<uint8_t, REG_SPACE_SIZE> m_regs {};
        std::array<uint32_t, DBCH_CHANNELS> m_db_status {};
        std::array<uint32_t, DBCH_CHANNELS> m_db_mask {};
        std::array<uint32_t, DBCH_CHANNELS> m_db_int_status {};
        std::array<uint32_t, DBCH_CHANNELS> m_db_int_enable {};
        std::array<uint32_t, DBCH_CHANNELS> m_db_ctrl {};
        bool m_is_mbx = false;
        unsigned int m_channel_count = DBCH_CHANNELS;

    public:
        template <typename T>
        void store(uint64_t offset, T value)
        {
            if (offset + sizeof(T) <= m_regs.size()) {
                std::memcpy(&m_regs[offset], &value, sizeof(T));
            }
        }

        template <typename T>
        T load(uint64_t offset) const
        {
            T value {};
            if (offset + sizeof(T) <= m_regs.size()) {
                std::memcpy(&value, &m_regs[offset], sizeof(T));
            }
            return value;
        }

        void configure(bool is_mbx, unsigned int channel_count, uint32_t feat_spt0,
                       uint32_t feat_spt1, uint32_t iidr, uint32_t aidr)
        {
            m_is_mbx = is_mbx;
            m_channel_count = std::max(1u, std::min(channel_count, DBCH_CHANNELS));
            m_regs.fill(0);
            m_db_status.fill(0);
            m_db_mask.fill(0);
            m_db_int_status.fill(0);
            m_db_int_enable.fill(0);
            m_db_ctrl.fill(1);

            store<uint32_t>(CTRL_BLK_ID, is_mbx ? 1 : 0);
            store<uint32_t>(CTRL_FEAT_SPT0, feat_spt0);
            store<uint32_t>(CTRL_FEAT_SPT1, feat_spt1);
            store<uint32_t>(CTRL_DBCH_CFG0, m_channel_count - 1);
            store<uint32_t>(CTRL_IIDR, iidr);
            store<uint32_t>(CTRL_AIDR, aidr);

            for (unsigned int channel = 0; channel < DBCH_CHANNELS; ++channel) {
                store_channel_regs(channel);
            }
            refresh_combined_irq_regs();
        }

        void copy_read(uint64_t offset, uint8_t* data, unsigned int len) const
        {
            std::memcpy(data, &m_regs[offset], len);
        }

        void copy_write(uint64_t offset, const uint8_t* data, unsigned int len)
        {
            std::memcpy(&m_regs[offset], data, len);
        }

        bool decode_dbch_offset(uint64_t offset, unsigned int& channel,
                                uint64_t& reg_offset) const
        {
            if (offset < DBCW0 || offset >= DBCW_END) {
                return false;
            }

            const uint64_t relative = offset - DBCW0;
            channel = relative / DBCW_STRIDE;
            reg_offset = relative % DBCW_STRIDE;
            return channel < m_channel_count;
        }

        uint32_t status(unsigned int channel) const { return m_db_status[channel]; }

        uint32_t channel_masked_status(unsigned int channel) const
        {
            return m_db_status[channel] & ~m_db_mask[channel];
        }

        void set_status(unsigned int channel, uint32_t value)
        {
            m_db_status[channel] = value;
            store_channel_regs(channel);
        }

        void set_status_bits(unsigned int channel, uint32_t value)
        {
            m_db_status[channel] |= value;
            store_channel_regs(channel);
        }

        void clear_status_bits(unsigned int channel, uint32_t mask)
        {
            m_db_status[channel] &= ~mask;
            store_channel_regs(channel);
        }

        void set_mask_bits(unsigned int channel, uint32_t mask)
        {
            m_db_mask[channel] |= mask;
            store_channel_regs(channel);
        }

        void clear_mask_bits(unsigned int channel, uint32_t mask)
        {
            m_db_mask[channel] &= ~mask;
            store_channel_regs(channel);
        }

        void set_int_status_bits(unsigned int channel, uint32_t value)
        {
            m_db_int_status[channel] |= value;
            store_channel_regs(channel);
        }

        void clear_int_status_bits(unsigned int channel, uint32_t mask)
        {
            m_db_int_status[channel] &= ~mask;
            store_channel_regs(channel);
        }

        void set_int_enable(unsigned int channel, uint32_t value)
        {
            m_db_int_enable[channel] = value & 1u;
            store_channel_regs(channel);
        }

        void set_ctrl(unsigned int channel, uint32_t value)
        {
            m_db_ctrl[channel] = value & 1u;
            store_channel_regs(channel);
        }

        void clear_all_status()
        {
            for (unsigned int channel = 0; channel < DBCH_CHANNELS; ++channel) {
                m_db_status[channel] = 0;
                store_channel_regs(channel);
            }
        }

        void store_channel_regs(unsigned int channel)
        {
            const uint64_t base = DBCW0 + (DBCW_STRIDE * channel);

            store<uint32_t>(base + DBCW_ST, m_db_status[channel]);
            if (m_is_mbx) {
                store<uint32_t>(base + DBCW_ST_MSK, channel_masked_status(channel));
                store<uint32_t>(base + DBCW_INT_ST, m_db_mask[channel]);
            } else {
                store<uint32_t>(base + DBCW_INT_ST, m_db_int_status[channel]);
                store<uint32_t>(base + DBCW_INT_EN, m_db_int_enable[channel]);
            }
            store<uint32_t>(base + DBCW_CTRL, m_db_ctrl[channel]);
        }

        uint32_t combined_dbch_int_st(unsigned int word) const
        {
            uint32_t status = 0;
            const unsigned int first = word * 32;
            const unsigned int last = std::min(first + 32, m_channel_count);

            for (unsigned int channel = first; channel < last; ++channel) {
                const bool combined_enabled = (m_db_ctrl[channel] & 1u) != 0;
                const bool asserted = combined_enabled &&
                    (m_is_mbx ? (channel_masked_status(channel) != 0)
                              : ((m_db_int_status[channel] &
                                  m_db_int_enable[channel]) != 0));
                if (asserted) {
                    status |= 1u << (channel - first);
                }
            }

            return status;
        }

        void refresh_combined_irq_regs()
        {
            for (unsigned int word = 0; word < 4; ++word) {
                store<uint32_t>(CTRL_DBCH_INT_ST0 + (word * sizeof(uint32_t)),
                                combined_dbch_int_st(word));
            }
        }

        bool any_combined_irq() const
        {
            for (unsigned int word = 0; word < 4; ++word) {
                if (combined_dbch_int_st(word) != 0) {
                    return true;
                }
            }
            return false;
        }

        uint32_t read32(uint64_t offset) const
        {
            if (offset >= CTRL_DBCH_INT_ST0 && offset < CTRL_DBCH_INT_ST0 + 16 &&
                ((offset - CTRL_DBCH_INT_ST0) % sizeof(uint32_t)) == 0) {
                return combined_dbch_int_st((offset - CTRL_DBCH_INT_ST0) /
                                            sizeof(uint32_t));
            }

            unsigned int channel = 0;
            uint64_t reg_offset = 0;
            if (!decode_dbch_offset(offset, channel, reg_offset)) {
                return load<uint32_t>(offset);
            }

            if (m_is_mbx) {
                switch (reg_offset) {
                case DBCW_ST:
                    return m_db_status[channel];
                case DBCW_ST_MSK:
                    return channel_masked_status(channel);
                case DBCW_INT_ST:
                    return m_db_mask[channel];
                case DBCW_CTRL:
                    return m_db_ctrl[channel];
                default:
                    return load<uint32_t>(offset);
                }
            }

            switch (reg_offset) {
            case DBCW_ST:
                return m_db_status[channel];
            case DBCW_INT_ST:
                return m_db_int_status[channel];
            case DBCW_INT_EN:
                return m_db_int_enable[channel];
            case DBCW_CTRL:
                return m_db_ctrl[channel];
            default:
                return load<uint32_t>(offset);
            }
        }
    };

private:
    static inline mhu320ae* s_mbx = nullptr;
    static inline mhu320ae* s_pbx = nullptr;
    static inline std::unordered_map<std::string, mhu320ae*> s_mbx_by_pair;
    static inline std::unordered_map<std::string, mhu320ae*> s_pbx_by_pair;
    static inline std::unordered_map<
        std::string, std::shared_ptr<std::recursive_mutex>> s_lock_by_pair;
    static inline std::mutex s_pair_lock;

    static std::shared_ptr<std::recursive_mutex>
    pair_lock(const std::string& pair)
    {
        std::lock_guard<std::mutex> lock(s_pair_lock);
        auto& pair_mutex = s_lock_by_pair[pair];
        if (!pair_mutex) {
            pair_mutex = std::make_shared<std::recursive_mutex>();
        }
        return pair_mutex;
    }

    cci::cci_param<std::string> p_pair;
    cci::cci_param<std::string> p_protocol;
    cci::cci_param<std::string> p_frame;
    cci::cci_param<unsigned int> p_channel_count;
    cci::cci_param<unsigned int, cci::CCI_IMMUTABLE_PARAM> p_fast_channel_count;
    cci::cci_param<unsigned int, cci::CCI_IMMUTABLE_PARAM> p_fast_channel_word_bits;
    cci::cci_param<unsigned int, cci::CCI_IMMUTABLE_PARAM> p_fast_channels_per_group;
    cci::cci_param<bool, cci::CCI_IMMUTABLE_PARAM> p_ras_enable;
    cci::cci_param<bool, cci::CCI_IMMUTABLE_PARAM> p_cfg2_ns;
    cci::cci_param<uint32_t> p_feat_spt0;
    cci::cci_param<uint32_t> p_feat_spt1;
    cci::cci_param<uint32_t> p_iidr;
    cci::cci_param<uint32_t> p_aidr;
    cci::cci_param<bool> p_doorbell_commit_on_notify;
    cci::cci_param<bool> p_direct_boot_compat;
    cci::cci_param<int> p_direct_boot_status;
    cci::cci_param<std::string> p_scmi_transport;
    cci::cci_param<uint64_t> p_tx_shmem;
    cci::cci_param<uint64_t> p_rx_shmem;
    cci::cci_param<uint64_t> p_scmi_channel_stride;
    cci::cci_param<unsigned int> p_scmi_channel_base_index;
    cci::cci_param<unsigned int> p_scmi_channel_count;
    cci::cci_param<bool> p_init_shmem;
    cci::cci_param<bool> p_requester_hold_enable;
    cci::cci_param<unsigned int> p_ack_bit;
    cci::cci_param<uint32_t> p_power_domain_version;
    cci::cci_param<uint32_t> p_sys_power_version;
    cci::cci_param<uint32_t> p_power_domain_attributes;
    cci::cci_param<std::string> p_power_domain_name;
    cci::cci_param<unsigned int> p_performance_domain_count;
    cci::cci_param<bool> p_assert_power_on_reset;
    cci::cci_param<unsigned int> p_power_domain_reset_count;
    cci::cci_param<uint64_t> p_power_domain_reset_delay_ns;
    cci::cci_param<bool> p_power_domain_reset_assert_on_power_off;
    cci::cci_param<bool> p_power_domain_reset_pulse_on_power_on;
    cci::cci_param<uint64_t> p_system_power_reset_delay_ns;
    cci::cci_param<uint64_t> p_system_power_reset_pulse_width_ns;
    cci::cci_param<unsigned int> p_doorbell_ack_trigger_channel;
    cci::cci_param<uint32_t> p_doorbell_ack_trigger_value;
    cci::cci_param<unsigned int> p_doorbell_ack_channel;
    cci::cci_param<uint32_t> p_doorbell_ack_value;
    cci::cci_param<uint64_t> p_doorbell_ack_seed_address;
    cci::cci_param<std::vector<unsigned int>> p_doorbell_ack_seed_words;
    cci::cci_param<bool> p_rpmsg_ns_enable;
    cci::cci_param<std::string> p_rpmsg_ns_name;
    cci::cci_param<uint32_t> p_rpmsg_ns_remote_addr;
    cci::cci_param<uint64_t> p_rpmsg_ns_vring_address;
    cci::cci_param<unsigned int> p_rpmsg_ns_vring_num;
    cci::cci_param<unsigned int> p_rpmsg_ns_vring_align;
    cci::cci_param<unsigned int> p_rpmsg_ns_signal_channel;
    cci::cci_param<uint32_t> p_rpmsg_ns_signal_value;
    cci::cci_param<uint64_t> p_rpmsg_ns_signal_delay_ns;
    cci::cci_param<uint64_t> p_rpmsg_ns_poll_period_ns;
    cci::cci_param<unsigned int> p_rpmsg_ns_max_polls;
    cci::cci_param<uint64_t> p_synthetic_txdone_delay_ns;
    cci::cci_param<bool> p_trace;
    cci::cci_param<unsigned int> p_trace_limit;
    cci::cci_param<std::string> p_trace_file;

    struct ps_entry {
        std::vector<uint8_t> data;
        uint32_t flags = 0;
    };

    struct measurement_entry {
        bool valid = false;
        bool locked = false;
        uint32_t algorithm = 0;
        std::vector<uint8_t> sw_type;
        std::vector<uint8_t> version;
        std::vector<uint8_t> signer_id;
        std::vector<uint8_t> measurement;
    };

    struct rse_ps_request {
        uint8_t protocol = RSE_COMMS_PROTOCOL_EMBED;
        uint8_t seq = 0;
        uint16_t client_id = 0;
        uint32_t handle = 0;
        uint32_t ctrl = 0;
        uint32_t type = 0;
        unsigned int in_len = 0;
        unsigned int out_len = 0;
        std::array<std::vector<uint8_t>, PSA_MAX_IOVEC> inputs;
        std::array<uint32_t, PSA_MAX_IOVEC> out_caps {};
        std::array<uint64_t, PSA_MAX_IOVEC> out_ptrs {};
    };

    struct synthetic_postbox_completion {
        unsigned int channel;
        uint32_t mask;
        std::string reason;
    };

    struct pending_power_domain_reset {
        uint32_t domain_id;
        uint32_t power_state;
        sc_core::sc_time due_time;
    };

    mhu320ae_frame_model m_frame;
    // Cfg2 CMU1/2 have one four-byte FIFO. The receiver owns the data.
    struct fifo_state {
        uint32_t payload = 0, flags = 0, status = 0, enable = 0, control = 1;
        uint32_t acknowledgements = 0;
        bool full = false;
        bool ack = false;
    } m_fifo;
    bool m_nonsecure = true;
    std::array<uint64_t, 1024> m_fast_payload {};
    std::array<uint32_t, 32> m_fast_pending {};
    uint32_t m_fast_control = 4;
    uint32_t m_fast_group_enable = 0;
    struct ras_record {
        uint64_t control = 0;
        uint64_t status = 0;
        uint64_t address = 0;
        uint64_t misc0 = 0;
        uint64_t misc1 = 0;
    };
    std::array<ras_record, 10> m_ras {};
    std::array<uint64_t, 2> m_errins_result {};
    struct ram_fault {
        unsigned kind = 0; // 0: none, 1: SEC data, 2: SEC address, 3: DED.
        unsigned bit = 0;
    };
    std::array<std::array<ram_fault, 1024>, 2> m_ram_faults {};
    std::array<unsigned, 2> m_ecc_diagnostic_fault {};
    uint32_t m_fctrl = 0;
    unsigned m_scrub_cursor = 0;
    gs::async_event m_scrub_event;
    gs::async_event m_ras_irq_event;
    std::mutex m_ras_irq_lock;
    bool m_ras_fault_level = false;
    bool m_ras_error_level = false;
    std::array<bool, 32> m_group_irq_level {};
    bool m_operational = true;
    bool m_power_requested = false;
    bool m_power_denied = false;
    std::array<bool, 2> m_power_levels {{true, false}};
    std::shared_ptr<std::recursive_mutex> m_pair_lock;
    bool m_pending_irq_update = false;
    bool m_pending_irq_level = false;
    bool m_emitted_irq_valid = false;
    bool m_emitted_irq_level = false;
    gs::async_event m_irq_update_event;
    std::mutex m_irq_update_lock;
    std::array<uint32_t, 256> m_power_domain_states {};
    std::array<uint32_t, SCMI_PERF_MAX_DOMAINS> m_performance_levels {};
    std::array<uint32_t, SCMI_PERF_MAX_DOMAINS> m_performance_max_limits {};
    std::array<uint32_t, SCMI_PERF_MAX_DOMAINS> m_performance_min_limits {};
    uint32_t m_power_domain_state = 0;
    std::deque<bool> m_pending_power_on_resets;
    sc_core::sc_event m_power_on_reset_event;
    std::deque<pending_power_domain_reset> m_pending_power_domain_resets;
    sc_core::sc_event_queue m_power_domain_reset_events;
    bool m_pending_system_power_reset_valid = false;
    uint32_t m_pending_system_power_state = 0;
    sc_core::sc_event m_system_power_reset_event;
    bool m_rpmsg_ns_pending = false;
    bool m_rpmsg_ns_sent = false;
    uint16_t m_rpmsg_ns_last_avail_idx = 0;
    unsigned int m_rpmsg_ns_poll_count = 0;
    sc_core::sc_event m_rpmsg_ns_event;
    std::array<bool, DBCH_CHANNELS> m_requester_hold_pending {};
    std::array<unsigned int, DBCH_CHANNELS> m_requester_hold_requester {};
    sc_core::sc_event m_requester_hold_event;
    unsigned int m_trace_count = 0;
    std::vector<unsigned int> m_doorbell_ack_seed_words;
    std::deque<synthetic_postbox_completion> m_synthetic_postbox_completions;
    sc_core::sc_event m_synthetic_postbox_completion_event;
    std::ofstream m_trace_stream;
    std::mutex m_trace_lock;
    std::unordered_map<uint64_t, ps_entry> m_ps_store;
    std::array<measurement_entry, TFM_MEASUREMENT_SLOT_COUNT> m_measurements {};
    bool m_reset_asserted = false;
    runtime_doorbell_fault_state m_runtime_doorbell_fault;

    bool is_mbx() const { return p_frame.get_value() == "mbx"; }

    unsigned int channel_count() const
    {
        return std::max(1u, std::min(p_channel_count.get_value(), DBCH_CHANNELS));
    }

    unsigned int notify_channel() const { return channel_count() - 1; }

    bool scmi_channel_in_range(unsigned int channel) const
    {
        const unsigned int base = p_scmi_channel_base_index.get_value();
        return channel >= base &&
               (channel - base) < p_scmi_channel_count.get_value();
    }

    void trace_event(const char* event, const std::string& detail = "")
    {
        if (!p_trace.get_value()) {
            return;
        }

        std::lock_guard<std::mutex> lock(m_trace_lock);
        if (m_trace_count >= p_trace_limit.get_value()) {
            return;
        }

        std::ostream* out = &std::cerr;
        const std::string trace_file = p_trace_file.get_value();
        if (!trace_file.empty()) {
            if (!m_trace_stream.is_open()) {
                m_trace_stream.open(trace_file, std::ios::out | std::ios::app);
                if (!m_trace_stream) {
                    std::cerr << name() << " mhu_trace_error file=" << trace_file
                              << std::endl;
                    return;
                }
            }
            out = &m_trace_stream;
        }

        ++m_trace_count;
        *out << name()
             << " mhu_trace event=" << event
             << " frame=" << p_frame.get_value()
             << " pair=" << p_pair.get_value()
             << " protocol=" << p_protocol.get_value()
             << " sc_time=" << sc_core::sc_time_stamp();
        if (!detail.empty()) {
            *out << " " << detail;
        }
        *out << std::endl;
    }

    template <typename T>
    void store(uint64_t offset, T value)
    {
        m_frame.store(offset, value);
    }

    template <typename T>
    T load(uint64_t offset) const
    {
        return m_frame.load<T>(offset);
    }

    bool mem_access(tlm::tlm_command command, uint64_t address, void* data, unsigned int len)
    {
        tlm::tlm_generic_payload trans;
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;

        trans.set_command(command);
        trans.set_address(address);
        trans.set_data_ptr(static_cast<unsigned char*>(data));
        trans.set_data_length(len);
        trans.set_streaming_width(len);
        trans.set_byte_enable_ptr(nullptr);
        trans.set_byte_enable_length(0);
        trans.set_dmi_allowed(false);
        initiator_socket->b_transport(trans, delay);
        return trans.is_response_ok();
    }

    uint32_t mem_read32(uint64_t address)
    {
        uint32_t value = 0;
        mem_access(tlm::TLM_READ_COMMAND, address, &value, sizeof(value));
        return value;
    }

    uint16_t mem_read16(uint64_t address)
    {
        uint16_t value = 0;
        mem_access(tlm::TLM_READ_COMMAND, address, &value, sizeof(value));
        return value;
    }

    uint64_t mem_read64(uint64_t address)
    {
        uint64_t value = 0;
        mem_access(tlm::TLM_READ_COMMAND, address, &value, sizeof(value));
        return value;
    }

    void mem_write(uint64_t address, const void* data, unsigned int len)
    {
        std::vector<uint8_t> tmp(len);
        std::memcpy(tmp.data(), data, len);
        mem_access(tlm::TLM_WRITE_COMMAND, address, tmp.data(), len);
    }

    void mem_write32(uint64_t address, uint32_t value)
    {
        mem_write(address, &value, sizeof(value));
    }

    void mem_write16(uint64_t address, uint16_t value)
    {
        mem_write(address, &value, sizeof(value));
    }

    void write_power_on_reset(bool asserted)
    {
        std::ostringstream detail;
        detail << "asserted=" << asserted
               << " bound=" << (power_on_reset.size() != 0);
        trace_event("power-on-reset-write", detail.str());
        if (power_on_reset.size() != 0) {
            power_on_reset->write(asserted);
        }
    }

    void write_power_domain_reset(uint32_t domain_id, bool asserted)
    {
        if (domain_id < power_domain_reset.size() &&
            power_domain_reset[domain_id].size() != 0) {
            power_domain_reset[domain_id]->write(asserted);
        }
    }

    void write_system_reset(bool asserted)
    {
        system_reset.async_write_vector({ asserted });
    }

    static bool power_state_is_on(uint32_t power_state)
    {
        return (power_state & 0xfu) == 1u;
    }

    static bool power_state_is_off(uint32_t power_state)
    {
        return (power_state & 0xfu) == 0u;
    }

    static bool sys_power_state_is_reset(uint32_t system_state)
    {
        return system_state == SCMI_SYS_POWER_COLD_RESET ||
               system_state == SCMI_SYS_POWER_WARM_RESET;
    }

    void drive_power_domain_reset(uint32_t domain_id, uint32_t power_state)
    {
        if (power_state_is_on(power_state)) {
            if (p_power_domain_reset_pulse_on_power_on.get_value()) {
                write_power_domain_reset(domain_id, true);
            }
            write_power_domain_reset(domain_id, false);
            schedule_power_on_reset(false);
        } else if (power_state_is_off(power_state)) {
            if (p_power_domain_reset_assert_on_power_off.get_value()) {
                write_power_domain_reset(domain_id, true);
                schedule_power_on_reset(true);
            } else {
                std::ostringstream detail;
                detail << "domain=" << domain_id
                       << " power_state=0x" << std::hex << power_state << std::dec;
                trace_event("power-domain-reset-off-assert-skipped", detail.str());
            }
        }
    }

    void apply_power_domain_state(uint32_t domain_id, uint32_t power_state)
    {
        {
            std::ostringstream detail;
            detail << "domain=" << domain_id
                   << " power_state=0x" << std::hex << power_state << std::dec;
            trace_event("power-domain-apply", detail.str());
        }

        if (domain_id < m_power_domain_states.size()) {
            m_power_domain_states[domain_id] = power_state;
        }
        m_power_domain_state = power_state;

        const uint64_t reset_delay_ns = p_power_domain_reset_delay_ns.get_value();
        const sc_core::sc_time reset_delay(reset_delay_ns, sc_core::SC_NS);
        const sc_core::sc_time due_time = sc_core::sc_time_stamp() + reset_delay;
        const auto position = std::upper_bound(
            m_pending_power_domain_resets.begin(),
            m_pending_power_domain_resets.end(), due_time,
            [](const sc_core::sc_time& due,
               const pending_power_domain_reset& pending) {
                return due < pending.due_time;
            });
        m_pending_power_domain_resets.insert(
            position, { domain_id, power_state, due_time });
        m_power_domain_reset_events.notify(reset_delay);

        {
            std::ostringstream detail;
            detail << "domain=" << domain_id
                   << " stored_state=0x" << std::hex
                   << read_power_domain_state(domain_id) << std::dec
                   << " reset_delay_ns=" << reset_delay_ns;
            trace_event("power-domain-reset-scheduled", detail.str());
        }
    }

    uint32_t read_power_domain_state(uint32_t domain_id) const
    {
        if (domain_id < m_power_domain_states.size()) {
            return m_power_domain_states[domain_id];
        }

        return m_power_domain_state;
    }

protected:
    void schedule_power_on_reset(bool asserted)
    {
        m_pending_power_on_resets.push_back(asserted);
        std::ostringstream detail;
        detail << "asserted=" << asserted
               << " queue_depth=" << m_pending_power_on_resets.size();
        trace_event("power-on-reset-scheduled", detail.str());
        m_power_on_reset_event.notify(sc_core::SC_ZERO_TIME);
    }

private:
    void emit_power_on_reset()
    {
        for (;;) {
            while (m_pending_power_on_resets.empty()) {
                wait(m_power_on_reset_event);
            }
            while (!m_pending_power_on_resets.empty()) {
                const bool asserted = m_pending_power_on_resets.front();
                m_pending_power_on_resets.pop_front();
                write_power_on_reset(asserted);
                wait(sc_core::SC_ZERO_TIME);
            }
        }
    }

    void emit_power_domain_reset()
    {
        for (;;) {
            while (m_pending_power_domain_resets.empty() ||
                   m_pending_power_domain_resets.front().due_time >
                       sc_core::sc_time_stamp()) {
                wait(m_power_domain_reset_events.default_event());
            }

            const pending_power_domain_reset pending = m_pending_power_domain_resets.front();
            m_pending_power_domain_resets.pop_front();

            {
                std::ostringstream detail;
                detail << "domain=" << pending.domain_id
                       << " power_state=0x" << std::hex << pending.power_state << std::dec;
                trace_event("power-domain-reset-drive", detail.str());
            }
            drive_power_domain_reset(pending.domain_id, pending.power_state);
            trace_event("power-domain-reset-driven");
        }
    }

    void schedule_system_power_reset(uint32_t system_state)
    {
        if (!sys_power_state_is_reset(system_state)) {
            std::ostringstream detail;
            detail << "system_state=0x" << std::hex << system_state << std::dec;
            trace_event("system-power-reset-skipped", detail.str());
            return;
        }

        m_pending_system_power_state = system_state;
        m_pending_system_power_reset_valid = true;
        const uint64_t reset_delay_ns = p_system_power_reset_delay_ns.get_value();
        if (reset_delay_ns == 0) {
            m_system_power_reset_event.notify(sc_core::SC_ZERO_TIME);
        } else {
            m_system_power_reset_event.notify(
                sc_core::sc_time(reset_delay_ns, sc_core::SC_NS));
        }

        std::ostringstream detail;
        detail << "system_state=0x" << std::hex << system_state
               << std::dec << " reset_delay_ns=" << reset_delay_ns;
        trace_event("system-power-reset-scheduled", detail.str());
    }

    void emit_system_power_reset()
    {
        for (;;) {
            wait(m_system_power_reset_event);
            if (!m_pending_system_power_reset_valid) {
                continue;
            }

            const uint32_t system_state = m_pending_system_power_state;
            m_pending_system_power_reset_valid = false;

            {
                std::ostringstream detail;
                detail << "system_state=0x" << std::hex << system_state
                       << std::dec;
                trace_event("system-power-reset-drive", detail.str());
            }

            write_system_reset(true);
            const uint64_t pulse_width_ns = p_system_power_reset_pulse_width_ns.get_value();
            if (pulse_width_ns == 0) {
                wait(sc_core::SC_ZERO_TIME);
            } else {
                wait(sc_core::sc_time(pulse_width_ns, sc_core::SC_NS));
            }
            write_system_reset(false);
            trace_event("system-power-reset-driven");
        }
    }

    static uint8_t msg_id(uint32_t header) { return header & 0xffu; }
    static uint8_t protocol_id(uint32_t header) { return (header >> 10) & 0xffu; }

    mhu320ae* paired_mbx() const
    {
        const auto it = s_mbx_by_pair.find(p_pair.get_value());
        if (it != s_mbx_by_pair.end()) {
            return it->second->m_reset_asserted ? nullptr : it->second;
        }

        if (!p_pair.get_value().empty()) {
            return nullptr;
        }

        return s_mbx != nullptr && !s_mbx->m_reset_asserted ? s_mbx : nullptr;
    }

    mhu320ae* paired_pbx() const
    {
        const auto it = s_pbx_by_pair.find(p_pair.get_value());
        if (it != s_pbx_by_pair.end()) {
            return it->second->m_reset_asserted ? nullptr : it->second;
        }

        if (!p_pair.get_value().empty()) {
            return nullptr;
        }

        return s_pbx != nullptr && !s_pbx->m_reset_asserted ? s_pbx : nullptr;
    }

    void initialize_scmi_shared_memory()
    {
        if (is_mbx() || !p_init_shmem.get_value()) {
            return;
        }

        for (unsigned int channel = 0;
             channel < p_scmi_channel_count.get_value(); ++channel) {
            mem_write32(p_tx_shmem.get_value() +
                            (p_scmi_channel_stride.get_value() * channel) +
                            SCMI_CHAN_STATUS,
                        SCMI_CHAN_FREE);
        }
        mem_write32(p_rx_shmem.get_value() + SCMI_CHAN_STATUS,
                    SCMI_CHAN_FREE);
    }

    void apply_reset(bool asserted)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        m_reset_asserted = asserted;
        if (!asserted) {
            initialize_scmi_shared_memory();
            trace_event("reset-deasserted");
            return;
        }

        m_runtime_doorbell_fault.armed = false;

        m_frame.configure(is_mbx(), channel_count(), p_feat_spt0.get_value(),
                          p_cfg2_ns.get_value() ? 1 : 0,
                          p_cfg2_ns.get_value() ? 0x2000 : p_iidr.get_value(),
                          p_aidr.get_value());
        reset_fast_ras();
        m_pending_power_on_resets.clear();
        m_pending_power_domain_resets.clear();
        m_power_domain_reset_events.cancel_all();
        m_pending_system_power_reset_valid = false;
        m_system_power_reset_event.cancel();
        m_rpmsg_ns_pending = false;
        m_rpmsg_ns_sent = false;
        m_rpmsg_ns_last_avail_idx = 0;
        m_rpmsg_ns_poll_count = 0;
        m_synthetic_postbox_completions.clear();
        m_synthetic_postbox_completion_event.cancel();
        for (unsigned int channel = 0; channel < DBCH_CHANNELS; ++channel) {
            if (m_requester_hold_pending[channel]) {
                const unsigned int requester = m_requester_hold_requester[channel];
                if (requester < requester_hold.size() &&
                    requester_hold[requester].size() != 0) {
                    requester_hold[requester]->write(false);
                }
            }
            m_requester_hold_pending[channel] = false;
            m_requester_hold_requester[channel] = 0;
        }
        update_combined_irq();
        trace_event("reset-asserted");
    }

    bool decode_dbch_offset(uint64_t offset, unsigned int& channel,
                            uint64_t& reg_offset) const
    {
        return m_frame.decode_dbch_offset(offset, channel, reg_offset);
    }

    uint32_t channel_masked_status(unsigned int channel) const
    {
        return m_frame.channel_masked_status(channel);
    }

    void store_channel_regs(unsigned int channel)
    {
        m_frame.store_channel_regs(channel);
    }

    uint32_t combined_dbch_int_st(unsigned int word) const
    {
        return m_frame.combined_dbch_int_st(word);
    }

    void update_combined_irq()
    {
        {
            std::lock_guard<std::mutex> lock(m_ras_irq_lock);
            for (unsigned group = 0; group < m_group_irq_level.size(); ++group) {
                const bool level = is_mbx() && group < fast_groups() &&
                    (m_fast_control & 4) && m_fast_pending[group];
                if (!level && m_group_irq_level[group] && fch_irq[group].size()) {
                    fch_irq[group]->write(false);
                }
                m_group_irq_level[group] = level;
            }
            m_ras_irq_event.notify(sc_core::SC_ZERO_TIME);
        }
        m_frame.refresh_combined_irq_regs();
        const bool level = m_frame.any_combined_irq() || fast_group_status() != 0 || fifo_irq();
        {
            std::lock_guard<std::mutex> lock(m_irq_update_lock);
            m_pending_irq_level = level;
            m_pending_irq_update = true;
            /*
             * Serialize the socket write with an in-flight asynchronous
             * assertion. A mailbox clear can run inside a guest ISR, so the
             * deassertion must be visible before its MMIO write returns.
             */
            if (!level && m_emitted_irq_valid && m_emitted_irq_level) {
                m_pending_irq_update = false;
                if (p_trace.get_value()) {
                    trace_event("combined-irq", "level=false bound=" +
                        std::string(irq.size() != 0 ? "true" : "false") +
                        " synchronous=true");
                }
                if (irq.size() != 0) {
                    irq->write(false);
                }
                m_emitted_irq_level = false;
                return;
            }
        }
        m_irq_update_event.notify(sc_core::SC_ZERO_TIME);
    }

    void emit_combined_irq()
    {
        std::lock_guard<std::mutex> lock(m_irq_update_lock);
        if (!m_pending_irq_update) {
            return;
        }
        const bool level = m_pending_irq_level;
        m_pending_irq_update = false;

        if (p_trace.get_value()) {
            std::ostringstream detail;
            detail << "level=" << std::boolalpha << level
                   << " bound=" << (irq.size() != 0);
            trace_event("combined-irq", detail.str());
        }

        if (irq.size() != 0 &&
            (!m_emitted_irq_valid || level != m_emitted_irq_level)) {
            irq->write(level);
            m_emitted_irq_level = level;
            m_emitted_irq_valid = true;
        }
    }

    uint32_t read32(uint64_t offset) const
    {
        return m_frame.read32(offset);
    }

    static uint32_t read_le32(const std::vector<uint8_t>& in, size_t offset)
    {
        if (offset + sizeof(uint32_t) > in.size()) {
            return 0;
        }

        return static_cast<uint32_t>(in[offset]) |
               (static_cast<uint32_t>(in[offset + 1]) << 8) |
               (static_cast<uint32_t>(in[offset + 2]) << 16) |
               (static_cast<uint32_t>(in[offset + 3]) << 24);
    }

    static uint16_t read_le16(const std::vector<uint8_t>& in, size_t offset)
    {
        if (offset + sizeof(uint16_t) > in.size()) {
            return 0;
        }

        return static_cast<uint16_t>(in[offset]) |
               (static_cast<uint16_t>(in[offset + 1]) << 8);
    }

    static uint64_t read_le64(const std::vector<uint8_t>& in, size_t offset)
    {
        if (offset + sizeof(uint64_t) > in.size()) {
            return 0;
        }

        uint64_t value = 0;
        for (unsigned int byte = 0; byte < sizeof(value); ++byte) {
            value |= static_cast<uint64_t>(in[offset + byte]) << (byte * 8);
        }
        return value;
    }

    bool mem_read_bytes(uint64_t address, std::vector<uint8_t>& out)
    {
        if (out.empty()) {
            return true;
        }
        return mem_access(tlm::TLM_READ_COMMAND, address, out.data(), out.size());
    }

    bool mem_write_bytes(uint64_t address, const std::vector<uint8_t>& in)
    {
        if (in.empty()) {
            return true;
        }
        return mem_access(tlm::TLM_WRITE_COMMAND, address,
                          const_cast<uint8_t*>(in.data()), in.size());
    }

    static unsigned int rse_ctrl_type(uint32_t ctrl)
    {
        return ctrl & 0xffffu;
    }

    static unsigned int rse_ctrl_out_len(uint32_t ctrl)
    {
        return (ctrl >> 16) & 0x7u;
    }

    static unsigned int rse_ctrl_in_len(uint32_t ctrl)
    {
        return (ctrl >> 24) & 0x7u;
    }

    uint64_t scmi_shmem(unsigned int channel) const
    {
        const unsigned int base = p_scmi_channel_base_index.get_value();
        const unsigned int slot = channel >= base ? channel - base : channel;

        return p_tx_shmem.get_value() + (p_scmi_channel_stride.get_value() * slot);
    }

    uint32_t scmi_message_capacity() const
    {
        const uint32_t stride = p_scmi_channel_stride.get_value();
        if (stride == 0) {
            return SCMI_MAX_MESSAGE_LENGTH;
        }
        if (stride <= SCMI_HEADER) {
            return 0;
        }
        return std::min<uint32_t>(SCMI_MAX_MESSAGE_LENGTH,
                                  stride - SCMI_HEADER);
    }

    void write_scmi_response(unsigned int channel, uint32_t header, uint32_t status,
                             const std::vector<uint8_t>& payload)
    {
        const uint64_t shmem = scmi_shmem(channel);
        const uint32_t length = 8 + payload.size();

        {
            std::ostringstream detail;
            detail << "channel=" << channel
                   << " shmem=0x" << std::hex << shmem
                   << " header=0x" << header
                   << " status=0x" << status
                   << std::dec << " length=" << length
                   << " payload_len=" << payload.size();
            trace_event("scmi-write-response", detail.str());
        }

        mem_write32(shmem + SCMI_LENGTH, length);
        mem_write32(shmem + SCMI_HEADER, header);
        mem_write32(shmem + SCMI_PAYLOAD, status);
        if (!payload.empty()) {
            mem_write(shmem + SCMI_PAYLOAD + sizeof(status), payload.data(), payload.size());
        }
        mem_write32(shmem + SCMI_CHAN_STATUS, SCMI_CHAN_FREE);
        trace_event("scmi-response-written");
    }

    std::vector<uint8_t> read_scmi_request_payload(unsigned int channel, uint32_t length)
    {
        const uint64_t shmem = scmi_shmem(channel);
        if (length <= sizeof(uint32_t)) {
            return {};
        }

        std::vector<uint8_t> payload(length - sizeof(uint32_t));
        mem_access(tlm::TLM_READ_COMMAND, shmem + SCMI_PAYLOAD, payload.data(),
                   payload.size());
        return payload;
    }

    static void append_u32(std::vector<uint8_t>& out, uint32_t value)
    {
        out.push_back(value & 0xffu);
        out.push_back((value >> 8) & 0xffu);
        out.push_back((value >> 16) & 0xffu);
        out.push_back((value >> 24) & 0xffu);
    }

    static void append_u16(std::vector<uint8_t>& out, uint16_t value)
    {
        out.push_back(value & 0xffu);
        out.push_back((value >> 8) & 0xffu);
    }

    static uint64_t align_up(uint64_t value, uint64_t align)
    {
        if (align == 0) {
            return value;
        }

        return (value + align - 1) & ~(align - 1);
    }

    static std::vector<uint8_t> fixed_string(const char* value)
    {
        std::vector<uint8_t> out(16, 0);
        std::strncpy(reinterpret_cast<char*>(out.data()), value, out.size() - 1);
        return out;
    }

    std::vector<uint8_t> fixed_param_string(const std::string& value)
    {
        std::vector<uint8_t> out(16, 0);
        std::strncpy(reinterpret_cast<char*>(out.data()), value.c_str(), out.size() - 1);
        return out;
    }

    std::vector<uint8_t> scmi_supported_protocols() const
    {
        if (p_scmi_transport.get_value() == "linux-stub") {
            return {SCMI_PROTOCOL_BASE};
        }
        if (p_scmi_transport.get_value() == "pfdi-monitor") {
            return {SCMI_PROTOCOL_BASE, SCMI_PROTOCOL_PFDI_MONITOR};
        }

        return {
            SCMI_PROTOCOL_BASE,
            SCMI_PROTOCOL_POWER_DOMAIN,
            SCMI_PROTOCOL_SYS_POWER,
            SCMI_PROTOCOL_PERFORMANCE,
        };
    }

    void respond_scmi_base(uint32_t header, uint32_t& status, std::vector<uint8_t>& payload)
    {
        switch (msg_id(header)) {
        case 0x0:
            append_u32(payload, 0x00020001);
            break;
        case 0x1:
            payload = {
                static_cast<uint8_t>(scmi_supported_protocols().size()),
                1,
                0,
                0,
            };
            break;
        case 0x2:
            append_u32(payload, 0);
            break;
        case 0x3:
            payload = fixed_string("QBox");
            break;
        case 0x4:
            payload = fixed_string("RD-Aspen");
            break;
        case 0x5:
            append_u32(payload, 1);
            break;
        case 0x6:
            {
                const auto protocols = scmi_supported_protocols();
                append_u32(payload, static_cast<uint32_t>(protocols.size()));
                payload.insert(payload.end(), protocols.begin(), protocols.end());
                while ((payload.size() - sizeof(uint32_t)) % sizeof(uint32_t) != 0) {
                    payload.push_back(0);
                }
            }
            break;
        case 0x7:
            append_u32(payload, 0);
            {
                auto name = fixed_string("platform");
                payload.insert(payload.end(), name.begin(), name.end());
            }
            break;
        case 0x8:
            break;
        default:
            status = SCMI_ERR_SUPPORT;
            break;
        }
    }

    void respond_scmi_power_domain(uint32_t header, const std::vector<uint8_t>& request,
                                   uint32_t& status, std::vector<uint8_t>& payload)
    {
        switch (msg_id(header)) {
        case 0x0:
            append_u32(payload, p_power_domain_version.get_value());
            break;
        case 0x2:
            switch (read_le32(request, 0)) {
            case 0x4:
            case 0x5:
                append_u32(payload, 0);
                break;
            default:
                status = SCMI_ERR_SUPPORT;
                append_u32(payload, 0);
                break;
            }
            break;
        case 0x3: {
            append_u32(payload, p_power_domain_attributes.get_value());
            auto name = fixed_param_string(p_power_domain_name.get_value());
            payload.insert(payload.end(), name.begin(), name.end());
            break;
        }
        case 0x4:
            {
                std::ostringstream detail;
                detail << "domain=" << read_le32(request, sizeof(uint32_t))
                       << " flags=0x" << std::hex << read_le32(request, 0)
                       << " power_state=0x"
                       << read_le32(request, sizeof(uint32_t) * 2)
                       << std::dec;
                trace_event("scmi-power-state-set", detail.str());
            }
            apply_power_domain_state(read_le32(request, sizeof(uint32_t)),
                                     read_le32(request, sizeof(uint32_t) * 2));
            break;
        case 0x5:
            {
                std::ostringstream detail;
                detail << "domain=" << read_le32(request, 0)
                       << " power_state=0x" << std::hex
                       << read_power_domain_state(read_le32(request, 0))
                       << std::dec;
                trace_event("scmi-power-state-get", detail.str());
            }
            append_u32(payload, read_power_domain_state(read_le32(request, 0)));
            break;
        default:
            status = SCMI_ERR_SUPPORT;
            break;
        }
    }

    void respond_scmi_sys_power(uint32_t header, const std::vector<uint8_t>& request,
                                uint32_t& status,
                                std::vector<uint8_t>& payload)
    {
        switch (msg_id(header)) {
        case 0x0:
            append_u32(payload, p_sys_power_version.get_value());
            break;
        case SCMI_MSG_PROTOCOL_MESSAGE_ATTRIBUTES:
            switch (read_le32(request, 0)) {
            case SCMI_SYS_POWER_STATE_SET:
            case SCMI_SYS_POWER_STATE_NOTIFY:
                break;
            default:
                status = SCMI_ERR_SUPPORT;
                break;
            }
            append_u32(payload, 0);
            break;
        case SCMI_SYS_POWER_STATE_SET:
            {
                const uint32_t flags = read_le32(request, 0);
                const uint32_t system_state = read_le32(request, sizeof(uint32_t));
                std::ostringstream detail;
                detail << "flags=0x" << std::hex << flags
                       << " system_state=0x" << system_state << std::dec;
                trace_event("scmi-sys-power-state-set", detail.str());
                schedule_system_power_reset(system_state);
            }
            break;
        case SCMI_SYS_POWER_STATE_NOTIFY:
            {
                std::ostringstream detail;
                detail << "notify_enable=" << read_le32(request, 0);
                trace_event("scmi-sys-power-state-notify", detail.str());
            }
            break;
        default:
            status = SCMI_ERR_SUPPORT;
            break;
        }
    }

    void respond_scmi_performance(uint32_t header, const std::vector<uint8_t>& request,
                                  uint32_t& status, std::vector<uint8_t>& payload)
    {
        const auto valid_domain = [&](uint32_t domain) {
            return domain < p_performance_domain_count.get_value();
        };
        const auto opp_level = [](unsigned int index) {
            switch (index) {
            case 0:
                return 1800u;
            case 1:
                return 2000u;
            default:
                return 2500u;
            }
        };
        const auto valid_level = [](uint32_t level) {
            return level == 1800u || level == 2000u || level == 2500u;
        };
        const auto opp_power = [](unsigned int index) {
            switch (index) {
            case 0:
                return 100u;
            case 1:
                return 200u;
            default:
                return 300u;
            }
        };
        const auto append_opp = [&](unsigned int index) {
            const uint32_t level = opp_level(index);
            append_u32(payload, level);
            append_u32(payload, opp_power(index));
            append_u16(payload, 1000);
            append_u16(payload, 0);
            append_u32(payload, level * 1000u);
            append_u32(payload, index);
        };

        switch (msg_id(header)) {
        case 0x0:
            append_u32(payload, SCMI_PERFORMANCE_VERSION);
            break;
        case 0x1:
            append_u16(payload, static_cast<uint16_t>(
                p_performance_domain_count.get_value()));
            append_u16(payload, 0);
            append_u32(payload, 0);
            append_u32(payload, 0);
            append_u32(payload, 0);
            break;
        case SCMI_MSG_PROTOCOL_MESSAGE_ATTRIBUTES:
            switch (read_le32(request, 0)) {
            case 0x0:
            case 0x1:
            case SCMI_MSG_PROTOCOL_MESSAGE_ATTRIBUTES:
            case SCMI_PERF_DOMAIN_ATTRIBUTES:
            case SCMI_PERF_DESCRIBE_LEVELS:
            case SCMI_PERF_LIMITS_SET:
            case SCMI_PERF_LIMITS_GET:
            case SCMI_PERF_LEVEL_SET:
            case SCMI_PERF_LEVEL_GET:
            case SCMI_PERF_NOTIFY_LIMITS:
            case SCMI_PERF_NOTIFY_LEVEL:
                append_u32(payload, 0);
                break;
            default:
                status = SCMI_ERR_SUPPORT;
                append_u32(payload, 0);
                break;
            }
            break;
        case SCMI_PERF_DOMAIN_ATTRIBUTES: {
            const uint32_t domain = read_le32(request, 0);
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
                break;
            }

            append_u32(payload, SCMI_PERF_DOMAIN_SUPPORTS_SET_LIMITS |
                                SCMI_PERF_DOMAIN_SUPPORTS_SET_LEVEL |
                                SCMI_PERF_DOMAIN_SUPPORTS_LIMIT_NOTIFY |
                                SCMI_PERF_DOMAIN_SUPPORTS_LEVEL_NOTIFY);
            append_u32(payload, 0);
            append_u32(payload, SCMI_PERF_SUSTAINED_FREQ_KHZ);
            append_u32(payload, SCMI_PERF_MAX_LEVEL);
            auto name = fixed_param_string("APCPU" + std::to_string(domain));
            payload.insert(payload.end(), name.begin(), name.end());
            break;
        }
        case SCMI_PERF_DESCRIBE_LEVELS: {
            const uint32_t domain = read_le32(request, 0);
            const uint32_t skip = read_le32(request, sizeof(uint32_t));
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
                break;
            }

            const uint32_t returned =
                skip < SCMI_PERF_OPP_COUNT ? SCMI_PERF_OPP_COUNT - skip : 0;
            append_u16(payload, static_cast<uint16_t>(returned));
            append_u16(payload, 0);
            for (uint32_t index = skip; index < SCMI_PERF_OPP_COUNT; ++index) {
                append_opp(index);
            }
            break;
        }
        case SCMI_PERF_LIMITS_SET: {
            const uint32_t domain = read_le32(request, 0);
            const uint32_t maximum = read_le32(request, sizeof(uint32_t));
            const uint32_t minimum = read_le32(request, sizeof(uint32_t) * 2);
            if (request.size() < sizeof(uint32_t) * 3 ||
                !valid_domain(domain) || !valid_level(maximum) ||
                !valid_level(minimum) || minimum > maximum) {
                status = SCMI_ERR_PARAM;
                break;
            }
            m_performance_max_limits[domain] = maximum;
            m_performance_min_limits[domain] = minimum;
            const uint32_t current = m_performance_levels[domain];
            if (current != 0 && (current < minimum || current > maximum)) {
                m_performance_levels[domain] = maximum;
            }
            break;
        }
        case SCMI_PERF_LIMITS_GET: {
            const uint32_t domain = read_le32(request, 0);
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
                break;
            }
            append_u32(payload, m_performance_max_limits[domain] != 0 ?
                m_performance_max_limits[domain] : SCMI_PERF_MAX_LEVEL);
            append_u32(payload, m_performance_min_limits[domain] != 0 ?
                m_performance_min_limits[domain] : SCMI_PERF_MIN_LEVEL);
            break;
        }
        case SCMI_PERF_LEVEL_SET: {
            const uint32_t domain = read_le32(request, 0);
            const uint32_t level = read_le32(request, sizeof(uint32_t));
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
                break;
            }
            const uint32_t maximum = m_performance_max_limits[domain] != 0 ?
                m_performance_max_limits[domain] : SCMI_PERF_MAX_LEVEL;
            const uint32_t minimum = m_performance_min_limits[domain] != 0 ?
                m_performance_min_limits[domain] : SCMI_PERF_MIN_LEVEL;
            if (request.size() < sizeof(uint32_t) * 2 ||
                !valid_level(level) || level < minimum || level > maximum) {
                status = SCMI_ERR_PARAM;
                break;
            }
            m_performance_levels[domain] = level;
            break;
        }
        case SCMI_PERF_LEVEL_GET: {
            const uint32_t domain = read_le32(request, 0);
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
                break;
            }
            const uint32_t level = m_performance_levels[domain] != 0 ?
                m_performance_levels[domain] : SCMI_PERF_MAX_LEVEL;
            append_u32(payload, level);
            break;
        }
        case SCMI_PERF_NOTIFY_LIMITS:
        case SCMI_PERF_NOTIFY_LEVEL: {
            const uint32_t domain = read_le32(request, 0);
            if (!valid_domain(domain)) {
                status = SCMI_ERR_PARAM;
            }
            break;
        }
        default:
            status = SCMI_ERR_SUPPORT;
            break;
        }
    }

    void respond_scmi_pfdi_monitor(uint32_t header, uint32_t& status,
                                   std::vector<uint8_t>& payload)
    {
        switch (msg_id(header)) {
        case 0x0:
            append_u32(payload, SCMI_PFDI_MONITOR_VERSION);
            break;
        case 0x3:
        case 0x4:
            break;
        default:
            status = SCMI_ERR_SUPPORT;
            break;
        }
    }

    void respond_scmi(unsigned int channel)
    {
        const uint64_t shmem = scmi_shmem(channel);
        const uint32_t length = mem_read32(shmem + SCMI_LENGTH);
        const uint32_t header = mem_read32(shmem + SCMI_HEADER);
        const uint32_t capacity = scmi_message_capacity();
        const bool valid_length = length >= sizeof(uint32_t) && length <= capacity;
        std::vector<uint8_t> request;
        std::vector<uint8_t> payload;
        uint32_t status = valid_length ? SCMI_SUCCESS : SCMI_ERR_PROTOCOL;

        if (valid_length) {
            request = read_scmi_request_payload(channel, length);
        } else {
            std::ostringstream detail;
            detail << "channel=" << channel
                   << " length=" << length
                   << " capacity=" << capacity;
            trace_event("scmi-malformed-length", detail.str());
        }

        {
            std::ostringstream detail;
            detail << "channel=" << channel
                   << " shmem=0x" << std::hex << shmem
                   << " header=0x" << header
                   << " protocol=0x" << static_cast<unsigned int>(protocol_id(header))
                   << " msg=0x" << static_cast<unsigned int>(msg_id(header))
                   << std::dec << " length=" << length
                   << " request_len=" << request.size();
            trace_event("scmi-request", detail.str());
        }

        const bool unsupported_linux_service =
            p_scmi_transport.get_value() == "linux-stub" &&
            protocol_id(header) != SCMI_PROTOCOL_BASE;
        if (valid_length && unsupported_linux_service) {
            status = SCMI_ERR_SUPPORT;
        } else if (valid_length) {
            switch (protocol_id(header)) {
            case SCMI_PROTOCOL_BASE:
                respond_scmi_base(header, status, payload);
                break;
            case SCMI_PROTOCOL_POWER_DOMAIN:
                respond_scmi_power_domain(header, request, status, payload);
                break;
            case SCMI_PROTOCOL_SYS_POWER:
                respond_scmi_sys_power(header, request, status, payload);
                break;
            case SCMI_PROTOCOL_PERFORMANCE:
                respond_scmi_performance(header, request, status, payload);
                break;
            case SCMI_PROTOCOL_PFDI_MONITOR:
                if (p_scmi_transport.get_value() == "pfdi-monitor") {
                    respond_scmi_pfdi_monitor(header, status, payload);
                } else {
                    status = SCMI_ERR_SUPPORT;
                }
                break;
            default:
                status = SCMI_ERR_SUPPORT;
                break;
            }
        }

        {
            std::ostringstream detail;
            detail << "channel=" << channel
                   << " header=0x" << std::hex << header
                   << " status=0x" << status
                   << std::dec << " payload_len=" << payload.size();
            trace_event("scmi-response", detail.str());
        }
        write_scmi_response(channel, header, status, payload);
        if (auto mbx = paired_mbx()) {
            std::ostringstream detail;
            detail << "ack_bit=" << p_ack_bit.get_value()
                   << " mbx=" << mbx->name();
            trace_event("scmi-ack-signal", detail.str());
            mbx->signal_doorbell(p_ack_bit.get_value());
            trace_event("scmi-ack-signaled");
        }
        if (valid_length && status == SCMI_SUCCESS &&
            protocol_id(header) == SCMI_PROTOCOL_POWER_DOMAIN &&
            msg_id(header) == 0x5) {
            const uint32_t domain_id = read_le32(request, 0);
            const auto pending = std::find_if(
                m_pending_power_domain_resets.begin(),
                m_pending_power_domain_resets.end(),
                [domain_id](const pending_power_domain_reset& reset) {
                    return reset.domain_id == domain_id;
                });
            if (pending != m_pending_power_domain_resets.end()) {
                trace_event("power-domain-reset-reschedule-after-state-get");
                pending_power_domain_reset reset = *pending;
                m_pending_power_domain_resets.erase(pending);
                reset.due_time = sc_core::sc_time_stamp();
                m_pending_power_domain_resets.push_front(reset);
                m_power_domain_reset_events.notify(sc_core::SC_ZERO_TIME);
            }
        }
    }

    void signal_doorbell(unsigned int bit)
    {
        if (bit >= 32) {
            return;
        }

        signal_doorbell_channel(0, 1u << bit);
    }

    void signal_doorbell_channel(unsigned int channel, uint32_t value)
    {
        if (channel >= channel_count()) {
            return;
        }

        m_frame.set_status_bits(channel, value);
        detect_ram_error(false, channel);
        if (!p_doorbell_commit_on_notify.get_value() ||
            p_protocol.get_value() != "doorbell-bridge" ||
            channel == notify_channel()) {
            update_combined_irq();
        }

        std::ostringstream detail;
        detail << "channel=" << channel
               << " value=0x" << std::hex << value
               << " status=0x" << m_frame.status(channel) << std::dec;
        trace_event("doorbell-signal", detail.str());
    }

    void clear_postbox_doorbell_channel(unsigned int channel, uint32_t mask)
    {
        if (channel >= channel_count()) {
            return;
        }

        const bool had_pending_transfer = (m_frame.status(channel) & mask) != 0;
        const bool ack_empty_transfer = p_pair.get_value() != "ap_si_cl1" ||
                                        p_protocol.get_value() != "doorbell";
        m_frame.clear_status_bits(channel, mask);
        if (had_pending_transfer || ack_empty_transfer) {
            m_frame.set_int_status_bits(channel, 1);
        }
        update_combined_irq();
    }

    void clear_mbx_doorbell_channel(unsigned int channel, uint32_t mask)
    {
        if (channel >= channel_count()) {
            return;
        }

        m_frame.clear_status_bits(channel, mask);
        update_combined_irq();

        std::ostringstream detail;
        detail << "channel=" << channel
               << " mask=0x" << std::hex << mask
               << " status=0x" << m_frame.status(channel);
        if (p_trace.get_value() &&
            p_protocol.get_value() == "doorbell-bridge" &&
            scmi_channel_in_range(channel)) {
            const uint64_t shmem = scmi_shmem(channel);
            detail << " shmem=0x" << shmem
                   << " channel_status=0x"
                   << mem_read32(shmem + SCMI_CHAN_STATUS);
        }
        detail << std::dec;
        trace_event("doorbell-clear", detail.str());

        if (auto pbx = paired_pbx()) {
            pbx->clear_postbox_doorbell_channel(channel, mask);
        }
    }

    void seed_doorbell_ack_memory()
    {
        const auto& words = m_doorbell_ack_seed_words;
        if (words.empty()) {
            return;
        }

        std::vector<uint8_t> data;
        data.reserve(words.size() * sizeof(uint32_t));
        for (const auto word : words) {
            append_u32(data, static_cast<uint32_t>(word));
        }

        const uint64_t address = p_doorbell_ack_seed_address.get_value();
        const bool ok = mem_access(tlm::TLM_WRITE_COMMAND, address, data.data(),
                                   data.size());

        std::ostringstream detail;
        detail << "address=0x" << std::hex << address
               << " bytes=0x" << data.size()
               << " status=" << (ok ? "ok" : "error") << std::dec;
        trace_event("doorbell-ack-seed-memory", detail.str());
    }

    std::vector<unsigned int> load_doorbell_ack_seed_words()
    {
        const auto direct_words = p_doorbell_ack_seed_words.get_value();
        if (!direct_words.empty()) {
            return direct_words;
        }

        const std::string base = std::string(name()) + ".doorbell_ack_seed_words";
        const std::string prefix = base + ".";
        std::vector<std::pair<unsigned int, unsigned int>> indexed_words;
        const auto broker = cci::cci_get_broker();

        auto presets = broker.get_unconsumed_preset_values(
            [&prefix](const std::pair<std::string, cci::cci_value>& value) {
                return value.first.find(prefix) == 0;
            });
        for (const auto& preset : presets) {
            const auto child = preset.first.substr(prefix.size());
            if (child.find('.') != std::string::npos) {
                continue;
            }
            if (child.empty() ||
                !std::all_of(child.begin(), child.end(), [](unsigned char c) {
                    return std::isdigit(c);
                })) {
                continue;
            }

            unsigned int value = 0;
            if (!gs::cci_get<unsigned int>(broker, base + "." + child, value)) {
                continue;
            }

            indexed_words.emplace_back(static_cast<unsigned int>(std::stoul(child)),
                                       value);
        }

        std::sort(indexed_words.begin(), indexed_words.end(),
                  [](const auto& left, const auto& right) {
                      return left.first < right.first;
                  });

        std::vector<unsigned int> words;
        words.reserve(indexed_words.size());
        for (const auto& word : indexed_words) {
            words.push_back(word.second);
        }
        return words;
    }

    uint64_t rpmsg_ns_avail_address() const
    {
        return p_rpmsg_ns_vring_address.get_value() +
               (p_rpmsg_ns_vring_num.get_value() * VRING_DESC_SIZE);
    }

    uint64_t rpmsg_ns_used_address() const
    {
        const uint64_t avail_end = rpmsg_ns_avail_address() +
                                   VRING_AVAIL_HEADER_SIZE +
                                   ((p_rpmsg_ns_vring_num.get_value() + 1) *
                                    sizeof(uint16_t));
        return align_up(avail_end, p_rpmsg_ns_vring_align.get_value());
    }

    std::vector<uint8_t> build_rpmsg_ns_message() const
    {
        std::vector<uint8_t> msg;
        const uint32_t remote_addr = p_rpmsg_ns_remote_addr.get_value();
        const uint32_t dst = RPMSG_NS_ADDR;
        const std::string name = p_rpmsg_ns_name.get_value();

        append_u32(msg, remote_addr);
        append_u32(msg, dst);
        append_u32(msg, 0);
        append_u16(msg, RPMSG_NS_MSG_SIZE);
        append_u16(msg, 0);

        const size_t name_start = msg.size();
        msg.insert(msg.end(), RPMSG_NAME_SIZE, 0);
        std::strncpy(reinterpret_cast<char*>(msg.data() + name_start),
                     name.c_str(), RPMSG_NAME_SIZE - 1);
        append_u32(msg, remote_addr);
        append_u32(msg, RPMSG_NS_CREATE);

        return msg;
    }

    bool inject_rpmsg_ns_once()
    {
        const unsigned int vring_num = p_rpmsg_ns_vring_num.get_value();
        if (!p_rpmsg_ns_enable.get_value() || m_rpmsg_ns_sent ||
            vring_num == 0) {
            return true;
        }

        const uint64_t vring = p_rpmsg_ns_vring_address.get_value();
        const uint64_t avail = rpmsg_ns_avail_address();
        const uint64_t used = rpmsg_ns_used_address();
        const uint16_t avail_idx = mem_read16(avail + sizeof(uint16_t));

        if (avail_idx == m_rpmsg_ns_last_avail_idx) {
            ++m_rpmsg_ns_poll_count;
            if (m_rpmsg_ns_poll_count == 1 ||
                (m_rpmsg_ns_poll_count % 1024) == 0) {
                std::ostringstream detail;
                detail << "poll=" << m_rpmsg_ns_poll_count
                       << " avail_idx=" << avail_idx
                       << " last_avail_idx=" << m_rpmsg_ns_last_avail_idx;
                trace_event("rpmsg-ns-wait-rx-buffer", detail.str());
            }
            return false;
        }

        m_rpmsg_ns_poll_count = 0;

        const uint16_t slot = m_rpmsg_ns_last_avail_idx % vring_num;
        const uint16_t desc_id = mem_read16(avail + VRING_AVAIL_HEADER_SIZE +
                                            (slot * sizeof(uint16_t)));
        if (desc_id >= vring_num) {
            std::ostringstream detail;
            detail << "desc_id=" << desc_id
                   << " vring_num=" << vring_num;
            trace_event("rpmsg-ns-invalid-desc", detail.str());
            return false;
        }

        const uint64_t desc = vring + (desc_id * VRING_DESC_SIZE);
        const uint64_t buffer_addr = mem_read64(desc);
        const uint32_t buffer_len = mem_read32(desc + sizeof(uint64_t));
        const uint16_t flags = mem_read16(desc + sizeof(uint64_t) +
                                          sizeof(uint32_t));
        const auto message = build_rpmsg_ns_message();
        if ((flags & VRING_DESC_F_WRITE) == 0 || buffer_len < message.size()) {
            std::ostringstream detail;
            detail << "desc_id=" << desc_id
                   << " buffer=0x" << std::hex << buffer_addr
                   << " buffer_len=0x" << buffer_len
                   << " flags=0x" << flags
                   << " msg_len=0x" << message.size() << std::dec;
            trace_event("rpmsg-ns-desc-not-ready", detail.str());
            return false;
        }

        const bool ok = mem_access(tlm::TLM_WRITE_COMMAND, buffer_addr,
                                   const_cast<uint8_t*>(message.data()),
                                   message.size());
        if (!ok) {
            std::ostringstream detail;
            detail << "buffer=0x" << std::hex << buffer_addr
                   << " msg_len=0x" << message.size() << std::dec;
            trace_event("rpmsg-ns-message-write-error", detail.str());
            return false;
        }

        const uint16_t used_idx = mem_read16(used + sizeof(uint16_t));
        const uint64_t used_elem = used + VRING_USED_HEADER_SIZE +
                                   ((used_idx % vring_num) * VRING_USED_ELEM_SIZE);
        mem_write32(used_elem, desc_id);
        mem_write32(used_elem + sizeof(uint32_t), message.size());
        mem_write16(used + sizeof(uint16_t), used_idx + 1);
        m_rpmsg_ns_last_avail_idx = avail_idx;
        m_rpmsg_ns_sent = true;

        std::ostringstream detail;
        detail << "name=" << p_rpmsg_ns_name.get_value()
               << " remote_addr=0x" << std::hex << p_rpmsg_ns_remote_addr.get_value()
               << " vring=0x" << vring
               << " desc_id=" << std::dec << desc_id
               << " buffer=0x" << std::hex << buffer_addr
               << " used_idx=" << std::dec << used_idx + 1
               << " msg_len=" << message.size();
        trace_event("rpmsg-ns-injected", detail.str());

        if (auto mbx = paired_mbx()) {
            const uint64_t signal_delay_ns = p_rpmsg_ns_signal_delay_ns.get_value();
            if (signal_delay_ns != 0) {
                std::ostringstream signal_detail;
                signal_detail << "delay_ns=" << signal_delay_ns;
                trace_event("rpmsg-ns-signal-delay", signal_detail.str());
                wait(sc_core::sc_time(signal_delay_ns, sc_core::SC_NS));
            }
            mbx->signal_doorbell_channel(p_rpmsg_ns_signal_channel.get_value(),
                                          p_rpmsg_ns_signal_value.get_value());
            trace_event("rpmsg-ns-signaled");
        }

        return true;
    }

    void schedule_rpmsg_ns_injection()
    {
        if (!p_rpmsg_ns_enable.get_value() || m_rpmsg_ns_sent) {
            return;
        }

        m_rpmsg_ns_pending = true;
        m_rpmsg_ns_event.notify(sc_core::SC_ZERO_TIME);
        trace_event("rpmsg-ns-scheduled");
    }

    void rpmsg_ns_worker()
    {
        for (;;) {
            wait(m_rpmsg_ns_event);
            if (!m_rpmsg_ns_pending) {
                continue;
            }

            while (m_rpmsg_ns_pending && !m_rpmsg_ns_sent) {
                m_rpmsg_ns_pending = false;
                for (unsigned int poll = 0; poll < p_rpmsg_ns_max_polls.get_value();
                     ++poll) {
                    if (inject_rpmsg_ns_once()) {
                        break;
                    }
                    wait(sc_core::sc_time(p_rpmsg_ns_poll_period_ns.get_value(),
                                          sc_core::SC_NS));
                }

                if (!m_rpmsg_ns_sent) {
                    trace_event("rpmsg-ns-poll-timeout");
                }
            }
        }
    }

    void set_mbx_mask(unsigned int channel, uint32_t mask)
    {
        m_frame.set_mask_bits(channel, mask);
        update_combined_irq();
    }

    void clear_mbx_mask(unsigned int channel, uint32_t mask)
    {
        m_frame.clear_mask_bits(channel, mask);
        update_combined_irq();
    }

    unsigned int requester_for_transaction(
        tlm::tlm_generic_payload& trans, unsigned int channel) const
    {
        RequestContextTlmExtension* extension = nullptr;
        trans.get_extension(extension);
        if (extension != nullptr) {
            const RequestContext& context = extension->get_context();
            if (context.requester_valid &&
                context.requester_id < requester_hold.size()) {
                return context.requester_id;
            }
        }

        if (scmi_channel_in_range(channel)) {
            return channel - p_scmi_channel_base_index.get_value();
        }
        return requester_hold.size();
    }

    void schedule_requester_hold(unsigned int channel,
                                 unsigned int requester)
    {
        if (!p_requester_hold_enable.get_value() ||
            p_protocol.get_value() != "doorbell-bridge" ||
            !scmi_channel_in_range(channel)) {
            return;
        }

        if (requester < requester_hold.size() &&
            requester_hold[requester].size() != 0) {
            requester_hold[requester]->write(true);
        }

        m_requester_hold_pending[channel] = true;
        m_requester_hold_requester[channel] = requester;
        m_requester_hold_event.notify(sc_core::SC_ZERO_TIME);
    }

    void requester_hold_worker()
    {
        for (;;) {
            wait(m_requester_hold_event);

            bool pending = true;
            while (pending) {
                pending = false;

                for (unsigned int channel = 0; channel < channel_count();
                     ++channel) {
                    if (!m_requester_hold_pending[channel]) {
                        continue;
                    }

                    const uint64_t shmem = scmi_shmem(channel);
                    const uint32_t status =
                        mem_read32(shmem + SCMI_CHAN_STATUS);
                    if ((status & SCMI_CHAN_FREE) == 0) {
                        pending = true;
                        continue;
                    }

                    m_requester_hold_pending[channel] = false;
                    const unsigned int requester =
                        m_requester_hold_requester[channel];
                    if (requester < requester_hold.size() &&
                        requester_hold[requester].size() != 0) {
                        requester_hold[requester]->write(false);
                    }

                    std::ostringstream detail;
                    detail << "channel=" << channel
                           << " requester=" << requester
                           << " shmem=0x" << std::hex << shmem
                           << " channel_status=0x" << status << std::dec;
                    trace_event("scmi-requester-release", detail.str());
                }
                if (pending) {
                    wait(sc_core::sc_time(10, sc_core::SC_US),
                         m_requester_hold_event);
                }
            }
        }
    }

    void write_postbox_doorbell(unsigned int channel, uint32_t value,
                                unsigned int requester)
    {
        m_frame.set_status_bits(channel, value);
        update_combined_irq();

        std::ostringstream detail;
        detail << "channel=" << channel
               << " requester=" << requester
               << " value=0x" << std::hex << value
               << " status=0x" << m_frame.status(channel) << std::dec;
        trace_event("postbox-doorbell-write", detail.str());

        if (p_trace.get_value() && p_protocol.get_value() == "doorbell-bridge") {
            const uint64_t shmem = scmi_channel_in_range(channel) ?
                                       scmi_shmem(channel) :
                                       p_tx_shmem.get_value();
            std::ostringstream mailbox_detail;
            mailbox_detail << "shmem=0x" << std::hex << shmem
                           << " status=0x" << mem_read32(shmem + SCMI_CHAN_STATUS)
                           << " flags=0x" << mem_read32(shmem + SCMI_FLAGS)
                           << " length=0x" << mem_read32(shmem + SCMI_LENGTH)
                           << " header=0x" << mem_read32(shmem + SCMI_HEADER)
                           << " payload0=0x" << mem_read32(shmem + SCMI_PAYLOAD)
                           << " payload1=0x"
                           << mem_read32(shmem + SCMI_PAYLOAD + sizeof(uint32_t));
            trace_event("doorbell-bridge-mailbox", mailbox_detail.str());
        }

        if (p_protocol.get_value() == "rse-ps-proxy") {
            if (channel == notify_channel() && value == MHU_NOTIFY_VALUE) {
                const auto request = read_doorbell_message();
                std::ostringstream ps_detail;
                ps_detail << "bytes=" << request.size();
                trace_event("rse-ps-request", ps_detail.str());

                const auto reply = build_rse_ps_reply(request);
                clear_postbox_transfer();
                if (auto mbx = paired_mbx()) {
                    mbx->load_mbx_message(reply);
                }
            }
            return;
        }

        if (p_protocol.get_value() != "doorbell") {
            const bool drop = m_runtime_doorbell_fault.armed &&
                              m_runtime_doorbell_fault.channel == channel;
            if (drop) {
                m_runtime_doorbell_fault.armed = false;
                ++m_runtime_doorbell_fault.match_count;

                std::ostringstream fault_detail;
                fault_detail << "channel=" << channel
                             << " match_count="
                             << m_runtime_doorbell_fault.match_count;
                trace_event("runtime-doorbell-dropped", fault_detail.str());
            } else if (auto mbx = paired_mbx()) {
                mbx->signal_doorbell_channel(channel, value);
            }
            schedule_requester_hold(channel, requester);
        } else if (p_doorbell_ack_trigger_value.get_value() != 0 &&
                   channel == p_doorbell_ack_trigger_channel.get_value() &&
                   (value & p_doorbell_ack_trigger_value.get_value()) ==
                       p_doorbell_ack_trigger_value.get_value()) {
            if (auto mbx = paired_mbx()) {
                const unsigned int ack_channel = p_doorbell_ack_channel.get_value();
                const uint32_t ack_value = p_doorbell_ack_value.get_value();

                std::ostringstream ack_detail;
                ack_detail << "trigger_channel=" << channel
                           << " trigger_value=0x" << std::hex
                           << p_doorbell_ack_trigger_value.get_value()
                           << " ack_channel=" << std::dec << ack_channel
                           << " ack_value=0x" << std::hex << ack_value
                           << " mbx=" << mbx->name() << std::dec;
                trace_event("doorbell-auto-ack", ack_detail.str());
                seed_doorbell_ack_memory();
                mbx->signal_doorbell_channel(ack_channel, ack_value);
                complete_synthetic_postbox_transfer(channel, value,
                                                    "doorbell-auto-ack");
                trace_event("rpmsg-ns-defer-until-host-kick");
            }
        } else if (p_protocol.get_value() == "doorbell") {
            schedule_rpmsg_ns_injection();
            if (p_rpmsg_ns_enable.get_value()) {
                complete_synthetic_postbox_transfer(channel, value,
                                                    "rpmsg-ns-scheduled");
            }
        }
    }

    void clear_postbox_interrupt(unsigned int channel, uint32_t mask)
    {
        m_frame.clear_int_status_bits(channel, mask);
        update_combined_irq();
    }

    void complete_synthetic_postbox_transfer(unsigned int channel,
                                             uint32_t mask,
                                             const char* reason)
    {
        if (channel >= channel_count() || mask == 0) {
            return;
        }

        m_synthetic_postbox_completions.push_back(
            { channel, mask, std::string(reason) });

        std::ostringstream detail;
        detail << "channel=" << channel
               << " mask=0x" << std::hex << mask
               << " reason=" << reason
               << std::dec << " delay_ns="
               << p_synthetic_txdone_delay_ns.get_value();
        trace_event("postbox-synthetic-tx-complete-scheduled", detail.str());

        const uint64_t delay_ns = p_synthetic_txdone_delay_ns.get_value();
        m_synthetic_postbox_completion_event.notify(
            delay_ns == 0 ? sc_core::SC_ZERO_TIME
                          : sc_core::sc_time(delay_ns, sc_core::SC_NS));
    }

    void emit_synthetic_postbox_completions()
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        while (!m_synthetic_postbox_completions.empty()) {
            const auto completion = m_synthetic_postbox_completions.front();
            m_synthetic_postbox_completions.pop_front();

            std::ostringstream detail;
            detail << "channel=" << completion.channel
                   << " mask=0x" << std::hex << completion.mask
                   << " reason=" << completion.reason << std::dec;
            trace_event("postbox-synthetic-tx-complete", detail.str());

            clear_postbox_doorbell_channel(completion.channel,
                                           completion.mask);
        }
    }

    std::vector<uint8_t> read_doorbell_message() const
    {
        const uint32_t length = m_frame.status(0);
        std::vector<uint8_t> msg;
        const unsigned int notify = notify_channel();

        msg.reserve(length);
        for (unsigned int channel = 1; channel < notify && msg.size() < length;
             ++channel) {
            uint32_t word = m_frame.status(channel);
            for (unsigned int byte = 0; byte < sizeof(word) && msg.size() < length;
                 ++byte) {
                msg.push_back((word >> (byte * 8)) & 0xffu);
            }
        }

        return msg;
    }

    static std::vector<uint8_t> le32_bytes(uint32_t value)
    {
        std::vector<uint8_t> out;
        append_u32(out, value);
        return out;
    }

    bool parse_rse_ps_embed_request(const std::vector<uint8_t>& request,
                                    rse_ps_request& out,
                                    int32_t& error_status)
    {
        if (request.size() < 4 + sizeof(uint32_t) * 2 +
                                 sizeof(uint16_t) * PSA_MAX_IOVEC) {
            error_status = PSA_ERROR_INVALID_ARGUMENT;
            return false;
        }

        out.handle = read_le32(request, 4);
        out.ctrl = read_le32(request, 8);
        out.type = rse_ctrl_type(out.ctrl);
        out.in_len = rse_ctrl_in_len(out.ctrl);
        out.out_len = rse_ctrl_out_len(out.ctrl);
        if (out.in_len > PSA_MAX_IOVEC || out.out_len > PSA_MAX_IOVEC ||
            out.in_len + out.out_len > PSA_MAX_IOVEC) {
            error_status = PSA_ERROR_INVALID_ARGUMENT;
            return false;
        }

        std::array<uint32_t, PSA_MAX_IOVEC> io_sizes {};
        size_t offset = 12;
        for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
            io_sizes[i] = read_le16(request, offset);
            offset += sizeof(uint16_t);
        }

        for (unsigned int i = 0; i < out.in_len; ++i) {
            if (offset + io_sizes[i] > request.size()) {
                error_status = PSA_ERROR_INVALID_ARGUMENT;
                return false;
            }
            out.inputs[i].assign(request.begin() + offset,
                                 request.begin() + offset + io_sizes[i]);
            offset += io_sizes[i];
        }
        for (unsigned int i = 0; i < out.out_len; ++i) {
            out.out_caps[i] = io_sizes[out.in_len + i];
        }

        return true;
    }

    bool parse_rse_ps_pointer_request(const std::vector<uint8_t>& request,
                                      rse_ps_request& out,
                                      int32_t& error_status)
    {
        const size_t min_size = 4 + sizeof(uint32_t) * 2 +
                                sizeof(uint32_t) * PSA_MAX_IOVEC +
                                sizeof(uint64_t) * PSA_MAX_IOVEC;
        if (request.size() < min_size) {
            error_status = PSA_ERROR_INVALID_ARGUMENT;
            return false;
        }

        out.handle = read_le32(request, 4);
        out.ctrl = read_le32(request, 8);
        out.type = rse_ctrl_type(out.ctrl);
        out.in_len = rse_ctrl_in_len(out.ctrl);
        out.out_len = rse_ctrl_out_len(out.ctrl);
        if (out.in_len > PSA_MAX_IOVEC || out.out_len > PSA_MAX_IOVEC ||
            out.in_len + out.out_len > PSA_MAX_IOVEC) {
            error_status = PSA_ERROR_INVALID_ARGUMENT;
            return false;
        }

        std::array<uint32_t, PSA_MAX_IOVEC> io_sizes {};
        std::array<uint64_t, PSA_MAX_IOVEC> host_ptrs {};
        size_t offset = 12;
        for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
            io_sizes[i] = read_le32(request, offset);
            offset += sizeof(uint32_t);
        }
        for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
            host_ptrs[i] = read_le64(request, offset);
            offset += sizeof(uint64_t);
        }

        for (unsigned int i = 0; i < out.in_len; ++i) {
            out.inputs[i].resize(io_sizes[i]);
            if (!mem_read_bytes(host_ptrs[i], out.inputs[i])) {
                error_status = PSA_ERROR_COMMUNICATION_FAILURE;
                return false;
            }
        }
        for (unsigned int i = 0; i < out.out_len; ++i) {
            const unsigned int source = out.in_len + i;
            out.out_caps[i] = io_sizes[source];
            out.out_ptrs[i] = host_ptrs[source];
        }

        return true;
    }

    bool parse_rse_ps_request(const std::vector<uint8_t>& request,
                              rse_ps_request& out,
                              int32_t& error_status)
    {
        if (request.size() < 4) {
            error_status = PSA_ERROR_INVALID_ARGUMENT;
            return false;
        }

        out.protocol = request[0];
        out.seq = request[1];
        out.client_id = static_cast<uint16_t>(request[2]) |
                        (static_cast<uint16_t>(request[3]) << 8);

        if (out.protocol == RSE_COMMS_PROTOCOL_EMBED) {
            return parse_rse_ps_embed_request(request, out, error_status);
        }
        if (out.protocol == RSE_COMMS_PROTOCOL_POINTER_ACCESS) {
            return parse_rse_ps_pointer_request(request, out, error_status);
        }

        error_status = PSA_ERROR_NOT_SUPPORTED;
        return false;
    }

    int32_t set_ps_output(const rse_ps_request& request,
                          std::array<std::vector<uint8_t>, PSA_MAX_IOVEC>& outputs,
                          std::array<uint32_t, PSA_MAX_IOVEC>& out_sizes,
                          unsigned int index,
                          const std::vector<uint8_t>& value) const
    {
        if (index >= request.out_len || index >= PSA_MAX_IOVEC) {
            return PSA_ERROR_INVALID_ARGUMENT;
        }
        if (value.size() > request.out_caps[index]) {
            return PSA_ERROR_INVALID_ARGUMENT;
        }

        outputs[index] = value;
        out_sizes[index] = static_cast<uint32_t>(value.size());
        return PSA_SUCCESS;
    }

    static void append_at_u32(std::vector<uint8_t>& out, size_t offset, uint32_t value)
    {
        if (offset + sizeof(uint32_t) > out.size()) {
            return;
        }
        out[offset] = value & 0xffu;
        out[offset + 1] = (value >> 8) & 0xffu;
        out[offset + 2] = (value >> 16) & 0xffu;
        out[offset + 3] = (value >> 24) & 0xffu;
    }

    static uint32_t fwu_component_max_size(uint8_t component)
    {
        switch (component) {
        case 0:
            return 0x00020000;
        case 1:
            return 0x00040000;
        case 2:
            return 0x00100000;
        case 3:
            return 0x00240000;
        case 4:
            return 0x00100000;
        default:
            return 0;
        }
    }

    static uint32_t fwu_component_location(uint8_t component)
    {
        switch (component) {
        case 0:
            return 0x00007000;
        case 1:
            return 0x00027000;
        case 2:
            return 0x00067000;
        case 3:
            return 0x00007000;
        case 4:
            return 0x00167000;
        default:
            return 0;
        }
    }

    std::vector<uint8_t> fwu_component_info(uint8_t component) const
    {
        std::vector<uint8_t> info(PSA_FWU_COMPONENT_INFO_SIZE, 0);

        info[0] = PSA_FWU_READY & 0xffu;
        info[8] = 1;
        append_at_u32(info, 16, fwu_component_max_size(component));
        append_at_u32(info, 20, PSA_FWU_FLAG_VOLATILE_STAGING);
        append_at_u32(info, 24, fwu_component_location(component));
        append_at_u32(info, 28, ESRT_FW_TYPE_SYSTEMFIRMWARE);
        append_at_u32(info, 32, 0x01000000);
        return info;
    }

    int32_t handle_rse_fwu_request(
        const rse_ps_request& request,
        std::array<std::vector<uint8_t>, PSA_MAX_IOVEC>& outputs,
        std::array<uint32_t, PSA_MAX_IOVEC>& out_sizes)
    {
        if (request.type != TFM_FWU_QUERY) {
            return PSA_ERROR_NOT_SUPPORTED;
        }
        if (request.in_len < 1 || request.out_len < 1 || request.inputs[0].empty()) {
            return PSA_ERROR_INVALID_ARGUMENT;
        }

        const uint8_t component = request.inputs[0][0];
        if (component >= TFM_FWU_COMPONENT_COUNT) {
            return PSA_ERROR_DOES_NOT_EXIST;
        }

        return set_ps_output(request, outputs, out_sizes, 0,
                             fwu_component_info(component));
    }

    static std::vector<uint8_t> bounded_bytes(const std::vector<uint8_t>& in,
                                              size_t offset,
                                              size_t size,
                                              size_t max_size)
    {
        if (offset >= in.size()) {
            return {};
        }
        const size_t available = in.size() - offset;
        const size_t count = std::min(std::min(size, max_size), available);
        return std::vector<uint8_t>(in.begin() + offset,
                                    in.begin() + offset + count);
    }

    int32_t handle_rse_measured_boot_request(
        const rse_ps_request& request,
        std::array<std::vector<uint8_t>, PSA_MAX_IOVEC>& outputs,
        std::array<uint32_t, PSA_MAX_IOVEC>& out_sizes)
    {
        switch (request.type) {
        case TFM_MEASURED_BOOT_EXTEND: {
            if (request.in_len < 4 || request.inputs[0].size() < 41) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }

            const uint8_t index = request.inputs[0][0];
            if (index >= m_measurements.size()) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }

            measurement_entry& entry = m_measurements[index];
            entry.valid = true;
            entry.locked = request.inputs[0][1] != 0;
            entry.algorithm = read_le32(request.inputs[0], 4);
            const uint8_t sw_type_size = request.inputs[0][40];
            entry.sw_type = bounded_bytes(request.inputs[0], 8, sw_type_size,
                                          TFM_SW_TYPE_MAX_SIZE);
            entry.signer_id = bounded_bytes(request.inputs[1], 0,
                                            request.inputs[1].size(),
                                            TFM_SIGNER_ID_MAX_SIZE);
            entry.version = bounded_bytes(request.inputs[2], 0,
                                          request.inputs[2].size(),
                                          TFM_VERSION_MAX_SIZE);
            entry.measurement = bounded_bytes(request.inputs[3], 0,
                                              request.inputs[3].size(),
                                              TFM_MEASUREMENT_VALUE_MAX_SIZE);
            return PSA_SUCCESS;
        }

        case TFM_MEASURED_BOOT_READ: {
            if (request.in_len < 1 || request.out_len < 1 ||
                request.inputs[0].empty()) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }

            const uint8_t index = request.inputs[0][0];
            if (index >= m_measurements.size() || !m_measurements[index].valid) {
                return PSA_ERROR_DOES_NOT_EXIST;
            }

            const measurement_entry& entry = m_measurements[index];
            std::vector<uint8_t> metadata(56, 0);
            metadata[0] = entry.locked ? 1 : 0;
            metadata[4] = entry.algorithm & 0xffu;
            metadata[5] = (entry.algorithm >> 8) & 0xffu;
            metadata[6] = (entry.algorithm >> 16) & 0xffu;
            metadata[7] = (entry.algorithm >> 24) & 0xffu;
            std::copy(entry.sw_type.begin(), entry.sw_type.end(),
                      metadata.begin() + 8);
            metadata[40] = static_cast<uint8_t>(entry.sw_type.size());
            std::copy(entry.version.begin(), entry.version.end(),
                      metadata.begin() + 41);
            metadata[55] = static_cast<uint8_t>(entry.version.size());

            int32_t status = set_ps_output(request, outputs, out_sizes, 0, metadata);
            if (status != static_cast<int32_t>(PSA_SUCCESS) || request.out_len < 2) {
                return status;
            }
            status = set_ps_output(request, outputs, out_sizes, 1,
                                   entry.measurement);
            if (status != static_cast<int32_t>(PSA_SUCCESS) || request.out_len < 3) {
                return status;
            }
            return set_ps_output(request, outputs, out_sizes, 2, entry.signer_id);
        }

        default:
            return PSA_ERROR_NOT_SUPPORTED;
        }
    }

    int32_t handle_rse_ps_request(
        const rse_ps_request& request,
        std::array<std::vector<uint8_t>, PSA_MAX_IOVEC>& outputs,
        std::array<uint32_t, PSA_MAX_IOVEC>& out_sizes)
    {
        if (request.handle == TFM_MEASURED_BOOT_HANDLE) {
            return handle_rse_measured_boot_request(request, outputs, out_sizes);
        }
        if (request.handle == TFM_FIRMWARE_UPDATE_SERVICE_HANDLE) {
            return handle_rse_fwu_request(request, outputs, out_sizes);
        }

        if (request.handle != TFM_PROTECTED_STORAGE_SERVICE_HANDLE) {
            return PSA_ERROR_NOT_SUPPORTED;
        }

        switch (request.type) {
        case TFM_PS_SET:
            if (request.in_len < 3 || request.inputs[0].size() < sizeof(uint64_t) ||
                request.inputs[2].size() < sizeof(uint32_t)) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }
            m_ps_store[read_le64(request.inputs[0], 0)] = {
                request.inputs[1],
                read_le32(request.inputs[2], 0)
            };
            return PSA_SUCCESS;

        case TFM_PS_GET: {
            if (request.in_len < 2 || request.out_len < 1 ||
                request.inputs[0].size() < sizeof(uint64_t) ||
                request.inputs[1].size() < sizeof(uint32_t)) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }
            const uint64_t uid = read_le64(request.inputs[0], 0);
            const uint32_t offset = read_le32(request.inputs[1], 0);
            const auto it = m_ps_store.find(uid);
            if (it == m_ps_store.end()) {
                return PSA_ERROR_DOES_NOT_EXIST;
            }
            if (offset > it->second.data.size()) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }

            const size_t available = it->second.data.size() - offset;
            const size_t copy_len =
                std::min<size_t>(available, request.out_caps[0]);
            std::vector<uint8_t> out(it->second.data.begin() + offset,
                                     it->second.data.begin() + offset + copy_len);
            return set_ps_output(request, outputs, out_sizes, 0, out);
        }

        case TFM_PS_GET_INFO: {
            if (request.in_len < 1 || request.out_len < 1 ||
                request.inputs[0].size() < sizeof(uint64_t)) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }
            const uint64_t uid = read_le64(request.inputs[0], 0);
            const auto it = m_ps_store.find(uid);
            if (it == m_ps_store.end()) {
                return PSA_ERROR_DOES_NOT_EXIST;
            }

            std::vector<uint8_t> info;
            const auto size = static_cast<uint32_t>(it->second.data.size());
            append_u32(info, size);
            append_u32(info, size);
            append_u32(info, it->second.flags);
            return set_ps_output(request, outputs, out_sizes, 0, info);
        }

        case TFM_PS_REMOVE:
            if (request.in_len < 1 || request.inputs[0].size() < sizeof(uint64_t)) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }
            if (m_ps_store.erase(read_le64(request.inputs[0], 0)) == 0) {
                return PSA_ERROR_DOES_NOT_EXIST;
            }
            return PSA_SUCCESS;

        case TFM_PS_GET_SUPPORT:
            if (request.out_len < 1) {
                return PSA_ERROR_INVALID_ARGUMENT;
            }
            return set_ps_output(request, outputs, out_sizes, 0, le32_bytes(0));

        default:
            return PSA_ERROR_NOT_SUPPORTED;
        }
    }

    std::vector<uint8_t> build_rse_ps_reply(const std::vector<uint8_t>& request)
    {
        rse_ps_request parsed;
        int32_t status = PSA_SUCCESS;
        std::array<std::vector<uint8_t>, PSA_MAX_IOVEC> outputs;
        std::array<uint32_t, PSA_MAX_IOVEC> out_sizes {};

        if (parse_rse_ps_request(request, parsed, status)) {
            status = handle_rse_ps_request(parsed, outputs, out_sizes);
        } else if (request.size() >= 4) {
            parsed.protocol = request[0];
            parsed.seq = request[1];
            parsed.client_id = static_cast<uint16_t>(request[2]) |
                               (static_cast<uint16_t>(request[3]) << 8);
        }

        if (status == static_cast<int32_t>(PSA_SUCCESS) &&
            parsed.protocol == RSE_COMMS_PROTOCOL_POINTER_ACCESS) {
            for (unsigned int i = 0; i < parsed.out_len; ++i) {
                if (!mem_write_bytes(parsed.out_ptrs[i], outputs[i])) {
                    status = PSA_ERROR_COMMUNICATION_FAILURE;
                    out_sizes.fill(0);
                    break;
                }
            }
        }

        std::ostringstream detail;
        detail << "protocol=" << static_cast<unsigned int>(parsed.protocol)
               << " seq=" << static_cast<unsigned int>(parsed.seq)
               << " handle=0x" << std::hex << parsed.handle
               << " type=0x" << parsed.type
               << " status=0x" << static_cast<uint32_t>(status)
               << std::dec << " in_len=" << parsed.in_len
               << " out_len=" << parsed.out_len;
        trace_event("rse-ps-response", detail.str());

        std::vector<uint8_t> reply;
        reply.push_back(parsed.protocol);
        reply.push_back(parsed.seq);
        append_u16(reply, parsed.client_id);
        append_u32(reply, static_cast<uint32_t>(status));
        if (parsed.protocol == RSE_COMMS_PROTOCOL_POINTER_ACCESS) {
            for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
                append_u32(reply, out_sizes[i]);
            }
        } else {
            for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
                append_u16(reply, static_cast<uint16_t>(out_sizes[i]));
            }
            if (status == static_cast<int32_t>(PSA_SUCCESS)) {
                for (unsigned int i = 0; i < parsed.out_len; ++i) {
                    reply.insert(reply.end(), outputs[i].begin(), outputs[i].end());
                }
            }
        }

        return reply;
    }

    std::vector<uint8_t> build_rse_stub_reply(const std::vector<uint8_t>& request) const
    {
        std::vector<uint8_t> reply;
        const uint8_t protocol = request.size() >= 1 ? request[0] : RSE_COMMS_PROTOCOL_EMBED;
        const uint8_t seq = request.size() >= 2 ? request[1] : 0;
        const uint8_t client_lo = request.size() >= 3 ? request[2] : 0;
        const uint8_t client_hi = request.size() >= 4 ? request[3] : 0;

        reply.push_back(protocol);
        reply.push_back(seq);
        reply.push_back(client_lo);
        reply.push_back(client_hi);

        append_u32(reply, static_cast<uint32_t>(p_direct_boot_status.get_value()));
        if (protocol == RSE_COMMS_PROTOCOL_POINTER_ACCESS) {
            for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
                append_u32(reply, 0);
            }
        } else {
            for (unsigned int i = 0; i < PSA_MAX_IOVEC; ++i) {
                append_u16(reply, 0);
            }
        }

        return reply;
    }

    void clear_postbox_transfer()
    {
        m_frame.clear_all_status();
        const unsigned int notify = notify_channel();
        m_frame.set_int_status_bits(notify, 1);
        update_combined_irq();
    }

    void load_mbx_message(const std::vector<uint8_t>& msg)
    {
        m_frame.clear_all_status();

        m_frame.set_status(0, msg.size());
        unsigned int channel = 1;
        const unsigned int notify = notify_channel();
        for (size_t offset = 0; offset < msg.size() && channel < notify;
             offset += sizeof(uint32_t), ++channel) {
            uint32_t word = 0;
            const size_t chunk = std::min<size_t>(sizeof(word), msg.size() - offset);
            for (size_t byte = 0; byte < chunk; ++byte) {
                word |= static_cast<uint32_t>(msg[offset + byte]) << (byte * 8);
            }
            m_frame.set_status(channel, word);
        }
        m_frame.set_status(notify, MHU_NOTIFY_VALUE);
        update_combined_irq();
    }

    void respond_rse_doorbell()
    {
        const auto request = read_doorbell_message();
        const auto reply = build_rse_stub_reply(request);

        clear_postbox_transfer();
        if (auto mbx = paired_mbx()) {
            mbx->load_mbx_message(reply);
        }
    }

    void write32(uint64_t offset, uint32_t value,
                 tlm::tlm_generic_payload* trans = nullptr)
    {
        unsigned int channel = 0;
        uint64_t reg_offset = 0;
        if (decode_dbch_offset(offset, channel, reg_offset)) {
            if (!is_mbx()) {
                if (reg_offset == DBCW_SET) {
                    if (p_protocol.get_value() == "scmi" &&
                        scmi_channel_in_range(channel)) {
                        respond_scmi(channel);
                    } else {
                        const unsigned int requester = trans != nullptr ?
                            requester_for_transaction(*trans, channel) :
                            requester_hold.size();
                        write_postbox_doorbell(channel, value, requester);
                        if (p_direct_boot_compat.get_value() &&
                            p_protocol.get_value() == "doorbell" &&
                            channel == notify_channel() &&
                            value == MHU_NOTIFY_VALUE) {
                            respond_rse_doorbell();
                        }
                    }
                    return;
                }

                if (reg_offset == DBCW_INT_CLR) {
                    clear_postbox_interrupt(channel, value);
                    return;
                }

                if (reg_offset == DBCW_INT_EN) {
                    m_frame.set_int_enable(channel, value);
                    update_combined_irq();
                    return;
                }

                if (reg_offset == DBCW_CTRL) {
                    m_frame.set_ctrl(channel, value);
                    update_combined_irq();
                    return;
                }
            } else {
                if (reg_offset == DBCW_CLR) {
                    clear_mbx_doorbell_channel(channel, value);
                    return;
                }

                if (reg_offset == DBCW_INT_CLR) {
                    set_mbx_mask(channel, value);
                    if (channel == notify_channel()) {
                        std::ostringstream detail;
                        detail << "channel=" << channel
                               << " mask_set=0x" << std::hex << value;
                        trace_event("mailbox-mask-set", detail.str());
                    }
                    return;
                }

                if (reg_offset == DBCW_INT_EN) {
                    clear_mbx_mask(channel, value);
                    if (channel == notify_channel()) {
                        std::ostringstream detail;
                        detail << "channel=" << channel
                               << " mask_clear=0x" << std::hex << value;
                        trace_event("mailbox-mask-clear", detail.str());
                    }
                    return;
                }

                if (reg_offset == DBCW_CTRL) {
                    m_frame.set_ctrl(channel, value);
                    update_combined_irq();
                    if (channel == notify_channel()) {
                        std::ostringstream detail;
                        detail << "channel=" << channel
                               << " ctrl=0x" << std::hex << value;
                        trace_event("mailbox-control", detail.str());
                    }
                    return;
                }
            }
        }

        if (offset == CTRL_OP) {
            value &= 3;
        } else if (offset == CTRL_BLK_ID || offset == CTRL_FEAT_SPT1 ||
                   offset == CTRL_DBCH_CFG0 || offset >= 0xfc8) {
            // Architectural identification and configuration registers are read-only.
            return;
        }
        store<uint32_t>(offset, value);
        if (offset == CTRL_OP) {
            update_combined_irq();

            std::ostringstream detail;
            detail << "value=0x" << std::hex << value
                   << " pending=" << std::boolalpha
                   << m_frame.any_combined_irq();
            trace_event("control-write", detail.str());
        }
    }

    unsigned fast_groups() const
    {
        return (p_fast_channel_count.get_value() + p_fast_channels_per_group.get_value() - 1) /
               p_fast_channels_per_group.get_value();
    }

    uint32_t fast_group_mask() const
    {
        return fast_groups() == 32 ? UINT32_MAX : (1u << fast_groups()) - 1;
    }

    uint32_t fast_group_status() const
    {
        uint32_t status = 0;
        if (is_mbx() && (m_fast_control & 4u)) {
            for (unsigned group = 0; group < fast_groups(); ++group) {
                if (m_fast_pending[group]) {
                    status |= 1u << group;
                }
            }
        }
        return status & m_fast_group_enable;
    }

    void reset_fast_ras()
    {
        m_nonsecure = true;
        m_fifo = {};
        m_fifo.flags = is_mbx() ? 0 : 2;
        m_fifo.enable = is_mbx() ? 0x80000001u : 0x80000000u;
        m_fast_payload.fill(0);
        m_fast_pending.fill(0);
        m_fast_control = p_cfg2_ns.get_value() ? 0 : 4;
        m_fast_group_enable = fast_group_mask();
        m_ras.fill(ras_record{});
        m_errins_result.fill(0);
        for (auto& ram : m_ram_faults) ram.fill(ram_fault{});
        m_ecc_diagnostic_fault.fill(0);
        m_fctrl = 0;
        m_scrub_cursor = 0;
        m_operational = true;
        m_power_requested = m_power_denied = false;
        update_power_outputs();
        update_ras_irq();
    }

    bool ras_present(unsigned record) const
    {
        return p_ras_enable.get_value() &&
               (record < 2 || (is_mbx() && record < 4) ||
                (is_mbx() && p_fast_channel_count.get_value() && record < 6));
    }

    uint64_t ras_features(unsigned record) const
    {
        if (!ras_present(record)) {
            return 0;
        }
        const bool corrected = record >= 2 && !(record & 1);
        return 0x80000081ULL | (corrected ? ((2ULL << 53) | (1ULL << 30) | 0x2000)
                                         : ((1ULL << (record == 0 ? 51 : 50)) | 0x220));
    }

    void emit_ras_irq()
    {
        std::lock_guard<std::mutex> lock(m_ras_irq_lock);
        if (fault_irq.size()) {
            fault_irq->write(m_ras_fault_level);
        }
        if (error_irq.size()) {
            error_irq->write(m_ras_error_level);
        }
        for (unsigned group = 0; group < m_group_irq_level.size(); ++group) {
            if (fch_irq[group].size()) fch_irq[group]->write(m_group_irq_level[group]);
        }
        if (power_qacceptn.size()) power_qacceptn->write(m_power_levels[0]);
        if (power_qdeny.size()) power_qdeny->write(m_power_levels[1]);
    }

    void update_power_outputs()
    {
        std::lock_guard<std::mutex> lock(m_ras_irq_lock);
        m_power_levels = {{m_operational, m_power_denied}};
        m_ras_irq_event.notify(sc_core::SC_ZERO_TIME);
    }

    void update_ras_irq()
    {
        bool fault = false, error = false;
        for (const auto& record : m_ras) {
            if (!(record.status & RAS_VALID)) {
                continue;
            }
            const bool uncorrected = record.status & RAS_UE;
            fault |= (record.control & 8) && (uncorrected ||
                      (record.control & 0x1000) || (record.misc0 & (1ULL << 39)));
            error |= uncorrected && (record.control & 4);
        }
        std::lock_guard<std::mutex> lock(m_ras_irq_lock);
        // A guest ISR must observe deassertion before its W1C store returns.
        if (!fault && m_ras_fault_level && fault_irq.size()) {
            fault_irq->write(false);
        }
        if (!error && m_ras_error_level && error_irq.size()) {
            error_irq->write(false);
        }
        m_ras_fault_level = fault;
        m_ras_error_level = error;
        m_ras_irq_event.notify(sc_core::SC_ZERO_TIME);
    }

    void record_error(unsigned index, bool uncorrected, uint64_t address,
                      uint64_t misc0, uint64_t misc1, unsigned syndrome = 6)
    {
        if (!ras_present(index)) {
            return;
        }
        auto& record = m_ras[index];
        const bool valid = record.status & RAS_VALID;
        if (!valid) {
            record.status = RAS_VALID | (1ULL << 31) | (1ULL << 26) | syndrome |
                (uncorrected ? RAS_UE | (uint64_t(index == 0 ? 2 : 3) << 20)
                             : 2ULL << 24);
            record.address = address;
            record.misc0 = (record.misc0 & 0xff00000000ULL) | misc0;
            record.misc1 = misc1;
        } else if (uncorrected) {
            record.status |= RAS_OF;
        }
        if (index >= 2) {
            const unsigned count = (record.misc0 >> 32) & 0x7f;
            record.misc0 = (record.misc0 & ~0x7f00000000ULL) |
                           (uint64_t((count + 1) & 0x7f) << 32);
            if (count == 0x7f) {
                record.misc0 |= 1ULL << 39;
                record.status |= RAS_OF;
            }
        }
        update_ras_irq();
    }

    void record_bad_access(const tlm::tlm_generic_payload& trans)
    {
        if (!(m_ras[0].control & (1ULL << 32))) {
            unsigned size = 0;
            for (unsigned length = trans.get_data_length(); length > 1; length >>= 1) {
                ++size;
            }
            record_error(0, true, trans.get_address(), 0,
                         (trans.is_read() ? 1u << 11 : 0) | (size << 8), 0xe);
        }
    }

    void reject_register_access(tlm::tlm_generic_payload& trans)
    {
        record_bad_access(trans);
        const bool abort = !p_ras_enable.get_value() || (m_ras[0].control & 16);
        if (abort && !(m_ras[0].control & (1ULL << 32)) &&
            (m_ras[0].status & RAS_VALID)) {
            m_ras[0].status |= 1ULL << 28; // ER: an in-band response was issued.
        }
        if (trans.is_read()) std::memset(trans.get_data_ptr(), 0, trans.get_data_length());
        trans.set_response_status(abort ? tlm::TLM_ADDRESS_ERROR_RESPONSE : tlm::TLM_OK_RESPONSE);
    }

    static bool full_byte_enables(const tlm::tlm_generic_payload& trans)
    {
        const auto* enables = trans.get_byte_enable_ptr();
        if (!enables) return true;
        const unsigned length = trans.get_byte_enable_length();
        if (!length) return false;
        for (unsigned i = 0; i < trans.get_data_length(); ++i)
            if (enables[i % length] != 0xff) return false;
        return true;
    }

    uint64_t read_ras(uint64_t offset) const
    {
        const unsigned index = offset / 64;
        if (index < m_ras.size() && ras_present(index)) {
            const auto& record = m_ras[index];
            switch (offset % 64) {
            case 0: return ras_features(index);
            case 8: return record.control;
            case 16: return record.status;
            case 24: return record.address;
            case 32: return record.misc0;
            case 40: return record.misc1;
            default: return 0;
            }
        }
        if (!p_ras_enable.get_value()) {
            return 0;
        }
        switch (offset) {
        case 0xe00: {
            uint64_t status = 0;
            for (unsigned i = 0; i < m_ras.size(); ++i) {
                if (m_ras[i].status & RAS_VALID) status |= 1ULL << i;
            }
            return status;
        }
        case 0xe10: return 0x0f70043b;
        case 0xfb8: return 0x47710a00ULL << 32;
        case 0xfc8: return is_mbx() ? 10 : 4;
        default: return 0;
        }
    }

    void write_ras(uint64_t offset, uint64_t value, uint64_t mask)
    {
        const unsigned index = offset / 64;
        if (index >= m_ras.size() || !ras_present(index)) {
            return;
        }
        auto& record = m_ras[index];
        const auto merge = [value, mask](uint64_t old) { return (old & ~mask) | (value & mask); };
        switch (offset % 64) {
        case 8:
            record.control = merge(record.control) &
                (index == 0 ? 0x10000001cULL : (index & 1 ? 0x1c : 0x1008));
            break;
        case 16:
            record.status &= ~(value & mask & 0xff000000ULL);
            break;
        case 24: record.address = merge(record.address); break;
        case 32: record.misc0 = merge(record.misc0) & 0xff00017fffULL; break;
        case 40: record.misc1 = merge(record.misc1) & UINT32_MAX; break;
        default: break;
        }
        update_ras_irq();
    }

    uint64_t errins_capabilities(bool fast) const
    {
        const unsigned count = fast ? p_fast_channel_count.get_value() : channel_count();
        if (!is_mbx() || !p_ras_enable.get_value() || count == 0) return 0;
        // Functional injection locations identify payload bits, not a physical ECC RAM layout.
        return (1ULL << 60) | (uint64_t(count - 1) << 32) |
               (fast ? p_fast_channel_word_bits.get_value() - 1 : 31);
    }

    void report_ram_fault(bool fast, unsigned kind)
    {
        if (!fmu_fault_socket.size()) return;
        // Receiver protection IDs: DB SEC data/address/DED 17/18/19;
        // fast-channel equivalents 20/21/22 (MHU-320AE TRM, table 0281).
        uint32_t event = (1u << 28) | ((unsigned(fast ? 20 : 17) + kind - 1) << 8);
        tlm::tlm_generic_payload trans;
        trans.set_command(tlm::TLM_WRITE_COMMAND);
        trans.set_address(0);
        trans.set_data_ptr(reinterpret_cast<unsigned char*>(&event));
        trans.set_data_length(4);
        trans.set_streaming_width(4);
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        fmu_fault_socket->b_transport(trans, delay);
        if (trans.is_response_error()) SC_REPORT_ERROR(name(), "FMU rejected RAM detector event");
    }

    bool detect_ram_error(bool fast, unsigned channel)
    {
        auto fault = m_ram_faults[fast][channel];
        if (!fault.kind) return false;
        m_ram_faults[fast][channel] = ram_fault{};
        const bool uncorrected = fault.kind == 3;
        const bool lost = fault.kind != 1;
        const uint64_t impact = (1u << 13) | (fast ? 1u << 10 : 0) |
            (lost ? 1u << 16 : 0) | channel;
        record_error((fast ? 4 : 2) + uncorrected, uncorrected, channel,
                     impact, uncorrected ? 0 : fault.bit);
        if (lost) {
            if (fast) {
                m_fast_payload[channel] = 0;
                m_fast_pending[channel / p_fast_channels_per_group.get_value()] &=
                    ~(1u << (channel % p_fast_channels_per_group.get_value()));
            } else {
                m_frame.set_status(channel, 0);
                m_frame.clear_mask_bits(channel, UINT32_MAX);
                m_frame.set_ctrl(channel, 1);
                if (auto peer = paired_pbx()) {
                    peer->m_frame.set_status(channel, 0);
                    peer->update_combined_irq();
                }
            }
        }
        if (uncorrected) {
            if (auto peer = paired_pbx()) peer->record_error(1, true, channel, impact, 0);
        }
        report_ram_fault(fast, fault.kind);
        update_combined_irq();
        return uncorrected;
    }

    void scrub_step()
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        if (!(m_fctrl & (1u << 29)) || m_reset_asserted) return;
        const unsigned doorbells = is_mbx() ? channel_count() : 0;
        const unsigned total = doorbells + (is_mbx() ? p_fast_channel_count.get_value() : 0);
        if (m_scrub_cursor < total) {
            const bool fast = m_scrub_cursor >= doorbells;
            detect_ram_error(fast, fast ? m_scrub_cursor - doorbells : m_scrub_cursor);
            ++m_scrub_cursor;
        }
        if (m_scrub_cursor == total) m_fctrl &= ~(1u << 29);
        else m_scrub_event.notify(sc_core::SC_ZERO_TIME);
    }

    void corrupted_read(tlm::tlm_generic_payload& trans, bool fast)
    {
        record_error(0, true, trans.get_address(), 0, 0, 6 | ((fast ? 2u : 1u) << 8));
        if (m_ras[0].control & 16) {
            m_ras[0].status |= 1ULL << 28;
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        }
    }

    void insert_ram_error(bool fast, uint64_t value)
    {
        if (!(value & (1ULL << 63))) return;
        const uint64_t caps = errins_capabilities(fast);
        if (!caps) return;
        const unsigned address = (value >> 32) & 0xffff;
        const unsigned bit1 = value & 0x1ff;
        const unsigned bit2 = (value >> 16) & 0x1ff;
        const bool first = value & (1u << 15), second = value & (1u << 31);
        const bool bad = address > ((caps >> 32) & 0xffff) ||
                         (first && bit1 > (caps & 0x1ff)) ||
                         (second && bit2 > (caps & 0x1ff));
        m_errins_result[fast] = bad ? 1ULL << 61 : 0;
        if (bad) return;
        if (m_ram_faults[fast][address].kind) {
            m_errins_result[fast] = 2ULL << 61;
            detect_ram_error(fast, address);
            return;
        }
        const bool encoder_test = value & (1ULL << 60);
        if (m_ecc_diagnostic_fault[fast] & (encoder_test ? 1u : 2u)) {
            m_errins_result[fast] = 3ULL << 61;
            return;
        }
        if ((!first && !second) || (first && second && bit1 == bit2)) return;
        const bool uncorrected = first && second;
        const unsigned record = (fast ? 4 : 2) + uncorrected;
        record_error(record, uncorrected, address,
                     (1u << 13) | (fast ? 1u << 10 : 0) | address,
                     uncorrected ? 0 : (first ? bit1 : bit2));
        // TRM RAM error simulation is non-destructive and must not lose a transfer.
        if (uncorrected) {
            if (auto peer = paired_pbx()) {
                peer->record_error(1, true, address,
                    (1u << 13) | (fast ? 1u << 10 : 0) | address, 0);
            }
        }
    }

    bool fifo_irq() const
    {
        return (m_fifo.control & 1) && (m_fifo.status & m_fifo.enable);
    }

    // Cfg2 supports 32-bit FIFO accesses. PAY peeks unless RA_EN is set.
    uint32_t fifo_access(uint64_t offset, bool write, uint32_t value)
    {
        if (offset == 0x30) return 0x40401;
        if (offset == 0x410) return fifo_irq();
        const bool rx = is_mbx();
        auto* peer = rx ? paired_pbx() : paired_mbx();
        const bool full = rx ? m_fifo.full : peer && peer->m_fifo.full;
        switch (offset) {
        case 0x2000:
        case 0x2004:
            if (rx && !write) {
                value = full ? m_fifo.payload : 0;
                if (!(m_fifo.control & 4)) return value;
            } else if (!rx && write && peer && !full) {
                auto& target = peer->m_fifo;
                target.payload = value;
                target.full = true;
                target.ack = m_fifo.flags & 1;
                target.flags = 0x4444 | ((m_fifo.flags & 2) >> 1) |
                               ((m_fifo.flags & 4) << 11);
                target.status |= 1;
                peer->update_combined_irq();
                return 0;
            } else {
                return 0;
            }
            break;
        case 0x2008:
            if (!rx && write) m_fifo.flags = value & 7;
            return m_fifo.flags | (rx && full ? 4u << 21 : 0);
        case 0x2010: return m_fifo.status;
        case 0x2014:
            if (write) m_fifo.status &= ~value;
            return 0;
        case 0x2018:
            if (write) m_fifo.enable = value & 0x80000007u;
            return m_fifo.enable;
        case 0x2020:
            if (write) m_fifo.control = value & 0xf;
            return m_fifo.control;
        case 0x2024: return rx == full ? 4 : 0;
        case 0x2028:
            if (!rx) return m_fifo.acknowledgements;
            if (!write || (m_fifo.control & 4) || (value & 7) != 3) return 0;
            value = 0;
            break;
        default: return 0;
        }
        if (full) {
            m_fifo.full = false;
            m_fifo.status &= ~1u;
            if (peer && m_fifo.ack) {
                peer->m_fifo.status |= 1;
                ++peer->m_fifo.acknowledgements;
                peer->update_combined_irq();
            }
        }
        return value;
    }

    bool fast_ras_access(tlm::tlm_generic_payload& trans, uint64_t offset)
    {
        const unsigned len = trans.get_data_length();
        uint64_t value = 0;
        if (trans.is_write()) std::memcpy(&value, trans.get_data_ptr(), len);
        const unsigned count = p_fast_channel_count.get_value();
        if (offset >= FCW0 && offset < FCW_END) {
            const unsigned bytes = p_fast_channel_word_bits.get_value() / 8;
            const unsigned channel = (offset - FCW0) / bytes;
            if (!count || channel >= count) {
                value = 0;
            } else if ((len != 4 && len != 8) || len > bytes ||
                       (offset % bytes) + len > bytes) {
                reject_register_access(trans);
                return true;
            } else if (trans.is_read()) {
                const bool corrupted = is_mbx() && detect_ram_error(true, channel);
                value = m_fast_payload[channel] >> ((offset % bytes) * 8);
                if (is_mbx()) {
                    m_fast_pending[channel / p_fast_channels_per_group.get_value()] &=
                        ~(1u << (channel % p_fast_channels_per_group.get_value()));
                    update_combined_irq();
                }
                if (corrupted) {
                    trans.set_response_status(tlm::TLM_OK_RESPONSE);
                    corrupted_read(trans, true);
                    std::memcpy(trans.get_data_ptr(), &value, len);
                    return true;
                }
            } else {
                const unsigned shift = (offset % bytes) * 8;
                const uint64_t mask = (len == 8 ? UINT64_MAX : uint64_t(UINT32_MAX)) << shift;
                m_fast_payload[channel] = (m_fast_payload[channel] & ~mask) | (value << shift);
                if (!is_mbx()) {
                    if (auto peer = paired_mbx()) {
                        if (channel < peer->p_fast_channel_count.get_value() &&
                            p_fast_channel_word_bits.get_value() == peer->p_fast_channel_word_bits.get_value()) {
                            peer->m_fast_payload[channel] = m_fast_payload[channel];
                            if (!peer->p_cfg2_ns.get_value()) {
                                peer->m_fast_pending[channel / peer->p_fast_channels_per_group.get_value()] |=
                                    1u << (channel % peer->p_fast_channels_per_group.get_value());
                            }
                            peer->detect_ram_error(true, channel);
                            peer->update_combined_irq();
                        }
                    }
                }
            }
        } else if (offset == 0xf000) {
            if (len != 4) {
                reject_register_access(trans);
                return true;
            }
            if (trans.is_read()) value = m_fctrl;
            else {
                const bool starting = (value & (1u << 29)) && !(m_fctrl & (1u << 29));
                // Clock and bus controls are retained, without claiming a physical clock model.
                m_fctrl = uint32_t(value) & 0xe800000f;
                if (starting) {
                    m_scrub_cursor = 0;
                    m_scrub_event.notify(sc_core::SC_ZERO_TIME);
                }
            }
        } else if (offset >= RAS_BASE && offset < RAS_BASE + 0x10000) {
            if (len != 4 && len != 8) {
                reject_register_access(trans);
                return true;
            }
            const uint64_t reg = (offset - RAS_BASE) & ~7ULL;
            const unsigned shift = (offset & 7) * 8;
            if (trans.is_read()) value = read_ras(reg) >> shift;
            else write_ras(reg, value << shift, (len == 8 ? UINT64_MAX : UINT32_MAX) << shift);
        } else if (offset >= DB_ERRINS && offset < FST_ERRINS + 8) {
            const bool fast = offset >= FST_ERRINS;
            const unsigned shift = (offset & 7) * 8;
            if (trans.is_read()) value = (errins_capabilities(fast) | m_errins_result[fast]) >> shift;
            else {
                // Preserve low-word programming before the high-word VALID write.
                const uint64_t base = offset & ~7ULL;
                const uint64_t mask = (len == 8 ? UINT64_MAX : (1ULL << (len * 8)) - 1) << shift;
                const uint64_t command = (load<uint64_t>(base) & ~mask) | (value << shift);
                store<uint64_t>(base, command & ~(1ULL << 63));
                insert_ram_error(fast, command);
            }
        } else if (offset == CTRL_FCH_CFG0 || offset == CTRL_FEAT_SPT0 ||
                   offset == FCH_CTRL || offset == FCG_INT_EN || offset == FCG_INT_ST ||
                   (offset >= FCH_GRP_INT_ST && offset < FCH_GRP_INT_ST + 128)) {
            if (len != 4) {
                reject_register_access(trans);
                return true;
            }
            if (trans.is_read()) {
                if (offset == CTRL_FEAT_SPT0) {
                    // Cfg2 reports TZE and FE on PBX and the security blocks only.
                    value = 1u | (p_cfg2_ns.get_value() && (!is_mbx() ||
                        trans.get_address() < SECURITY_BLOCK_SIZE) ? 0x1010 : 0) |
                        (count ? 0x100 : 0) | (p_ras_enable.get_value() ? 0x300000 : 0);
                } else if (!count) value = 0;
                else if (offset == CTRL_FCH_CFG0) {
                    value = (p_fast_channel_word_bits.get_value() << 21) |
                        ((p_fast_channels_per_group.get_value() - 1) << 16) |
                        ((fast_groups() - 1) << 11) | (is_mbx() && !p_cfg2_ns.get_value() ? 1u << 10 : 0) | (count - 1);
                } else if (!is_mbx() || p_cfg2_ns.get_value()) value = 0;
                else if (offset == FCH_CTRL) value = m_fast_control;
                else if (offset == FCG_INT_EN) value = m_fast_group_enable;
                else if (offset == FCG_INT_ST) value = fast_group_status();
                else value = m_fast_pending[(offset - FCH_GRP_INT_ST) / 4];
            } else if (count && is_mbx() && !p_cfg2_ns.get_value()) {
                if (offset == FCH_CTRL) m_fast_control = value & 4;
                if (offset == FCG_INT_EN) m_fast_group_enable = value & fast_group_mask();
                update_combined_irq();
            }
        } else return false;
        if (trans.is_read()) std::memcpy(trans.get_data_ptr(), &value, len);
        trans.set_response_status(tlm::TLM_OK_RESPONSE);
        return true;
    }

    void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        uint64_t offset = trans.get_address();
        const unsigned int len = trans.get_data_length();
        uint8_t* data = trans.get_data_ptr();

        trans.set_dmi_allowed(false);
        if (data == nullptr || offset >= REG_SPACE_SIZE || len > REG_SPACE_SIZE - offset ||
            (len != 1 && len != 2 && len != 4 && len != 8)) {
            record_bad_access(trans);
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return;
        }
        if (!full_byte_enables(trans) || trans.get_streaming_width() < len) {
            record_bad_access(trans);
            trans.set_response_status(!full_byte_enables(trans) ?
                tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE : tlm::TLM_BURST_ERROR_RESPONSE);
            return;
        }
        if (trans.get_command() != tlm::TLM_READ_COMMAND &&
            trans.get_command() != tlm::TLM_WRITE_COMMAND) {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return;
        }
        if (offset % len) {
            reject_register_access(trans);
            return;
        }
        if (m_reset_asserted && trans.is_write()) {
            trans.set_response_status(tlm::TLM_OK_RESPONSE);
            return;
        }
        const bool security = p_cfg2_ns.get_value() && offset < SECURITY_BLOCK_SIZE;
        if (p_cfg2_ns.get_value()) {
            auto* ext = trans.get_extension<RequestContextTlmExtension>();
            const bool tagged = ext && ext->get_context().secure_valid;
            const bool secure = tagged && ext->get_context().secure;
            // Untagged SI firmware can discover the wrapper but cannot change SG.
            if (!secure && (security ? tagged || trans.is_write() : !m_nonsecure)) {
                if (trans.is_read()) std::memset(data, 0, len);
                trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
                return;
            }
            if (!security) offset -= SECURITY_BLOCK_SIZE;
        }
        bool peer_offline = false;
        if (!security && !is_mbx() && trans.is_write()) {
            unsigned channel;
            uint64_t reg;
            const uint64_t fast_end = FCW0 + p_fast_channel_count.get_value() *
                (p_fast_channel_word_bits.get_value() / 8);
            const bool transfer = (offset >= FCW0 && offset < fast_end) ||
                (p_cfg2_ns.get_value() && (offset == 0x2000 || offset == 0x2004)) ||
                (decode_dbch_offset(offset, channel, reg) && reg == DBCW_SET);
            if (transfer) {
                if (auto peer = paired_mbx()) peer_offline = !peer->m_operational;
            }
        }
        if (!m_operational || peer_offline) {
            // A powered-down endpoint is unavailable. With Auto Op unadvertised,
            // the requester must wake the domain and retry; never silently lose data.
            if (trans.is_read()) std::memset(data, 0, len);
            trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
            return;
        }
        if (security) {
            // SSC/RSC share identification and feature registers, never channel state.
            if (len != 4) {
                reject_register_access(trans);
                return;
            }
            if (trans.is_write() || (offset != CTRL_FEAT_SPT0 && offset != CTRL_FEAT_SPT1 &&
                offset != CTRL_DBCH_CFG0 && offset != 0x30 && offset != CTRL_FCH_CFG0 &&
                offset != CTRL_IIDR && offset != CTRL_AIDR)) {
                if (trans.is_write() && offset == SECURITY_GROUP) {
                    uint32_t value;
                    std::memcpy(&value, data, sizeof(value));
                    m_nonsecure = value & 1;
                }
                if (trans.is_read()) {
                    uint32_t value = offset == CTRL_BLK_ID ? (is_mbx() ? 3u : 2u) : 0u;
                    if (offset == SECURITY_GROUP) value = m_nonsecure;
                    std::memcpy(data, &value, sizeof(value));
                }
                trans.set_response_status(tlm::TLM_OK_RESPONSE);
                return;
            }
        }
        // Unimplemented FIFO channels and FIFO RAM diagnostics are RAZ/WI.
        if ((offset >= 0x2000 && offset < 0x3000) ||
            (offset >= 0x30 && offset < 0x34) ||
            (offset >= 0x410 && offset < 0x418) ||
            (offset >= 0xf020 && offset < 0xf030)) {
            uint32_t value = 0;
            if (p_cfg2_ns.get_value() && len == 4) {
                if (trans.is_write()) std::memcpy(&value, data, sizeof(value));
                value = fifo_access(offset, trans.is_write(), value);
                update_combined_irq();
            }
            if (trans.is_read()) {
                std::memset(data, 0, len);
                if (len == 4) std::memcpy(data, &value, sizeof(value));
            }
            trans.set_response_status(tlm::TLM_OK_RESPONSE);
            return;
        }
        if (fast_ras_access(trans, offset)) {
            return;
        }
        if (len != 4) {
            reject_register_access(trans);
            return;
        }

        if (trans.get_command() == tlm::TLM_READ_COMMAND) {
            if (len == 4) {
                unsigned channel = 0;
                uint64_t reg = 0;
                const bool corrupted = is_mbx() && decode_dbch_offset(offset, channel, reg) &&
                    (reg == DBCW_ST || reg == DBCW_ST_MSK) && detect_ram_error(false, channel);
                const uint32_t value = read32(offset);
                std::memcpy(data, &value, sizeof(value));
                if (corrupted) {
                    trans.set_response_status(tlm::TLM_OK_RESPONSE);
                    corrupted_read(trans, false);
                    return;
                }
                if (offset == CTRL_BLK_ID || offset == CTRL_FEAT_SPT0 ||
                    offset == CTRL_FEAT_SPT1 || offset == CTRL_DBCH_CFG0 ||
                    offset == CTRL_OP || offset == CTRL_IIDR ||
                    offset == CTRL_AIDR) {
                    std::ostringstream detail;
                    detail << "offset=0x" << std::hex << offset
                           << " value=0x" << value;
                    trace_event("control-read", detail.str());
                }
            } else {
                m_frame.copy_read(offset, data, len);
            }
        } else if (trans.get_command() == tlm::TLM_WRITE_COMMAND) {
            if (m_reset_asserted) {
                trace_event("write-ignored-during-reset");
                trans.set_response_status(tlm::TLM_OK_RESPONSE);
                return;
            }
            if (len == 4) {
                uint32_t value;
                std::memcpy(&value, data, sizeof(value));
                write32(offset, value, &trans);
            } else {
                m_frame.copy_write(offset, data, len);
            }
        } else {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return;
        }

        trans.set_response_status(tlm::TLM_OK_RESPONSE);
    }

protected:
    void end_of_elaboration() override
    {
        const bool mbx = is_mbx();

        m_frame.configure(mbx, channel_count(), p_feat_spt0.get_value(),
                          p_cfg2_ns.get_value() ? 1 : 0,
                          p_cfg2_ns.get_value() ? 0x2000 : p_iidr.get_value(),
                          p_aidr.get_value());
        const unsigned count = p_fast_channel_count.get_value();
        const unsigned bits = p_fast_channel_word_bits.get_value();
        const unsigned per_group = p_fast_channels_per_group.get_value();
        if (p_cfg2_ns.get_value() && (channel_count() != 32 || count != 1 ||
            bits != 32 || per_group != 1 || p_ras_enable.get_value())) {
            SC_REPORT_FATAL(name(), "invalid Cfg2 non-secure MHU configuration");
        }
        if ((bits != 32 && bits != 64) || count > 4096 / (bits / 8) ||
            per_group == 0 || per_group > 32 ||
            (count + per_group - 1) / per_group > 32) {
            SC_REPORT_FATAL(name(), "invalid fast channel configuration");
        }
        reset_fast_ras();
        if (mbx) {
            s_mbx = this;
            s_mbx_by_pair[p_pair.get_value()] = this;
        } else {
            s_pbx = this;
            s_pbx_by_pair[p_pair.get_value()] = this;
        }
        update_combined_irq();
    }

    void start_of_simulation() override
    {
        if (p_fast_channel_count.get_value()) {
            const auto peer = is_mbx() ? paired_pbx() : paired_mbx();
            if (peer && (p_fast_channel_count.get_value() != peer->p_fast_channel_count.get_value() ||
                         p_fast_channel_word_bits.get_value() != peer->p_fast_channel_word_bits.get_value())) {
                SC_REPORT_FATAL(name(), "paired fast channel count/width mismatch");
            }
        }
        initialize_scmi_shared_memory();
        if (!is_mbx() && p_assert_power_on_reset.get_value()) {
            schedule_power_on_reset(true);
        }
    }

public:
    SC_HAS_PROCESS(mhu320ae);

    bool runtime_drop_next_doorbell(unsigned int channel)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        if (m_reset_asserted || is_mbx() ||
            p_protocol.get_value() != "doorbell-bridge" ||
            channel >= channel_count()) {
            return false;
        }

        m_runtime_doorbell_fault.armed = true;
        m_runtime_doorbell_fault.channel = channel;
        return true;
    }

    void runtime_clear_doorbell_fault()
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        m_runtime_doorbell_fault.armed = false;
    }

    runtime_doorbell_fault_state runtime_doorbell_fault_snapshot() const
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        return m_runtime_doorbell_fault;
    }

    // Functional detector stimulus, independent of architectural non-destructive ERRINS.
    // kind: 0 SEC data, 1 SEC address, 2 DED. Detection occurs on RAM use or scrub.
    bool runtime_inject_ram_fault(bool fast, unsigned channel, unsigned kind, unsigned bit = 0)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        const unsigned count = fast ? p_fast_channel_count.get_value() : channel_count();
        const unsigned width = fast ? p_fast_channel_word_bits.get_value() : 32;
        if (!is_mbx() || !p_ras_enable.get_value() || m_reset_asserted || !m_operational ||
            channel >= count || kind > 2 || bit >= width || m_ram_faults[fast][channel].kind) {
            return false;
        }
        m_ram_faults[fast][channel] = {kind + 1, bit};
        return true;
    }

    bool runtime_set_ecc_diagnostic_fault(bool fast, bool encoder, bool decoder)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        if (!is_mbx() || !p_ras_enable.get_value() || m_reset_asserted || !m_operational ||
            (fast && !p_fast_channel_count.get_value())) return false;
        m_ecc_diagnostic_fault[fast] = (encoder ? 1u : 0u) | (decoder ? 2u : 0u);
        return true;
    }

    // Functional power Q-channel. A denied request must be withdrawn before retry.
    // Physical power sequencing and automatic peer wake-up are outside this model.
    bool runtime_request_power_state(bool down)
    {
        std::lock_guard<std::recursive_mutex> pair_guard(*m_pair_lock);
        if (m_reset_asserted) return false;
        if (!down) {
            m_power_requested = m_power_denied = false;
            m_operational = true;
        } else if (!m_power_requested) {
            m_power_requested = true;
            const auto control = load<uint32_t>(CTRL_OP);
            bool busy = (control & 1) || (m_fctrl & (1u << 29)) ||
                        !m_synthetic_postbox_completions.empty();
            if (!(control & 2)) {
                for (unsigned channel = 0; channel < channel_count(); ++channel)
                    busy |= m_frame.status(channel) != 0;
                busy |= m_fifo.full;
                if (is_mbx()) {
                    for (auto pending : m_fast_pending) busy |= pending != 0;
                }
            }
            m_power_denied = busy;
            m_operational = busy;
        }
        update_power_outputs();
        return down ? !m_operational : m_operational;
    }

    void ram_fault_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
    {
        (void)delay;
        trans.set_dmi_allowed(false);
        if (!trans.is_write() || trans.get_address() || !trans.get_data_ptr() ||
            trans.get_data_length() != 4 || trans.get_streaming_width() < 4 ||
            !full_byte_enables(trans)) {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return;
        }
        uint32_t value;
        std::memcpy(&value, trans.get_data_ptr(), sizeof(value));
        const bool accepted = !(value & 0x1fc00000u) &&
            runtime_inject_ram_fault(value >> 31, value & 0xffff,
                                     (value >> 29) & 3, (value >> 16) & 0x3f);
        trans.set_response_status(accepted ? tlm::TLM_OK_RESPONSE : tlm::TLM_ADDRESS_ERROR_RESPONSE);
    }

    tlm_utils::simple_target_socket<mhu320ae, DEFAULT_TLM_BUSWIDTH> target_socket;
    tlm_utils::simple_target_socket_optional<mhu320ae, DEFAULT_TLM_BUSWIDTH> ram_fault_socket;
    tlm_utils::simple_initiator_socket_optional<mhu320ae, DEFAULT_TLM_BUSWIDTH> fmu_fault_socket;
    tlm_utils::simple_initiator_socket<mhu320ae, DEFAULT_TLM_BUSWIDTH> initiator_socket;
    InitiatorSignalSocket<bool> irq;
    InitiatorSignalSocket<bool> fault_irq;
    InitiatorSignalSocket<bool> error_irq;
    sc_core::sc_vector<InitiatorSignalSocket<bool>> fch_irq;
    InitiatorSignalSocket<bool> power_on_reset;
    MultiInitiatorSignalSocket<> system_reset;
    TargetSignalSocket<bool> reset;
    TargetSignalSocket<bool> power_qreqn;
    InitiatorSignalSocket<bool> power_qacceptn;
    InitiatorSignalSocket<bool> power_qdeny;
    sc_core::sc_vector<InitiatorSignalSocket<bool>> requester_hold;
    sc_core::sc_vector<InitiatorSignalSocket<bool>> power_domain_reset;

    explicit mhu320ae(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , p_pair("pair", std::string(""))
        , p_protocol("protocol", std::string("scmi"))
        , p_frame("frame", std::string("pbx"))
        , p_channel_count("channel_count", DBCH_CHANNELS)
        , p_fast_channel_count("fast_channel_count", 0)
        , p_fast_channel_word_bits("fast_channel_word_bits", 32)
        , p_fast_channels_per_group("fast_channels_per_group", 32)
        , p_ras_enable("ras_enable", false)
        , p_cfg2_ns("cfg2_ns", false)
        , p_feat_spt0("feat_spt0", 1)
        , p_feat_spt1("feat_spt1", 0)
        , p_iidr("iidr", 0x0000043b)
        , p_aidr("aidr", 0x20)
        , p_doorbell_commit_on_notify("doorbell_commit_on_notify", false)
        , p_direct_boot_compat("direct_boot_compat", false)
        , p_direct_boot_status("direct_boot_status", 0,
                              "PSA status for direct-boot synthetic replies")
        , p_scmi_transport("scmi_transport", std::string("mailbox"))
        , p_tx_shmem("tx_shmem", 0x00180000)
        , p_rx_shmem("rx_shmem", 0x00180100)
        , p_scmi_channel_stride("scmi_channel_stride", 0)
        , p_scmi_channel_base_index("scmi_channel_base_index", 0)
        , p_scmi_channel_count("scmi_channel_count", 1)
        , p_init_shmem("init_shmem", true)
        , p_requester_hold_enable("requester_hold_enable", false)
        , p_ack_bit("ack_bit", 0)
        , p_power_domain_version("power_domain_version", 0x00020000)
        , p_sys_power_version("sys_power_version", 0x00020000)
        , p_power_domain_attributes("power_domain_attributes", 0)
        , p_power_domain_name("power_domain_name", std::string("AP"))
        , p_performance_domain_count("performance_domain_count", 1)
        , p_assert_power_on_reset("assert_power_on_reset", false)
        , p_power_domain_reset_count("power_domain_reset_count", 0)
        , p_power_domain_reset_delay_ns("power_domain_reset_delay_ns", 1)
        , p_power_domain_reset_assert_on_power_off("power_domain_reset_assert_on_power_off", true)
        , p_power_domain_reset_pulse_on_power_on("power_domain_reset_pulse_on_power_on", false)
        , p_system_power_reset_delay_ns("system_power_reset_delay_ns", 1)
        , p_system_power_reset_pulse_width_ns("system_power_reset_pulse_width_ns", 1)
        , p_doorbell_ack_trigger_channel("doorbell_ack_trigger_channel", 0)
        , p_doorbell_ack_trigger_value("doorbell_ack_trigger_value", 0)
        , p_doorbell_ack_channel("doorbell_ack_channel", 0)
        , p_doorbell_ack_value("doorbell_ack_value", 0)
        , p_doorbell_ack_seed_address("doorbell_ack_seed_address", 0)
        , p_doorbell_ack_seed_words("doorbell_ack_seed_words", std::vector<unsigned int>())
        , p_rpmsg_ns_enable("rpmsg_ns_enable", false)
        , p_rpmsg_ns_name("rpmsg_ns_name", std::string(""))
        , p_rpmsg_ns_remote_addr("rpmsg_ns_remote_addr", 1024)
        , p_rpmsg_ns_vring_address("rpmsg_ns_vring_address", 0)
        , p_rpmsg_ns_vring_num("rpmsg_ns_vring_num", 32)
        , p_rpmsg_ns_vring_align("rpmsg_ns_vring_align", 16)
        , p_rpmsg_ns_signal_channel("rpmsg_ns_signal_channel", 0)
        , p_rpmsg_ns_signal_value("rpmsg_ns_signal_value", 1)
        , p_rpmsg_ns_signal_delay_ns("rpmsg_ns_signal_delay_ns", 0)
        , p_rpmsg_ns_poll_period_ns("rpmsg_ns_poll_period_ns", 100000)
        , p_rpmsg_ns_max_polls("rpmsg_ns_max_polls", 1000)
        , p_synthetic_txdone_delay_ns("synthetic_txdone_delay_ns", 1000)
        , p_trace("trace", false)
        , p_trace_limit("trace_limit", 256)
        , p_trace_file("trace_file", std::string(""))
        , m_scrub_event(false)
        , m_ras_irq_event(false)
        , m_pair_lock(pair_lock(p_pair.get_value()))
        , m_irq_update_event(false)
        , m_power_domain_reset_events("power_domain_reset_events")
        , target_socket("target_socket")
        , ram_fault_socket("ram_fault_socket")
        , fmu_fault_socket("fmu_fault_socket")
        , initiator_socket("initiator_socket")
        , irq("irq")
        , fault_irq("fault_irq")
        , error_irq("error_irq")
        , fch_irq("fch_irq", 32,
                  [](const char* n, size_t) { return new InitiatorSignalSocket<bool>(n); })
        , power_on_reset("power_on_reset")
        , system_reset("system_reset")
        , reset("reset")
        , power_qreqn("power_qreqn")
        , power_qacceptn("power_qacceptn")
        , power_qdeny("power_qdeny")
        , requester_hold("requester_hold", p_scmi_channel_count.get_value(),
                         [](const char* n, size_t) { return new InitiatorSignalSocket<bool>(n); })
        , power_domain_reset("power_domain_reset", p_power_domain_reset_count.get_value(),
                             [](const char* n, size_t) { return new InitiatorSignalSocket<bool>(n); })
    {
        m_doorbell_ack_seed_words = load_doorbell_ack_seed_words();
        reset.register_value_changed_cb(
            [this](const bool& asserted) { apply_reset(asserted); });
        power_qreqn.register_value_changed_cb(
            [this](const bool& value) { runtime_request_power_state(!value); });

        SC_METHOD(emit_ras_irq);
        sensitive << m_ras_irq_event;
        dont_initialize();

        SC_METHOD(scrub_step);
        sensitive << m_scrub_event;
        dont_initialize();

        SC_METHOD(emit_combined_irq);
        sensitive << m_irq_update_event;
        dont_initialize();

        SC_THREAD(emit_power_on_reset);

        SC_METHOD(emit_synthetic_postbox_completions);
        sensitive << m_synthetic_postbox_completion_event;
        dont_initialize();

        SC_THREAD(emit_power_domain_reset);
        SC_THREAD(emit_system_power_reset);
        SC_THREAD(rpmsg_ns_worker);
        SC_THREAD(requester_hold_worker);

        target_socket.register_b_transport(this, &mhu320ae::b_transport);
        ram_fault_socket.register_b_transport(this, &mhu320ae::ram_fault_transport);
    }
};

extern "C" void module_register();
