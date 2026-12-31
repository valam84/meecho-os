#ifndef STUB_NETDRIVER_H
#define STUB_NETDRIVER_H
#include <sys/types.h>
#define NDEV_ETH_PACKET_MIN 60
#define NDEV_ETH_PACKET_MAX 1514
#define NDEV_ETH_PACKET_TAG 4
#define NDEV_ETH_PACKET_CRC 4
#define NDEV_ETH_PACKET_MAX_TAGGED (NDEV_ETH_PACKET_MAX + NDEV_ETH_PACKET_TAG)
#define NDEV_CAP_MCAST 1
#define NDEV_CAP_BCAST 2
#define NDEV_CAP_HWADDR 4
#define NDEV_MODE_BCAST 1
#define NDEV_MODE_MCAST_LIST 2
#define NDEV_MODE_MCAST_ALL 4
#define NDEV_MODE_PROMISC 8
#define NDEV_LINK_DOWN 1
#define NDEV_LINK_UP 2
#define IFM_ETHER 0x20
#define IFM_10_T 3
#define IFM_100_TX 6
#define IFM_1000_T 16
#define IFM_FDX 0x100000
#define IFM_HDX 0x200000
struct netdriver_data;
typedef struct { uint8_t na_addr[6]; } netdriver_addr_t;
struct netdriver {
	const char *ndr_name;
	int (*ndr_init)(unsigned, netdriver_addr_t *, uint32_t *, unsigned *);
	void (*ndr_stop)(void);
	void (*ndr_set_mode)(unsigned, const netdriver_addr_t *, unsigned);
	void (*ndr_set_hwaddr)(const netdriver_addr_t *);
	ssize_t (*ndr_recv)(struct netdriver_data *, size_t);
	int (*ndr_send)(struct netdriver_data *, size_t);
	unsigned (*ndr_get_link)(uint32_t *);
	void (*ndr_intr)(unsigned);
	void (*ndr_tick)(void);
};
void netdriver_task(const struct netdriver *);
const char *netdriver_name(void);
void netdriver_recv(void);
void netdriver_send(void);
void netdriver_link(void);
void netdriver_stat_oerror(uint32_t);
void netdriver_stat_coll(uint32_t);
void netdriver_stat_ierror(uint32_t);
void netdriver_copyin(struct netdriver_data *, size_t, void *, size_t);
void netdriver_copyout(struct netdriver_data *, size_t, const void *, size_t);
#endif
