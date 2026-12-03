/* The network side of netio.h where the host has no socket API (Switch 2):
 * no adapter, so the SMAP sends into nothing and receives nothing, and
 * enabling Ethernet turns itself back off. C89. */

#include "common/Pcsx2Defs.h"
#include "Config.h"
#include "netio.h"

void InitNet(void)
{
	log_cb(RETRO_LOG_WARN, "DEV9: no network on this platform, Ethernet stays off\n");
	EmuConfig.DEV9.EthEnable = false;
}

void ReconfigureLiveNet(const struct Pcsx2Config* old_config)
{
	if (EmuConfig.DEV9.EthEnable && !old_config->DEV9.EthEnable)
		InitNet();
}

void TermNet(void) { }

void tx_put(const void* head, int head_len, const void* tail, int tail_len)
{
	(void)head;
	(void)head_len;
	(void)tail;
	(void)tail_len;
}

void ad_reset(void) { }

bool net_rx_deliver(void)
{
	return false;
}
