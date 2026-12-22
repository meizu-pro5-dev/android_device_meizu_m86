/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.os.Bundle;
import android.telephony.ServiceState;
import android.telephony.ims.ImsCallProfile;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsStreamMediaProfile;
import android.telephony.ims.feature.CapabilityChangeRequest;
import android.telephony.ims.feature.ImsFeature;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsCallSessionImplBase;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.telephony.ims.stub.ImsSmsImplBase;
import android.util.Log;

import vendor.meizu.m86.ims.ImsCallInfo;
import vendor.meizu.m86.ims.ImsRegistrationInfo;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.Iterator;
import java.util.List;
import java.util.Set;
import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Per-slot Android 17 MmTelFeature managing VoLTE capability state, MO/MT call sessions,
 * SRVCC handoff cleanup, and SMS-over-IMS for Shannon 333.
 */
public final class M86MmTelFeature extends MmTelFeature
        implements M86ImsCallSession.SessionCallback {
    private static final String TAG = "M86MmTelFeature";

    private static final int SRVCC_HANDOVER_COMPLETED = 1;

    private final int mSlotId;
    private final int mSubId;
    private final M86ImsHalClient mHalClient;
    private final M86ImsRegistration mRegistration;
    private final Executor mWorkerExecutor;
    private final Runnable mOnReadyCallback;
    private final M86ImsSmsImpl mSmsImpl;
    private final AtomicInteger mNextLocalId = new AtomicInteger(1);

    private final Object mLock = new Object();
    private final List<M86ImsCallSession> mSessions = new ArrayList<>();
    private boolean mVoiceEnabled = true;
    private boolean mSmsEnabled = true;
    private int mHalCapabilityMask = 0;

    public M86MmTelFeature(int slotId, int subId, M86ImsHalClient halClient,
            M86ImsRegistration registration, Executor inboundExecutor, Executor workerExecutor,
            Runnable onReadyCallback) {
        super(inboundExecutor);
        mSlotId = slotId;
        mSubId = subId;
        mHalClient = halClient;
        mRegistration = registration;
        mWorkerExecutor = workerExecutor;
        mOnReadyCallback = onReadyCallback;
        mSmsImpl = new M86ImsSmsImpl(slotId, halClient, inboundExecutor, workerExecutor);
        // Must report STATE_READY at construction time (matching AOSP TestMmTelFeature):
        // FeatureConnector/ImsPhoneCallTracker waits for STATE_READY before attaching its
        // listener (which invokes onFeatureReady()) and before calling enableImsForSubscription().
        setFeatureState(ImsFeature.STATE_READY);
    }

    public int getSubId() {
        return mSubId;
    }

    public M86ImsSmsImpl getSmsImpl() {
        return mSmsImpl;
    }

    @Override
    public void onFeatureReady() {
        Log.i(TAG, "slot" + (mSlotId + 1) + " (subId=" + mSubId + "): MmTelFeature ready");
        setFeatureState(ImsFeature.STATE_READY);
        mWorkerExecutor.execute(this::pushEnabledCapabilitiesToHal);
        if (mOnReadyCallback != null) {
            mOnReadyCallback.run();
        }
        publishCapabilities();
    }

    @Override
    public void onFeatureRemoved() {
        Log.i(TAG, "slot" + (mSlotId + 1) + " (subId=" + mSubId + "): MmTelFeature removed");
        clearAllSessions(ImsReasonInfo.CODE_LOCAL_IMS_SERVICE_DOWN, "MmTelFeature removed");
    }

    @Override
    public boolean queryCapabilityConfiguration(int capability, int radioTech) {
        if (radioTech != ImsRegistrationImplBase.REGISTRATION_TECH_LTE) {
            return false;
        }
        synchronized (mLock) {
            if (capability == MmTelCapabilities.CAPABILITY_TYPE_VOICE) {
                return mVoiceEnabled;
            }
            if (capability == MmTelCapabilities.CAPABILITY_TYPE_SMS) {
                return mSmsEnabled;
            }
            return false;
        }
    }

    @Override
    public void changeEnabledCapabilities(CapabilityChangeRequest request,
            CapabilityCallbackProxy c) {
        if (request == null) {
            return;
        }

        synchronized (mLock) {
            for (CapabilityChangeRequest.CapabilityPair pair : request.getCapabilitiesToEnable()) {
                if (pair.getRadioTech() != ImsRegistrationImplBase.REGISTRATION_TECH_LTE) {
                    if (c != null) {
                        c.onChangeCapabilityConfigurationError(pair.getCapability(),
                                pair.getRadioTech(), CAPABILITY_ERROR_GENERIC);
                    }
                    continue;
                }
                if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_VOICE) {
                    mVoiceEnabled = true;
                } else if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_SMS) {
                    mSmsEnabled = true;
                } else if (c != null) {
                    c.onChangeCapabilityConfigurationError(pair.getCapability(),
                            pair.getRadioTech(), CAPABILITY_ERROR_GENERIC);
                }
            }

            for (CapabilityChangeRequest.CapabilityPair pair : request.getCapabilitiesToDisable()) {
                if (pair.getRadioTech() != ImsRegistrationImplBase.REGISTRATION_TECH_LTE) {
                    continue;
                }
                if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_VOICE) {
                    mVoiceEnabled = false;
                } else if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_SMS) {
                    mSmsEnabled = false;
                }
            }
        }

        mWorkerExecutor.execute(this::pushEnabledCapabilitiesToHal);
        publishCapabilities();
    }

    @Override
    public ImsCallProfile createCallProfile(int callSessionType, int callType) {
        ImsCallProfile profile = new ImsCallProfile(callSessionType, callType);
        profile.getMediaProfile().copyFrom(new ImsStreamMediaProfile(
                ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB,
                ImsStreamMediaProfile.DIRECTION_SEND_RECEIVE,
                0 /* videoQuality */,
                ImsStreamMediaProfile.DIRECTION_INACTIVE));
        profile.setCallExtra(ImsCallProfile.EXTRA_CALL_RAT_TYPE,
                String.valueOf(ServiceState.RIL_RADIO_TECHNOLOGY_LTE));
        return profile;
    }

    @Override
    public ImsCallSessionImplBase createCallSession(ImsCallProfile profile) {
        String localId = "m86-mo-" + mSlotId + "-" + mNextLocalId.getAndIncrement();
        M86ImsCallSession session = new M86ImsCallSession(mSlotId, -1, localId, profile,
                false /* isIncoming */, mHalClient, mWorkerExecutor, this);
        synchronized (mLock) {
            mSessions.add(session);
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + ": created MO call session " + localId);
        return session;
    }

    @Override
    public int shouldProcessCall(String[] numbers) {
        if (numbers == null || numbers.length == 0) {
            return PROCESS_CALL_CSFB;
        }
        final boolean voiceReady;
        synchronized (mLock) {
            voiceReady = mVoiceEnabled
                    && mRegistration.isRegistered()
                    && (mHalCapabilityMask & ImsRegistrationInfo.CAP_VOICE) != 0;
        }
        return voiceReady ? PROCESS_CALL_IMS : PROCESS_CALL_CSFB;
    }

    @Override
    public ImsSmsImplBase getSmsImplementation() {
        return mSmsImpl;
    }

    @Override
    public void onSessionClosed(M86ImsCallSession session) {
        synchronized (mLock) {
            mSessions.remove(session);
        }
    }

    public void updateHalCapabilities(int halCapabilityMask) {
        synchronized (mLock) {
            mHalCapabilityMask = halCapabilityMask;
        }
        publishCapabilities();
    }

    public void pushEnabledCapabilitiesToHal() {
        int mask = 0;
        synchronized (mLock) {
            if (mVoiceEnabled) {
                mask |= ImsRegistrationInfo.CAP_VOICE;
            }
            if (mSmsEnabled) {
                mask |= ImsRegistrationInfo.CAP_SMS;
            }
        }
        mHalClient.setFeatureCapabilities(mSlotId, mask);
    }

    public void publishCapabilities() {
        if (getFeatureState() != ImsFeature.STATE_READY) {
            return;
        }
        int activeCaps = 0;
        synchronized (mLock) {
            if (mRegistration.isRegistered()) {
                if (mVoiceEnabled && (mHalCapabilityMask & ImsRegistrationInfo.CAP_VOICE) != 0) {
                    activeCaps |= MmTelCapabilities.CAPABILITY_TYPE_VOICE;
                }
                if (mSmsEnabled && (mHalCapabilityMask & ImsRegistrationInfo.CAP_SMS) != 0) {
                    activeCaps |= MmTelCapabilities.CAPABILITY_TYPE_SMS;
                }
            }
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + ": notifying MmTelCapabilities=0x"
                + Integer.toHexString(activeCaps));
        try {
            notifyCapabilitiesStatusChanged(new MmTelCapabilities(activeCaps));
        } catch (RuntimeException e) {
            Log.w(TAG, "slot" + (mSlotId + 1) + ": notifyCapabilitiesStatusChanged failed", e);
        }
    }

    public void handleCallsChanged(ImsCallInfo[] calls) {
        if (calls == null) {
            calls = new ImsCallInfo[0];
        }

        Set<Integer> seenCallIds = new HashSet<>();
        List<M86ImsCallSession> toNotifyIncoming = new ArrayList<>();
        List<Runnable> updates = new ArrayList<>();
        List<M86ImsCallSession> missingSessions = new ArrayList<>();

        synchronized (mLock) {
            for (ImsCallInfo info : calls) {
                if (info == null) {
                    continue;
                }
                if (info.callId >= 0) {
                    seenCallIds.add(info.callId);
                }

                M86ImsCallSession matched = findSessionLocked(info);
                if (matched != null) {
                    if (info.callId >= 0 && matched.getHalCallId() < 0) {
                        matched.setHalCallId(info.callId);
                    }
                    final M86ImsCallSession target = matched;
                    final ImsCallInfo snapshot = info;
                    updates.add(() -> target.updateFromHal(snapshot));
                    continue;
                }

                if (info.isIncoming && (info.state == ImsCallInfo.STATE_INCOMING
                        || info.state == ImsCallInfo.STATE_WAITING)) {
                    ImsCallProfile profile = createCallProfile(
                            info.isEmergency
                                    ? ImsCallProfile.SERVICE_TYPE_EMERGENCY
                                    : ImsCallProfile.SERVICE_TYPE_NORMAL,
                            info.callType > 0 ? info.callType : ImsCallProfile.CALL_TYPE_VOICE);
                    M86ImsCallSession.populateIncomingProfile(profile, info);
                    String localId = "m86-mt-" + mSlotId + "-" + mNextLocalId.getAndIncrement();
                    M86ImsCallSession incoming = new M86ImsCallSession(mSlotId, info.callId,
                            localId, profile, true /* isIncoming */, mHalClient, mWorkerExecutor,
                            this);
                    mSessions.add(incoming);
                    toNotifyIncoming.add(incoming);
                }
            }

            Iterator<M86ImsCallSession> it = mSessions.iterator();
            while (it.hasNext()) {
                M86ImsCallSession s = it.next();
                int cid = s.getHalCallId();
                if (cid >= 0 && !seenCallIds.contains(cid)) {
                    missingSessions.add(s);
                }
            }
        }

        for (M86ImsCallSession incoming : toNotifyIncoming) {
            Bundle extras = new Bundle();
            extras.putBoolean(EXTRA_IS_UNKNOWN_CALL, false);
            Log.i(TAG, "slot" + (mSlotId + 1) + ": notifyIncomingCall callId="
                    + incoming.getCallId());
            try {
                notifyIncomingCall(incoming, extras);
            } catch (RuntimeException e) {
                Log.e(TAG, "slot" + (mSlotId + 1)
                        + ": notifyIncomingCall failed; rejecting MT call", e);
                int cid = incoming.getHalCallId();
                incoming.close();
                mWorkerExecutor.execute(() -> mHalClient.reject(
                        mSlotId, cid, ImsReasonInfo.CODE_LOCAL_INTERNAL_ERROR));
            }
        }

        for (Runnable r : updates) {
            r.run();
        }

        for (M86ImsCallSession missing : missingSessions) {
            missing.notifyFailedOrTerminated(ImsReasonInfo.CODE_USER_TERMINATED_BY_REMOTE, 0,
                    "Call cleared by modem");
        }
    }

    public void handleRingbackTone(boolean playTone) {
        List<M86ImsCallSession> snapshot;
        synchronized (mLock) {
            snapshot = new ArrayList<>(mSessions);
        }
        for (M86ImsCallSession s : snapshot) {
            s.notifyRingbackTone(playTone);
        }
    }

    public void handleAudioCodecChanged(int audioQuality) {
        List<M86ImsCallSession> snapshot;
        synchronized (mLock) {
            snapshot = new ArrayList<>(mSessions);
        }
        for (M86ImsCallSession s : snapshot) {
            s.updateAudioCodec(audioQuality);
        }
    }

    public void handleSrvccStateChanged(int srvccState) {
        Log.i(TAG, "slot" + (mSlotId + 1) + ": SRVCC state=" + srvccState);
        if (srvccState == SRVCC_HANDOVER_COMPLETED) {
            // CS call tracker has taken over the active voice leg; detach and drop IMS sessions
            // cleanly without sending an IMS hangup or callSessionTerminated.
            List<M86ImsCallSession> snapshot;
            synchronized (mLock) {
                snapshot = new ArrayList<>(mSessions);
                mSessions.clear();
            }
            for (M86ImsCallSession s : snapshot) {
                s.detachOnSrvccCompleted();
            }
        }
    }

    public void clearAllSessions(int reasonCode, String message) {
        List<M86ImsCallSession> snapshot;
        synchronized (mLock) {
            snapshot = new ArrayList<>(mSessions);
            mSessions.clear();
        }
        for (M86ImsCallSession s : snapshot) {
            s.notifyFailedOrTerminated(reasonCode, 0, message);
        }
    }

    private M86ImsCallSession findSessionLocked(ImsCallInfo info) {
        if (info.callId >= 0) {
            for (M86ImsCallSession s : mSessions) {
                if (s.getHalCallId() == info.callId) {
                    return s;
                }
            }
        }
        if (!info.isIncoming) {
            for (M86ImsCallSession s : mSessions) {
                if (!s.isIncoming() && s.getHalCallId() < 0) {
                    return s;
                }
            }
        }
        return null;
    }
}
