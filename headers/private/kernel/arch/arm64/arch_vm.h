/*
 * Copyright 2018, Jaroslaw Pelczar <jarek@jpelczar.com>
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_VM_H_
#define _KERNEL_ARCH_ARM64_ARCH_VM_H_


#define PAGE_SHIFT		12


extern bool gArm64Erratum2441007;

bool flush_va_if_accessed(uint64_t pte, addr_t va, int asid);

#ifdef __cplusplus
extern "C" {
#endif

// Device memory in this physical range takes posted writes: it is mapped
// Device-nGnRE where other device memory is Device-nGnRnE. To be called before
// anything maps it.
void arm64_add_posted_mmio_range(phys_addr_t base, phys_size_t size);
void arm64_use_16_bit_asids();

#ifdef __cplusplus
}
#endif

#endif /* _KERNEL_ARCH_ARM64_ARCH_VM_H_ */
