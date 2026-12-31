-- QVP extensions; these assignments do not describe physical RoS peripherals.
local virtio = {}

local ROS_BLOCK_DEVICE_COUNT = 4
local ROS_VIRTIO_P9_BASE = 0x30010000
local ROS_VIRTIO_P9_INTID = 288
local ROS_VIRTIO_BLOCK_BASES = {
    0x30020000;
    0x30030000;
    0x30040000;
    0x30050000;
}
local ROS_VIRTIO_BLOCK_SPIS = {257; 258; 259; 260}
local ROS_VIRTIO_BLOCK_INTIDS = {289; 290; 291; 292}
local ROS_VIRTIO_NET_BASE = 0x30060000
local ROS_VIRTIO_NET_SPI = 261
local ROS_VIRTIO_NET_INTID = 293
local ROS_UFS_BASE = 0x30070000
local ROS_UFS_SPI = 262
local ROS_VIRTIO_RNG_BASE = 0x30080000
local ROS_VIRTIO_RNG_SPI = 263
local ROS_VIRTIO_RNG_INTID = 295

function virtio.define(ctx, platform, hw)
    local options = ctx.options
    local ROS_MMIO_SIZE = hw.ROS_MMIO_SIZE

    local function drive(path)
        return "file=" .. path:gsub(",", ",,") .. ",format=raw,if=none,cache=writeback"
    end

    if options.enable_ap_cpus and options.ufs then
        platform.ap_ufs = {
            moduletype = "ufs";
            args = {"&platform.ap_qemu_inst"};
            mem = {
                address = ROS_UFS_BASE;
                size = ROS_MMIO_SIZE;
                bind = "&host_router.initiator_socket";
            };
            irq_out = {bind = "&ap_gic.spi_in_" .. ROS_UFS_SPI};
            serial = "ApolloUFS";
            boot_lun = options.ufs.boot_lun;
            rpmb = drive(options.ufs.rpmb);
            lu_config = options.ufs.config and drive(options.ufs.config) or nil;
        }
        for lun = 0, 3 do
            platform["ap_ufs_lu_" .. lun] = {
                moduletype = "ufs_lu";
                args = {"&platform.ap_qemu_inst", "&platform.ap_ufs"};
                lun = lun;
                boot_id = not options.ufs.config and (lun == 1 or lun == 2) and lun or 0;
                blkdev_str = drive(options.ufs.images[lun]);
            }
        end
    end
    if options.enable_ap_cpus then
        for i = 0, ROS_BLOCK_DEVICE_COUNT - 1 do
            local image = i == 0 and options.ap_virtio.disk_image or options.ap_virtio.extra_disk_images[i]
            assert(platform["ap_virtioblk_" .. i] == nil, "duplicate Apollo object")
            platform["ap_virtioblk_" .. i] = {
                moduletype = "virtio_mmio_blk";
                args = {"&platform.ap_qemu_inst"};
                mem = {
                    address = ROS_VIRTIO_BLOCK_BASES[i + 1];
                    size = ROS_MMIO_SIZE;
                    bind = "&host_router.initiator_socket";
                    mirror_4k_aperture = true;
                };
                irq_out = {bind = "&ap_gic.spi_in_" .. ROS_VIRTIO_BLOCK_SPIS[i + 1]};
                blkdev_str = drive(image);
                trace = options.ap_virtio.trace;
                trace_file = options.ap_virtio.trace_file;
                trace_limit = options.ap_virtio.trace_limit;
                trace_filter = options.ap_virtio.trace_filter;
            }
        end
    end

    assert(platform.ap_virtionet_0 == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_virtionet_0 = {
            moduletype = "virtio_mmio_net";
            args = {"&platform.ap_qemu_inst"};
            mem = {
                address = ROS_VIRTIO_NET_BASE;
                size = ROS_MMIO_SIZE;
                bind = "&host_router.initiator_socket";
                mirror_4k_aperture = true;
            };
            irq_out = {bind = "&ap_gic.spi_in_" .. ROS_VIRTIO_NET_SPI};
            netdev_str = options.ap_virtio.netdev;
            trace = options.ap_virtio.trace;
            trace_file = options.ap_virtio.trace_file;
            trace_limit = options.ap_virtio.trace_limit;
            trace_filter = options.ap_virtio.trace_filter;
        }
    end

    assert(platform.ap_virtiorng_0 == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_virtiorng_0 = {
            moduletype = "virtio_mmio_rng";
            args = {"&platform.ap_qemu_inst"};
            mem = {
                address = ROS_VIRTIO_RNG_BASE;
                size = ROS_MMIO_SIZE;
                bind = "&host_router.initiator_socket";
                mirror_4k_aperture = true;
            };
            irq_out = {bind = "&ap_gic.spi_in_" .. ROS_VIRTIO_RNG_SPI};
            trace = options.ap_virtio.trace;
            trace_file = options.ap_virtio.trace_file;
            trace_limit = options.ap_virtio.trace_limit;
            trace_filter = options.ap_virtio.trace_filter;
        }
    end
end

virtio.map = {
    ROS_BLOCK_DEVICE_COUNT = ROS_BLOCK_DEVICE_COUNT;
    ROS_VIRTIO_P9_BASE = ROS_VIRTIO_P9_BASE;
    ROS_VIRTIO_P9_INTID = ROS_VIRTIO_P9_INTID;
    ROS_VIRTIO_BLOCK_BASES = ROS_VIRTIO_BLOCK_BASES;
    ROS_VIRTIO_BLOCK_SPIS = ROS_VIRTIO_BLOCK_SPIS;
    ROS_VIRTIO_BLOCK_INTIDS = ROS_VIRTIO_BLOCK_INTIDS;
    ROS_VIRTIO_NET_BASE = ROS_VIRTIO_NET_BASE;
    ROS_VIRTIO_NET_SPI = ROS_VIRTIO_NET_SPI;
    ROS_VIRTIO_NET_INTID = ROS_VIRTIO_NET_INTID;
    ROS_UFS_BASE = ROS_UFS_BASE;
    ROS_UFS_SPI = ROS_UFS_SPI;
    ROS_UFS_INTID = ROS_UFS_SPI + 32;
    ROS_VIRTIO_RNG_BASE = ROS_VIRTIO_RNG_BASE;
    ROS_VIRTIO_RNG_SPI = ROS_VIRTIO_RNG_SPI;
    ROS_VIRTIO_RNG_INTID = ROS_VIRTIO_RNG_INTID;
}

function virtio.bind_ap_view_targets(platform, bind_ap_target)
    if platform.ap_ufs then bind_ap_target(platform.ap_ufs.mem) end
    for i = 0, ROS_BLOCK_DEVICE_COUNT - 1 do
        local virtio = platform["ap_virtioblk_" .. i]
        if virtio ~= nil and virtio.mem ~= nil then
            bind_ap_target(virtio.mem)
        end
    end

    if platform.ap_virtionet_0 ~= nil and platform.ap_virtionet_0.mem ~= nil then
        bind_ap_target(platform.ap_virtionet_0.mem)
    end
    if platform.ap_virtiorng_0 ~= nil and platform.ap_virtiorng_0.mem ~= nil then
        bind_ap_target(platform.ap_virtiorng_0.mem)
    end
end

function virtio.lower_decode_priorities(platform, lower_decode_priority, priority)
    if platform.ap_ufs then lower_decode_priority(platform.ap_ufs.mem, priority) end
    for i = 0, ROS_BLOCK_DEVICE_COUNT - 1 do
        local virtio = platform["ap_virtioblk_" .. i]
        if virtio ~= nil and virtio.mem ~= nil then
            lower_decode_priority(virtio.mem, priority)
        end
    end

    if platform.ap_virtionet_0 ~= nil and platform.ap_virtionet_0.mem ~= nil then
        lower_decode_priority(platform.ap_virtionet_0.mem, priority)
    end
    if platform.ap_virtiorng_0 ~= nil and platform.ap_virtiorng_0.mem ~= nil then
        lower_decode_priority(platform.ap_virtiorng_0.mem, priority)
    end
end

return virtio
