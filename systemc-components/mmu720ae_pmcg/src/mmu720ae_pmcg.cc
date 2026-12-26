/* SPDX-License-Identifier: BSD-3-Clause */

#include <module_factory_registery.h>
#include <mmu720ae_pmcg.h>

extern "C" void module_register()
{
    GSC_MODULE_REGISTER_C(mmu720ae_pmcg);
}
