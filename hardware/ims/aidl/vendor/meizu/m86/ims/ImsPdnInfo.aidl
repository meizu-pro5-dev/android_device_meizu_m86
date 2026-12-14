/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.meizu.m86.ims;

/**
 * Active IMS PDN parameters (rmnet interface, local IPv4/IPv6 addresses, P-CSCF, DNS).
 */
@VintfStability
parcelable ImsPdnInfo {
    int slotId;
    int cid;
    boolean active;
    String ifname = "";
    String protocol = "";
    String[] addresses;
    String[] pcscf;
    String[] dnses;
    int mtu;
}
