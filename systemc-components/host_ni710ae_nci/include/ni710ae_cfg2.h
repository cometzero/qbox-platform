/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <vector>

// The Cfg2 configuration port has a 4 KiB page per node. Each clock domain
// owns its component pages and any APU page immediately following a component.
class ni710ae_cfg2
{
    struct component {
        uint8_t type, id, interfaces;
        bool apu;
    };
    using clock_domain = std::vector<component>;
    using topology = std::vector<clock_domain>;
    static constexpr component asni(uint8_t id, bool apu = false) { return {4, id, 0x52, apu}; }
    static constexpr component amni(uint8_t id, bool apu = false) { return {5, id, 0x52, apu}; }
    static constexpr component pmu(uint8_t id) { return {6, id, 0, false}; }
    static constexpr component switch_node(uint8_t id, uint8_t ports, bool apu = false)
    {
        return {9, id, ports, apu};
    }

    static topology domains(unsigned profile)
    {
        switch (profile) {
        case 5: // System Control
            return {{asni(0), asni(1), amni(0), amni(1), amni(2), amni(3), amni(4),
                     amni(5), amni(6), amni(7), amni(9, true), amni(10), amni(11), pmu(17)},
                    {asni(2), pmu(18)}, {amni(8, true), pmu(19)},
                    {switch_node(12, 1, true), pmu(20)}};
        case 6: // Peripheral
            return {{switch_node(1, 4), pmu(6)}, {asni(1, true), amni(0), pmu(7)},
                    {asni(0), pmu(8)}, {switch_node(2, 5), pmu(9)}};
        case 7: // DSU
            return {{switch_node(2, 2), pmu(8)},
                    {asni(1), amni(0, true), amni(1, true), switch_node(3, 1, true), pmu(9)},
                    {asni(2), pmu(10)}, {asni(0), pmu(11)}};
        case 8: // System Management Domain
            return {{switch_node(8, 12), switch_node(12, 9), pmu(21)},
                    {switch_node(13, 3), pmu(22)},
                    {asni(2, true), amni(1), amni(2), switch_node(9, 10), pmu(23)},
                    {asni(3, true), amni(3), pmu(24)},
                    {asni(0), asni(1), asni(5), amni(0, true), amni(5, true), amni(6),
                     switch_node(7, 1, true), switch_node(11, 2), pmu(25)},
                    {asni(4, true), amni(4, true), switch_node(10, 1), pmu(26)}};
        default:
            return {};
        }
    }

    struct apu {
        std::array<std::array<uint32_t, 6>, 8> regions {};
        uint32_t node_id = 0;
        uint32_t control = 8; // 4 KiB protection granularity.
    };
    std::map<uint32_t, uint32_t> m_discovery;
    std::map<uint32_t, apu> m_apus;
    static constexpr uint64_t page_mask = 0xfff;
    static constexpr uint32_t ctrl = 0xff8;
    static constexpr uint32_t iidr = 0xffc;

    static bool region_word(uint32_t off) { return off < 8 * 32 && off % 32 < 24; }

public:
    static bool supports(unsigned profile) { return profile >= 5 && profile <= 8; }
    bool has_apu(uint32_t base) const { return m_apus.count(base) != 0; }
    uint32_t node_id(uint32_t base) const { return m_apus.at(base).node_id; }
    uint32_t control(uint32_t base) const { return m_apus.at(base).control; }

    void reset(unsigned profile)
    {
        m_discovery.clear();
        m_apus.clear();
        const auto tree = domains(profile);
        const std::array<uint8_t, 12> id = {
            static_cast<uint8_t>(profile == 8 ? 0x74 : 0x54), 0, 0, 0,
            0x3d, 0xb4, 0x1b, 0, 0x0d, 0xf0, 0x05, 0xb1
        };
        for (uint32_t i = 0; i < id.size(); ++i)
            m_discovery[0xfd0 + 4 * i] = id[i];
        for (uint32_t level = 0; level <= 2; ++level) {
            const auto base = level * 0x1000;
            m_discovery[base] = level;
            m_discovery[base + 4] = level == 2 ? tree.size() : 1;
            if (level < 2)
                m_discovery[base + 8] = base + 0x1000;
        }
        uint32_t next = 0x3000;
        for (uint32_t i = 0; i < tree.size(); ++i) {
            const uint32_t cd = next;
            m_discovery[0x2008 + 4 * i] = cd;
            m_discovery[cd] = (i << 16) | 3;
            m_discovery[cd + 4] = tree[i].size();
            next += 0x1000;
            for (uint32_t j = 0; j < tree[i].size(); ++j) {
                const auto c = tree[i][j];
                const uint32_t base = next;
                m_discovery[cd + 8 + 4 * j] = base;
                m_discovery[base] = (uint32_t(c.id) << 16) | c.type;
                next += 0x1000;
                if (!c.interfaces)
                    continue;
                for (unsigned off = 4; off <= 0x24; off += 4)
                    m_discovery[base + off] = 0;
                m_discovery[base + 4] = c.interfaces;
                m_discovery[base + 0x14] = c.id;
                if (c.apu) {
                    m_discovery[base + 0x24] = 1;
                    m_discovery[base + 0x28] = 0; // APU sub-feature
                    m_discovery[base + 0x2c] = next;
                    m_apus[next].node_id = m_discovery[base];
                    next += 0x1000;
                }
            }
        }
    }

    bool read(uint32_t address, uint32_t& value) const
    {
        const auto node = m_discovery.find(address);
        if (node != m_discovery.end()) {
            value = node->second;
            return true;
        }
        const auto a = m_apus.find(address & ~page_mask);
        if (a == m_apus.end())
            return false;
        const uint32_t off = address & page_mask;
        if (off == ctrl)
            value = a->second.control;
        else if (off == iidr)
            value = 1;
        else if (region_word(off))
            value = a->second.regions[off / 32][(off % 32) / 4];
        else
            return false;
        return true;
    }

    bool write(uint32_t address, uint32_t value)
    {
        if (m_discovery.count(address))
            return true;
        const auto a = m_apus.find(address & ~page_mask);
        if (a == m_apus.end())
            return false;
        const uint32_t off = address & page_mask;
        if (off == iidr)
            return true;
        if (off == ctrl) {
            a->second.control = 8 | (a->second.control & 1) | (value & 7);
            return true;
        }
        if (!region_word(off))
            return false;
        auto& region = a->second.regions[off / 32];
        if (!(region[0] & 4)) {
            static constexpr uint32_t masks[] = {
                0xfffff007, 0xffffffff, 0xfffff00f, 0xffffffff, 0x0fff0fff, 0x0fff0fff
            };
            const auto word = (off % 32) / 4;
            region[word] = value & masks[word];
        }
        return true;
    }

    // Permissions for a single page, in PRID's native NS-W/S-W/NS-R/S-R order.
    uint32_t permissions(uint32_t apu_base, uint64_t address, int requester) const
    {
        const auto& a = m_apus.at(apu_base);
        if (!(a.control & 1))
            return 15;
        std::array<const std::array<uint32_t, 6>*, 2> match {};
        for (const auto& r : a.regions) {
            const auto base = (uint64_t(r[1]) << 32) | (r[0] & 0xfffff000);
            const auto end = (uint64_t(r[3]) << 32) | r[2] | page_mask;
            if (!(r[0] & 1) || address < base || address > end)
                continue;
            auto& selected = match[(r[0] >> 1) & 1];
            if (selected)
                return 0; // Ambiguous matches of the same class fault.
            selected = &r;
        }
        const auto region = match[0] ? match[0] : match[1];
        if (!region)
            return 0;
        const auto& r = *region;
        const unsigned valid = r[2] & 15;
        if (requester < 0 && valid)
            return 0;
        bool found = false;
        unsigned perms = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const auto entity = r[4 + i / 2] >> (16 * (i % 2));
            if ((valid & (1u << i)) && requester == int(entity & 255)) {
                perms |= (entity >> 8) & 15;
                found = true;
            }
        }
        return !found && !(valid & 1) ? (r[4] >> 8) & 15 : perms;
    }
};
