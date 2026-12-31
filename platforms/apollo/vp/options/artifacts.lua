-- SPDX-License-Identifier: BSD-3-Clause
-- Host artifacts policy, evaluated once before hardware construction.
return function(options, apollo_dir)
    options.root = apollo_dir.."../../../../../"
    options.deploy = options.root.."build/tmp/deploy/images/fvp-rd-aspen/"

    options.rse_rom = options.getenv_or("QBOX_RDASPEN_RSE_ROM", options.deploy.."rse-rom-image.img")
    options.rse_flash = options.getenv_or("QBOX_RDASPEN_RSE_FLASH", options.deploy.."rse-flash-image.img")
    options.rse_otp = options.getenv_or("QBOX_RDASPEN_RSE_OTP", options.deploy.."rse-otp-image.img")
    options.ap_flash = options.getenv_or("QBOX_RDASPEN_AP_FLASH", options.deploy.."ap-flash-image.img")
    options.flash_writeback = options.getenv_or("QBOX_RDASPEN_FLASH_WRITEBACK", "false") == "true"
    options.flash_defer_backing_flush_interval =
        options.getenv_number_or("QBOX_RDASPEN_FLASH_DEFER_FLUSH_INTERVAL", 1024)
    options.ap_virtio = {
        disk_image = options.getenv_or("QBOX_RDASPEN_ROOTFS", options.deploy.."baremetal-image-fvp-rd-aspen.wic");
        extra_disk_images = {
            options.getenv_or("QBOX_RDASPEN_EXTRA_BLK1", options.deploy.."efi-capsule-update-disk-image-fvp-rd-aspen.img");
            options.getenv_or("QBOX_RDASPEN_EXTRA_BLK2", options.root.."build/qbox-fvp-rd-aspen/rd-aspen-extra-blk2.raw");
            options.getenv_or("QBOX_RDASPEN_EXTRA_BLK3", options.root.."build/qbox-fvp-rd-aspen/rd-aspen-extra-blk3.raw");
        };
        netdev = options.getenv_or(
            "QBOX_APOLLO_NETDEV",
            options.getenv_or("QBOX_RDASPEN_NETDEV", "type=user,hostfwd=tcp::2222-:22"));
        trace = options.getenv_or("QBOX_RDASPEN_VIRTIO_TRACE", "false") == "true";
        trace_file = options.getenv_or("QBOX_RDASPEN_VIRTIO_TRACE_FILE", "");
        trace_limit = tonumber(options.getenv_or("QBOX_RDASPEN_VIRTIO_TRACE_LIMIT", "4096"));
        trace_filter = options.getenv_or("QBOX_RDASPEN_VIRTIO_TRACE_FILTER", "control");
    }
    local boot0 = os.getenv("QBOX_APOLLO_UFS_BOOT0")
    if boot0 then
        local boot_lun = tonumber(options.getenv_or("QBOX_APOLLO_UFS_BOOT_LUN", "1"))
        assert(boot_lun == 1 or boot_lun == 2, "invalid bBootLunEn")
        options.ufs = {
            boot_lun = boot_lun;
            rpmb = assert(os.getenv("QBOX_APOLLO_UFS_RPMB"));
            images = {
                [0] = options.ap_virtio.disk_image;
                boot0;
                assert(os.getenv("QBOX_APOLLO_UFS_BOOT1"));
                options.ap_virtio.extra_disk_images[1];
            };
        }
        local factory = os.getenv("QBOX_APOLLO_UFS_FACTORY")
        if factory and factory ~= "" then
            assert(factory:sub(1, 1) == "/", "UFS factory directory must be absolute")
            options.ufs.config = factory.."/config.raw"
            options.ufs.boot_lun = 0
            for lun = 0, 3 do
                options.ufs.images[lun] = factory.."/lu"..lun..".raw"
            end
        end
        -- Never attach the writable UFS WIC or capsule to a second device.
        local dir = assert(os.getenv("QBOX_APOLLO_VIRTIO_DIR"))
        options.ap_virtio.disk_image = dir.."/virtio-blk0.raw"
        for i = 1, 3 do
            options.ap_virtio.extra_disk_images[i] = dir.."/virtio-blk"..i..".raw"
        end
    end
    options.host_si_cl0_sram_map_file = options.getenv_or(
        "QBOX_RDASPEN_HOST_SI_CL0_SRAM_MAP_FILE",
        "")
    options.host_si_cl1_sram_map_file = options.getenv_or(
        "QBOX_RDASPEN_HOST_SI_CL1_SRAM_MAP_FILE",
        "")
    options.host_ap_shared_sram_map_file = options.getenv_or(
        "QBOX_RDASPEN_HOST_AP_SHARED_SRAM_MAP_FILE",
        "")
    options.host_ap_bl2_header_sram_map_file = options.getenv_or(
        "QBOX_RDASPEN_HOST_AP_BL2_HEADER_SRAM_MAP_FILE",
        "")
    options.host_sram_shared_memory =
        options.getenv_or("QBOX_RDASPEN_HOST_SRAM_SHARED_MEMORY", "false") == "true"
    function options.host_sram_shared_memory_enabled(map_file)
        return options.host_sram_shared_memory and map_file == ""
    end
    options.provisioning_bundle = options.getenv_or(
        "QBOX_RDASPEN_PROVISIONING_BUNDLE",
        options.deploy.."combined_provisioning_message.bin")
    options.rse_log = options.getenv_or(
        "QBOX_RDASPEN_RSE_LOG",
        options.root.."build/qbox-fvp-rd-aspen/qbox-rse.log")
    options.secure_console_log = options.getenv_or(
        "QBOX_RDASPEN_SECURE_CONSOLE_LOG",
        options.root.."build/qbox-fvp-rd-aspen/qbox-secure-console.log")
    options.primary_console_log = options.getenv_or(
        "QBOX_RDASPEN_PRIMARY_CONSOLE_LOG",
        options.root.."build/qbox-fvp-rd-aspen/qbox-primary-console.log")
    options.rse_uart_read_file = options.getenv_or("QBOX_RDASPEN_UART_READ_FILE", "/dev/null")
    options.secure_uart_read_file = options.getenv_or(
        "QBOX_RDASPEN_SECURE_UART_READ_FILE",
        "/dev/null")
    options.primary_uart_read_file = options.getenv_or(
        "QBOX_RDASPEN_PRIMARY_UART_READ_FILE",
        "/dev/null")
    options.uart_poll_interval_ms = tonumber(options.getenv_or(
        "QBOX_RDASPEN_UART_POLL_INTERVAL_MS",
        "100"))
end
