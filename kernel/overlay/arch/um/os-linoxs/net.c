// SPDX-License-Identifier: GPL-2.0
/*
 * eth0 for `linoxs run`: Ethernet frames over a host datagram socket (one
 * frame per datagram), whose other end is a userspace NAT on the Mac
 * (linoxs-net). The host fd number comes from the command line:
 *
 *   linoxs_net=FD
 *
 * Receive runs from the fd's IRQ; transmit writes at once and drops the
 * frame if the socket is full (the NAT's TCP retransmits, as on a wire).
 */
#include <linux/etherdevice.h>
#include <linux/init.h>
#include <linux/if_vlan.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <irq_kern.h>
#include <os.h>

#define FRAME_MAX (ETH_FRAME_LEN + VLAN_HLEN)

static int net_fd = -1;

static int __init linoxs_net_setup(char *str)
{
	if (kstrtoint(str, 10, &net_fd))
		net_fd = -1;
	return 1;
}
__setup("linoxs_net=", linoxs_net_setup);

static irqreturn_t linoxs_net_rx(int irq, void *dev_id)
{
	struct net_device *dev = dev_id;

	for (;;) {
		struct sk_buff *skb = netdev_alloc_skb_ip_align(dev, FRAME_MAX);
		int n;

		if (!skb) {
			dev->stats.rx_dropped++;
			break;
		}
		n = os_read_file(net_fd, skb->data, FRAME_MAX);
		if (n <= 0) {
			dev_kfree_skb_irq(skb);
			break;
		}
		skb_put(skb, n);
		skb->protocol = eth_type_trans(skb, dev);
		dev->stats.rx_packets++;
		dev->stats.rx_bytes += n;
		netif_rx(skb);
	}
	return IRQ_HANDLED;
}

static netdev_tx_t linoxs_net_xmit(struct sk_buff *skb, struct net_device *dev)
{
	int n;

	if (skb_linearize(skb)) {
		dev->stats.tx_dropped++;
		goto out;
	}
	n = os_write_file(net_fd, skb->data, skb->len);
	if (n == skb->len) {
		dev->stats.tx_packets++;
		dev->stats.tx_bytes += n;
	} else {
		dev->stats.tx_dropped++;
	}
out:
	dev_kfree_skb(skb);
	return NETDEV_TX_OK;
}

static int linoxs_net_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int linoxs_net_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static const struct net_device_ops linoxs_net_ops = {
	.ndo_open = linoxs_net_open,
	.ndo_stop = linoxs_net_stop,
	.ndo_start_xmit = linoxs_net_xmit,
	.ndo_set_mac_address = eth_mac_addr,
	.ndo_validate_addr = eth_validate_addr,
};

static int __init linoxs_net_init(void)
{
	static const u8 mac[ETH_ALEN] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
	struct net_device *dev;
	int err;

	if (net_fd < 0)
		return 0;
	dev = alloc_etherdev(0);
	if (!dev)
		return -ENOMEM;
	strscpy(dev->name, "eth0", sizeof(dev->name));
	dev->netdev_ops = &linoxs_net_ops;
	dev->max_mtu = ETH_DATA_LEN;
	eth_hw_addr_set(dev, mac);

	os_set_fd_block(net_fd, 0);
	err = register_netdev(dev);
	if (err)
		goto free;
	err = um_request_irq(UM_IRQ_ALLOC, net_fd, IRQ_READ, linoxs_net_rx, 0,
			     "eth0", dev);
	if (err < 0) {
		unregister_netdev(dev);
		goto free;
	}
	return 0;
free:
	free_netdev(dev);
	pr_err("linoxs net: eth0 on host fd %d failed: %d\n", net_fd, err);
	return err;
}
device_initcall(linoxs_net_init);
