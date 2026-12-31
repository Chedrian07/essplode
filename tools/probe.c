// SPDX-License-Identifier: GPL-3.0-only
// Checks what the vCPU offers: exit latency (hvc and brk), FPCR.NEP/AH, FlagM2, TSO, IPA granule.
#include <Hypervisor/Hypervisor.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>
#define CK(x) do{hv_return_t r_=(x); if(r_) printf("%s -> %x\n",#x,r_);}while(0)
extern char c_hvc[],c_brk[],c_fp[],c_end[];
__asm__(".text\n.p2align 3\n_c_hvc: hvc #1\n b _c_hvc\n_c_brk: brk #1\n b _c_brk\n"
"_c_fp: mov x0,#6\n msr fpcr,x0\n mrs x9,fpcr\n fmov d0,#1.0\n ins v0.d[1],v0.d[0]\n fmov d1,#2.0\n fadd d0,d0,d1\n mov x1,v0.d[0]\n mov x2,v0.d[1]\n"
"movi v3.2d,#0\n fdiv d3,d3,d3\n fmov x3,d3\n scvtf d0,x0\n mov x4,v0.d[1]\n fcmp d3,d0\n axflag\n mrs x5,nzcv\n mrs x6,cntfrq_el0\n mrs x7,id_aa64mmfr0_el1\n"
"fcmp d0,d0\n mrs x10,nzcv\n .inst 0xd500401f\n mrs x8,nzcv\n hvc #2\n_c_end:\n");
hv_vcpu_t v; hv_vcpu_exit_t*x;
static void go(long pc){CK(hv_vcpu_set_reg(v,HV_REG_PC,pc));CK(hv_vcpu_set_reg(v,HV_REG_CPSR,0x3c5));}
int main(){
  hv_vm_config_t cfg=hv_vm_config_create(); uint32_t b; hv_vm_config_get_max_ipa_size(&b); printf("max ipa %u\n",b); hv_vm_config_set_ipa_size(cfg,b);
  CK(hv_vm_create(cfg)); char*m=mmap(0,1<<20,3,MAP_ANON|MAP_PRIVATE,-1,0);
  memcpy(m,c_hvc,c_end-c_hvc); sys_icache_invalidate(m,4096); CK(hv_vm_map(m,0x10000000,1<<20,7));
  CK(hv_vcpu_create(&v,&x,0)); CK(hv_vcpu_set_trap_debug_exceptions(v,1));
  CK(hv_vcpu_set_sys_reg(v,HV_SYS_REG_CPACR_EL1,3<<20));
  mach_timebase_info_data_t tb; mach_timebase_info(&tb);
  for(int k=0;k<2;k++){ long pc=0x10000000+(k?c_brk-c_hvc:0); int N=200000; go(pc); CK(hv_vcpu_run(v));
    uint64_t t=mach_absolute_time(); for(int i=0;i<N;i++){ if(k)hv_vcpu_set_reg(v,HV_REG_PC,pc); hv_vcpu_run(v);} t=mach_absolute_time()-t;
    printf("%s exit round trip %.0f ns (ec %llx)\n",k?"brk":"hvc",(double)t*tb.numer/tb.denom/N,x->exception.syndrome>>26);}
  go(0x10000000+(c_fp-c_hvc)); CK(hv_vcpu_run(v)); printf("ec %llx\n",x->exception.syndrome>>26);
  const char*n[]={"","fadd lo (3.0)","fadd hi (1.0 if NEP)","0/0 (fff8 if AH)","scvtf hi (1.0 if NEP)","axflag nzcv unordered","cntfrq","mmfr0","cfinv nzcv","fpcr","fcmp eq nzcv"};
  for(int i=1;i<11;i++){uint64_t r;hv_vcpu_get_reg(v,HV_REG_X0+i,&r);printf("%-24s %016llx\n",n[i],r);}
  uint64_t a; CK(hv_vcpu_get_sys_reg(v,HV_SYS_REG_ACTLR_EL1,&a)); CK(hv_vcpu_set_sys_reg(v,HV_SYS_REG_ACTLR_EL1,a|2)); CK(hv_vcpu_get_sys_reg(v,HV_SYS_REG_ACTLR_EL1,&a)); printf("actlr %llx\n",a);
}
