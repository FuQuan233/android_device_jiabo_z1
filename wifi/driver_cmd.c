/* SPDX-License-Identifier: Apache-2.0 */
/* Android's supplicant MACADDR query is a textual driver command even when
 * scan, association and signal queries use standard nl80211. Read the real
 * interface address through the ordinary ioctl; no private firmware ABI.
 */
#include "includes.h"

#include <errno.h>
#include <netlink/attr.h>
#include <netlink/msg.h>

#include "common.h"
#include "driver_nl80211.h"
#include "linux_ioctl.h"

/* The shared MediaTek WLAN driver uses this ABI for suspend ARP filtering. */
static int set_suspend_mode(struct i802_bss *bss, u8 enabled)
{
    struct nl_msg *msg = nl80211_bss_msg(bss, 0, NL80211_CMD_VENDOR);
    struct nlattr *data;

    if (!msg)
        return -ENOMEM;
    if (nla_put_u32(msg, NL80211_ATTR_VENDOR_ID, 0x000ce7) ||
        nla_put_u32(msg, NL80211_ATTR_VENDOR_SUBCMD, 0x1260))
        goto fail;
    data = nla_nest_start(msg, NL80211_ATTR_VENDOR_DATA);
    if (!data || nla_put_u8(msg, 1, enabled))
        goto fail;
    nla_nest_end(msg, data);
    return send_and_recv_msgs(bss->drv, msg, NULL, NULL, NULL, NULL);

fail:
    nlmsg_free(msg);
    return -ENOBUFS;
}

int wpa_driver_nl80211_driver_cmd(void *priv, char *cmd, char *buf,
                                size_t buf_len)
{
    struct i802_bss *bss = priv;
    u8 address[ETH_ALEN];
    int ret;

    if (!bss || !bss->drv || !bss->drv->global || !cmd || !buf || !buf_len)
        return -EINVAL;
    if (!os_strcasecmp(cmd, "SETSUSPENDMODE 0") ||
        !os_strcasecmp(cmd, "SETSUSPENDMODE 1")) {
        buf[0] = '\0';
        return set_suspend_mode(bss, cmd[15] == '1');
    }
    if (os_strcasecmp(cmd, "MACADDR")) {
        buf[0] = '\0';
        return -EOPNOTSUPP;
    }
    buf[0] = '\0';

    ret = linux_get_ifhwaddr(bss->drv->global->ioctl_sock, bss->ifname, address);
    if (ret)
        return ret;
    ret = os_snprintf(buf, buf_len, "Macaddr = " MACSTR "\n", MAC2STR(address));
    if (os_snprintf_error(buf_len, ret)) {
        buf[0] = '\0';
        return -ENOBUFS;
    }
    return ret;
}

/* This STA-only port does not implement these private P2P operations. */
int wpa_driver_set_p2p_noa(void *priv, u8 count, int start, int duration)
{
    return -EOPNOTSUPP;
}

int wpa_driver_get_p2p_noa(void *priv, u8 *buf, size_t len)
{
    return -EOPNOTSUPP;
}

int wpa_driver_set_p2p_ps(void *priv, int legacy_ps, int opp_ps, int ctwindow)
{
    return -EOPNOTSUPP;
}

int wpa_driver_set_ap_wps_p2p_ie(void *priv, const struct wpabuf *beacon,
                              const struct wpabuf *proberesp,
                              const struct wpabuf *assocresp)
{
    return -EOPNOTSUPP;
}
