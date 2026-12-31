// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pc.h"
#include "snap.h"
enum { NET_REGS = 128 << 10, NET_MSIX = 16 << 10 };
void net_init(CPU *c, u8 *config, int irq);
void net_reset(void);
int net_82573(void);
int net_link(int up);
void net_config(void);
void net_poll(void);
int net_mmio(int bar, u32 r, void *b, int n, int wr);
int net_mmio_fast(int bar, u32 r, u64 *v, int n, int wr);
u32 net_io(u32 off, int wr, u32 v);
void net_stop(void);
void net_save(Snap *s); // with pc_lock held
void net_load(Snap *s); // with pc_lock held, after net_init/net_reset
#ifdef NET_TEST
void net_test_output(const u8 *p, int n);
void net_test_set_stalled(int s);
extern u32 net_test_addr;
extern u8 net_test_addr6[16];
extern int net_test_listener, net_test_datagram;
extern int net_test_tcp, net_test_udp, net_test_dns;
extern int net_test_tcp6, net_test_udp6;
extern int (*net_test_ip6_route)(void);
void net_test_ip6_recheck(void);
void net_test_ip6_age_ra(u64 ns);
void net_test_ip6_add_host(const u8 ip[16]);
#endif
enum { NS_TIMER_ARM, NS_RETRY_FIRE, NS_RETRY_RESEND, NS_RETRY_PERSIST, NS_RETRY_SYNACK, NS_RETRY_PUMP, NS_RETRY_FIN,
       NS_PUMP_WINBLOCK, NS_PUMP_RXBLOCK, NS_RXMISS, NS_RXMISS_NODESC, NS_CAPFULL, NS_FLUSH_BLOCK,
       NS_FWD_QUEUED, NS_POLL_TIMEOUT, NS_POLL_READY, NS_IMM_ACK, NS_DUPACK, NS_TRUNC,
       NS_TCPREADY, NS_FASTREXMIT, NS_EVICT, NS_NSTAT };
extern u64 net_stats[NS_NSTAT];
void net_stats_print(void);
