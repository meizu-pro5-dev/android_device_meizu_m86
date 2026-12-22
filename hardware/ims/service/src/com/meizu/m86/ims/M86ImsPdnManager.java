/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.TelephonyNetworkSpecifier;
import android.telephony.SubscriptionManager;
import android.util.Log;

import vendor.meizu.m86.ims.ImsPdnInfo;

import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.util.ArrayList;
import java.util.List;

/**
 * Manages per-slot cellular IMS PDN requests via ConnectivityManager so Android's
 * DataNetworkController brings up the "ims" APN concurrently with the default LTE PDN
 * and forwards active LinkProperties (interface, IPv4/IPv6 addresses, P-CSCF, DNS) to the
 * vendor IM86Ims HAL.
 */
public final class M86ImsPdnManager {
    private static final String TAG = "M86ImsPdnManager";

    private final ConnectivityManager mConnectivityManager;
    private final M86ImsHalClient mHalClient;
    private final Object mLock = new Object();
    private final SlotPdnState[] mSlots;

    private static final class SlotPdnState {
        int subId = SubscriptionManager.INVALID_SUBSCRIPTION_ID;
        ConnectivityManager.NetworkCallback callback;
        Network activeNetwork;
        ImsPdnInfo lastPdn;
    }

    public M86ImsPdnManager(Context context, M86ImsHalClient halClient, int numSlots) {
        mConnectivityManager = context.getSystemService(ConnectivityManager.class);
        mHalClient = halClient;
        mSlots = new SlotPdnState[numSlots];
        for (int i = 0; i < numSlots; i++) {
            mSlots[i] = new SlotPdnState();
        }
    }

    public void requestImsPdn(int slotId, int subId) {
        if (mConnectivityManager == null || slotId < 0 || slotId >= mSlots.length) {
            return;
        }
        if (!SubscriptionManager.isValidSubscriptionId(subId)) {
            Log.w(TAG, "slot" + (slotId + 1) + ": ignoring IMS PDN request for invalid subId="
                    + subId);
            return;
        }

        ConnectivityManager.NetworkCallback oldCb = null;
        ConnectivityManager.NetworkCallback newCb;
        synchronized (mLock) {
            SlotPdnState st = mSlots[slotId];
            if (st.callback != null && st.subId == subId) {
                return;
            }
            oldCb = st.callback;
            st.subId = subId;
            st.activeNetwork = null;
            st.lastPdn = null;
            newCb = createCallback(slotId);
            st.callback = newCb;
        }

        if (oldCb != null) {
            safeUnregister(oldCb);
        }

        NetworkRequest request = new NetworkRequest.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_IMS)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED)
                .setNetworkSpecifier(new TelephonyNetworkSpecifier.Builder()
                        .setSubscriptionId(subId)
                        .build())
                .build();

        try {
            Log.i(TAG, "slot" + (slotId + 1) + ": requesting IMS PDN (subId=" + subId + ")");
            mConnectivityManager.requestNetwork(request, newCb);
        } catch (RuntimeException e) {
            Log.e(TAG, "slot" + (slotId + 1) + ": requestNetwork(IMS) failed: " + e.getMessage());
            synchronized (mLock) {
                if (mSlots[slotId].callback == newCb) {
                    mSlots[slotId].callback = null;
                }
            }
        }
    }

    public void releaseImsPdn(int slotId) {
        if (slotId < 0 || slotId >= mSlots.length) {
            return;
        }
        ConnectivityManager.NetworkCallback oldCb;
        synchronized (mLock) {
            SlotPdnState st = mSlots[slotId];
            oldCb = st.callback;
            st.callback = null;
            st.subId = SubscriptionManager.INVALID_SUBSCRIPTION_ID;
            st.activeNetwork = null;
            st.lastPdn = null;
        }
        if (oldCb != null) {
            Log.i(TAG, "slot" + (slotId + 1) + ": releasing IMS PDN request");
            safeUnregister(oldCb);
            notifyPdnDown(slotId);
        }
    }

    public void releaseAll() {
        for (int i = 0; i < mSlots.length; i++) {
            releaseImsPdn(i);
        }
    }

    public void resendActivePdnsToHal() {
        List<ImsPdnInfo> active = new ArrayList<>();
        synchronized (mLock) {
            for (SlotPdnState st : mSlots) {
                if (st.lastPdn != null && st.lastPdn.active) {
                    active.add(st.lastPdn);
                }
            }
        }
        for (ImsPdnInfo info : active) {
            mHalClient.notifyPdnState(info);
        }
    }

    private ConnectivityManager.NetworkCallback createCallback(int slotId) {
        return new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                synchronized (mLock) {
                    if (mSlots[slotId].callback != this) {
                        Log.i(TAG, "slot" + (slotId + 1)
                                + ": ignoring stale IMS PDN onAvailable (" + network + ")");
                        return;
                    }
                    mSlots[slotId].activeNetwork = network;
                }
                Log.i(TAG, "slot" + (slotId + 1) + ": IMS network available (" + network + ")");
                if (mConnectivityManager != null && network != null) {
                    LinkProperties lp = mConnectivityManager.getLinkProperties(network);
                    if (lp != null) {
                        handleLinkProperties(slotId, this, lp);
                    }
                }
            }

            @Override
            public void onLinkPropertiesChanged(Network network, LinkProperties lp) {
                synchronized (mLock) {
                    if (mSlots[slotId].callback != this) {
                        return;
                    }
                    if (network != null) {
                        mSlots[slotId].activeNetwork = network;
                    }
                }
                if (lp != null) {
                    handleLinkProperties(slotId, this, lp);
                }
            }

            @Override
            public void onLost(Network network) {
                synchronized (mLock) {
                    if (mSlots[slotId].callback != this) {
                        Log.i(TAG, "slot" + (slotId + 1)
                                + ": ignoring stale callback IMS PDN onLost (" + network + ")");
                        return;
                    }
                    Network active = mSlots[slotId].activeNetwork;
                    if (active == null || !active.equals(network)) {
                        Log.i(TAG, "slot" + (slotId + 1) + ": ignoring stale IMS PDN onLost ("
                                + network + ", active=" + active + ")");
                        return;
                    }
                    mSlots[slotId].activeNetwork = null;
                    mSlots[slotId].lastPdn = null;
                }
                Log.i(TAG, "slot" + (slotId + 1) + ": IMS PDN lost (" + network + ")");
                notifyPdnDown(slotId);
            }

            @Override
            public void onUnavailable() {
                Log.w(TAG, "slot" + (slotId + 1) + ": IMS PDN unavailable");
            }
        };
    }

    private void handleLinkProperties(int slotId, ConnectivityManager.NetworkCallback cb,
            LinkProperties lp) {
        ImsPdnInfo info = buildPdnInfo(slotId, lp);
        synchronized (mLock) {
            if (mSlots[slotId].callback != cb) {
                return;
            }
            mSlots[slotId].lastPdn = info;
        }
        Log.i(TAG, "slot" + (slotId + 1) + ": IMS PDN up ifname=" + info.ifname
                + " proto=" + info.protocol
                + " addrs=" + info.addresses.length
                + " pcscf=" + info.pcscf.length
                + " mtu=" + info.mtu);
        mHalClient.notifyPdnState(info);
    }

    private void notifyPdnDown(int slotId) {
        ImsPdnInfo down = new ImsPdnInfo();
        down.slotId = slotId;
        down.cid = -1;
        down.active = false;
        down.ifname = "";
        down.protocol = "";
        down.addresses = new String[0];
        down.pcscf = new String[0];
        down.dnses = new String[0];
        down.mtu = 0;
        mHalClient.notifyPdnState(down);
    }

    private static ImsPdnInfo buildPdnInfo(int slotId, LinkProperties lp) {
        ImsPdnInfo info = new ImsPdnInfo();
        info.slotId = slotId;
        info.cid = -1;
        info.active = true;
        info.ifname = lp.getInterfaceName() != null ? lp.getInterfaceName() : "";
        info.mtu = lp.getMtu() > 0 ? lp.getMtu() : 1500;

        boolean hasV4 = false;
        boolean hasV6 = false;
        List<String> addrs = new ArrayList<>();
        for (LinkAddress la : lp.getLinkAddresses()) {
            InetAddress addr = la.getAddress();
            if (addr == null) {
                continue;
            }
            if (addr instanceof Inet4Address) {
                hasV4 = true;
            } else if (addr instanceof Inet6Address) {
                hasV6 = true;
            }
            String host = addr.getHostAddress();
            if (host != null && !host.isEmpty()) {
                addrs.add(host + "/" + la.getPrefixLength());
            }
        }
        if (hasV4 && hasV6) {
            info.protocol = "IPV4V6";
        } else if (hasV6) {
            info.protocol = "IPV6";
        } else {
            info.protocol = "IP";
        }
        info.addresses = addrs.toArray(new String[0]);

        List<String> pcscf = new ArrayList<>();
        for (InetAddress addr : lp.getPcscfServers()) {
            String host = addr != null ? addr.getHostAddress() : null;
            if (host != null && !host.isEmpty()) {
                pcscf.add(host);
            }
        }
        info.pcscf = pcscf.toArray(new String[0]);

        List<String> dnses = new ArrayList<>();
        for (InetAddress addr : lp.getDnsServers()) {
            String host = addr != null ? addr.getHostAddress() : null;
            if (host != null && !host.isEmpty()) {
                dnses.add(host);
            }
        }
        info.dnses = dnses.toArray(new String[0]);
        return info;
    }

    private void safeUnregister(ConnectivityManager.NetworkCallback cb) {
        if (mConnectivityManager == null || cb == null) {
            return;
        }
        try {
            mConnectivityManager.unregisterNetworkCallback(cb);
        } catch (IllegalArgumentException ignored) {
        }
    }
}
