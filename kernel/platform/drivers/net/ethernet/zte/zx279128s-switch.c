// SPDX-License-Identifier: GPL-2.0-only
/* Z500 RAM candidate: Linux software bridge only. No switch notifiers,
 * hardware learning, indexed VLAN/FDB access or switch work scheduling. */
#include <linux/compiler.h>
#include "zx279128s-eth.h"
void zx_sw_init(struct zx_eth_adapter *adapter)
{
 WRITE_ONCE(adapter->sw_ready, false);
 WRITE_ONCE(adapter->sw_members, 0);
 dev_info(adapter->dev, "Z500 software bridge only; hardware switch notifications disabled\n");
}
void zx_sw_work(struct work_struct *work) { (void)work; }
void zx_sw_port_down(struct zx_eth_adapter *adapter, int port)
{ (void)adapter; (void)port; }
