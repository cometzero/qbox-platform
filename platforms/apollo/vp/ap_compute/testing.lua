local AP_SMMU_FAULT_BANK_COUNT = 1
local AP_SMMU_FAULT_RECORD_COUNT = 2
local testing = {}

function testing.define_faults(ctx, platform, policy)
    if not policy.fault_event_test_enabled then return end
    local port = ctx.options.smmu_backend == "systemc-mmu720ae" and "irq_eventq" or "irq_out_0"
    local sink = platform.ap_smmu_0[port].bind
    assert(platform.ap_smmu_event_fanout == nil, "duplicate Apollo object")
    platform.ap_smmu_event_fanout = {
        moduletype = "signal_fanout";
        signal_out = {
            bind = sink .. ";&ap_smmu_fault_observer.fault_in";
        };
    }

    assert(platform.ap_smmu_fault_observer == nil, "duplicate Apollo object")
    platform.ap_smmu_fault_observer = {
        moduletype = "zena_fmu";
        bank_count = AP_SMMU_FAULT_BANK_COUNT;
        record_count = AP_SMMU_FAULT_RECORD_COUNT;
        enforce_sys_key = false;
        fault_input_enabled = true;
        fault_input_record = 1;
        fault_source = "ap_smmu_0." .. port;
        fault_id = "smmuv3-eventq";
        fault_sink = sink:sub(2);
        event_log = ctx.getenv_or("QBOX_APOLLO_FAULT_EVENT_LOG", "");
        log_level = 0;
    }
    platform.ap_smmu_0[port] = {bind = "&ap_smmu_event_fanout.signal_in"}
end

function testing.define_endpoints(ctx, platform, policy)
    assert(platform.ap_pcie_irq_test_endpoint == nil, "duplicate Apollo object")
    if policy.pcie_irq_test_enabled then
        platform.ap_pcie_irq_test_endpoint = {
            moduletype = "virtio_net_pci";
            args = {"&platform.ap_qemu_inst", "&platform.ap_gpex_0"};
            addr = "01.0";
            mac = "52:54:00:12:34:56";
            netdev_str = "type=user";
        }
    end
end

return testing
