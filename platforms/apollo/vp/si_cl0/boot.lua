local module = {}

function module.create(ctx, _runtime)

    local block = {}

    function block.configure_cpu(ctx, cpu)
        cpu.trace_pc = ctx.getenv_bool_or("QBOX_APOLLO_FULL_SI_CL0_PC_TRACE", false);
        cpu.trace_exception_state = ctx.getenv_bool_or(
                "QBOX_APOLLO_FULL_SI_CL0_EXCEPTION_TRACE",
                false);
        cpu.trace_pc_file = ctx.getenv_or(
                "QBOX_APOLLO_FULL_SI_CL0_PC_TRACE_FILE",
                ctx.apollo_root .. "build/qbox-apollo-fvp/full-system/si-cl0-pc-trace.log");
        cpu.trace_pc_interval = ctx.getenv_number_or(
                "QBOX_APOLLO_FULL_SI_CL0_PC_TRACE_INTERVAL",
                "1");
        cpu.trace_pc_limit = ctx.getenv_number_or(
                "QBOX_APOLLO_FULL_SI_CL0_PC_TRACE_LIMIT",
                "4096");
    end

    return block
end

return module
