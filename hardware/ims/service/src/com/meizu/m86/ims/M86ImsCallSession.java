/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.os.Message;
import android.telephony.ServiceState;
import android.telephony.ims.ImsCallProfile;
import android.telephony.ims.ImsCallSessionListener;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsStreamMediaProfile;
import android.telephony.ims.stub.ImsCallSessionImplBase;
import android.util.Log;

import vendor.meizu.m86.ims.ImsCallInfo;

/**
 * Single VoLTE call session bridging Android 17 Telecom/ImsPhoneCallTracker and Shannon 333 CP
 * via IM86Ims HAL. Never logs phone numbers or caller identities (PII-free).
 */
public final class M86ImsCallSession extends ImsCallSessionImplBase {
    private static final String TAG = "M86ImsCallSession";

    public interface SessionCallback {
        void onSessionClosed(M86ImsCallSession session);
    }

    private final int mSlotId;
    private final M86ImsHalClient mHalClient;
    private final SessionCallback mSessionCallback;
    private final Object mLock = new Object();

    private int mCallId;
    private final String mLocalCallId;
    private final boolean mIsIncoming;
    private boolean mIsMultiparty;
    private boolean mHeld;
    private boolean mProgressingNotified;
    private boolean mEstablishedNotified;
    private boolean mTerminatedNotified;
    private boolean mLocalTerminateRequested;
    private int mState = State.IDLE;

    private ImsCallProfile mCallProfile;
    private ImsCallProfile mLocalProfile;
    private ImsCallProfile mRemoteProfile;
    private ImsCallSessionListener mListener;

    public M86ImsCallSession(int slotId, int initialCallId, String localCallId,
            ImsCallProfile profile, boolean isIncoming, M86ImsHalClient halClient,
            SessionCallback sessionCallback) {
        mSlotId = slotId;
        mCallId = initialCallId;
        mLocalCallId = localCallId;
        mIsIncoming = isIncoming;
        mHalClient = halClient;
        mSessionCallback = sessionCallback;

        mCallProfile = profile != null
                ? profile
                : new ImsCallProfile(ImsCallProfile.SERVICE_TYPE_NORMAL,
                        ImsCallProfile.CALL_TYPE_VOICE);
        ensureVoiceMediaProfile(mCallProfile, ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB);
        mCallProfile.setCallExtra(ImsCallProfile.EXTRA_CALL_RAT_TYPE,
                String.valueOf(ServiceState.RIL_RADIO_TECHNOLOGY_LTE));

        mLocalProfile = new ImsCallProfile(mCallProfile.getServiceType(),
                mCallProfile.getCallType());
        ensureVoiceMediaProfile(mLocalProfile, ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB);

        mRemoteProfile = new ImsCallProfile(mCallProfile.getServiceType(),
                mCallProfile.getCallType());
        ensureVoiceMediaProfile(mRemoteProfile, ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB);

        if (isIncoming) {
            mState = State.NEGOTIATING;
        }
    }

    public int getHalCallId() {
        synchronized (mLock) {
            return mCallId;
        }
    }

    public void setHalCallId(int callId) {
        synchronized (mLock) {
            mCallId = callId;
        }
    }

    public boolean isIncoming() {
        return mIsIncoming;
    }

    @Override
    public void close() {
        synchronized (mLock) {
            mState = State.TERMINATED;
            mListener = null;
        }
        mSessionCallback.onSessionClosed(this);
    }

    @Override
    public String getCallId() {
        synchronized (mLock) {
            return mCallId >= 0 ? String.valueOf(mCallId) : mLocalCallId;
        }
    }

    @Override
    public ImsCallProfile getCallProfile() {
        synchronized (mLock) {
            return mCallProfile;
        }
    }

    @Override
    public ImsCallProfile getLocalCallProfile() {
        synchronized (mLock) {
            return mLocalProfile;
        }
    }

    @Override
    public ImsCallProfile getRemoteCallProfile() {
        synchronized (mLock) {
            return mRemoteProfile;
        }
    }

    @Override
    public String getProperty(String name) {
        synchronized (mLock) {
            return mCallProfile != null ? mCallProfile.getCallExtra(name) : null;
        }
    }

    @Override
    public int getState() {
        synchronized (mLock) {
            return mState;
        }
    }

    @Override
    public boolean isInCall() {
        synchronized (mLock) {
            return mState == State.INITIATED
                    || mState == State.NEGOTIATING
                    || mState == State.ESTABLISHING
                    || mState == State.ESTABLISHED;
        }
    }

    @Override
    public boolean isMultiparty() {
        synchronized (mLock) {
            return mIsMultiparty;
        }
    }

    @Override
    public void setListener(ImsCallSessionListener listener) {
        synchronized (mLock) {
            mListener = listener;
        }
    }

    @Override
    public void setMute(boolean muted) {
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId() + ": setMute(" + muted + ")");
        mHalClient.setMute(mSlotId, muted);
    }

    @Override
    public void start(String callee, ImsCallProfile profile) {
        ImsCallSessionListener listener;
        ImsCallProfile activeProfile;
        final boolean isEmergency;
        final int clir;
        final int callType;

        synchronized (mLock) {
            if (profile != null) {
                mCallProfile = profile;
                ensureVoiceMediaProfile(mCallProfile, ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB);
                mCallProfile.setCallExtra(ImsCallProfile.EXTRA_CALL_RAT_TYPE,
                        String.valueOf(ServiceState.RIL_RADIO_TECHNOLOGY_LTE));
            }
            mState = State.INITIATED;
            listener = mListener;
            activeProfile = mCallProfile;
            isEmergency = (mCallProfile.getServiceType() == ImsCallProfile.SERVICE_TYPE_EMERGENCY);
            clir = mCallProfile.getCallExtraInt(ImsCallProfile.EXTRA_OIR,
                    ImsCallProfile.OIR_DEFAULT);
            callType = mCallProfile.getCallType();
        }

        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId()
                + ": starting MO VoLTE call (emergency=" + isEmergency
                + ", callType=" + callType + ")");

        if (listener != null) {
            listener.callSessionInitiating(activeProfile);
        }

        int rc = mHalClient.dial(mSlotId, callee, clir, callType, isEmergency);
        if (rc < 0) {
            Log.w(TAG, "slot" + (mSlotId + 1) + ": HAL dial failed (rc=" + rc + ")");
            notifyFailedOrTerminated(ImsReasonInfo.CODE_LOCAL_CALL_CS_RETRY_REQUIRED, 0,
                    "HAL dial failed");
            return;
        }

        synchronized (mLock) {
            // Valid Shannon 333 CP call_id is 0-based uint8 (0..255); 256 means accepted/pending.
            if (rc >= 0 && rc <= 255 && mCallId < 0) {
                mCallId = rc;
            }
            if (mState == State.INITIATED) {
                mState = State.NEGOTIATING;
            }
        }
    }

    @Override
    public void accept(int callType, ImsStreamMediaProfile profile) {
        final int callId;
        synchronized (mLock) {
            callId = mCallId;
            if (profile != null) {
                mCallProfile.getMediaProfile().copyFrom(profile);
            }
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": accept(callType="
                + callType + ")");
        int rc = mHalClient.answer(mSlotId, callId, callType);
        if (rc < 0) {
            Log.w(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": HAL answer failed");
            notifyFailedOrTerminated(ImsReasonInfo.CODE_LOCAL_INTERNAL_ERROR, 0,
                    "HAL answer failed");
        }
    }

    @Override
    public void reject(int reason) {
        final int callId;
        synchronized (mLock) {
            callId = mCallId;
            mLocalTerminateRequested = true;
            mState = State.TERMINATING;
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": reject(reason=" + reason + ")");
        int rc = mHalClient.reject(mSlotId, callId, reason);
        if (rc < 0) {
            notifyFailedOrTerminated(ImsReasonInfo.CODE_USER_DECLINE, 0, "Rejected");
        }
    }

    @Override
    public void terminate(int reason) {
        final int callId;
        synchronized (mLock) {
            callId = mCallId;
            mLocalTerminateRequested = true;
            mState = State.TERMINATING;
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": terminate(reason="
                + reason + ")");
        int rc = mHalClient.hangup(mSlotId, callId, reason);
        if (rc < 0) {
            notifyFailedOrTerminated(ImsReasonInfo.CODE_USER_TERMINATED, 0, "Terminated");
        }
    }

    @Override
    public void hold(ImsStreamMediaProfile profile) {
        final int callId;
        final ImsCallSessionListener listener;
        synchronized (mLock) {
            callId = mCallId;
            listener = mListener;
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": hold");
        int rc = mHalClient.hold(mSlotId, callId);
        if (rc < 0 && listener != null) {
            listener.callSessionHoldFailed(new ImsReasonInfo(
                    ImsReasonInfo.CODE_LOCAL_INTERNAL_ERROR, 0, "Hold failed"));
        }
    }

    @Override
    public void resume(ImsStreamMediaProfile profile) {
        final int callId;
        final ImsCallSessionListener listener;
        synchronized (mLock) {
            callId = mCallId;
            listener = mListener;
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + callId + ": resume");
        int rc = mHalClient.resume(mSlotId, callId);
        if (rc < 0 && listener != null) {
            listener.callSessionResumeFailed(new ImsReasonInfo(
                    ImsReasonInfo.CODE_LOCAL_INTERNAL_ERROR, 0, "Resume failed"));
        }
    }

    @Override
    public void sendDtmf(char c, Message result) {
        final int callId = getHalCallId();
        mHalClient.sendDtmf(mSlotId, callId, String.valueOf(c));
        if (result != null) {
            result.sendToTarget();
        }
    }

    @Override
    public void startDtmf(char c) {
        mHalClient.startDtmf(mSlotId, getHalCallId(), String.valueOf(c));
    }

    @Override
    public void stopDtmf() {
        mHalClient.stopDtmf(mSlotId, getHalCallId());
    }

    /**
     * Applies an updated ImsCallInfo snapshot from the vendor HAL and emits the matching
     * ImsCallSessionListener state transitions.
     */
    public void updateFromHal(ImsCallInfo info) {
        if (info == null) {
            return;
        }
        ImsCallSessionListener listener;
        ImsCallProfile profileSnapshot;
        ImsStreamMediaProfile mediaSnapshot;

        boolean emitProgressing = false;
        boolean emitInitiated = false;
        boolean emitHeld = false;
        boolean emitResumed = false;
        boolean emitUpdated = false;
        boolean emitTerminated = false;
        int termCause = ImsReasonInfo.CODE_USER_TERMINATED_BY_REMOTE;
        int termSip = 0;
        String termMsg = "";

        synchronized (mLock) {
            if (mTerminatedNotified) {
                return;
            }
            if (info.callId >= 0) {
                mCallId = info.callId;
            }
            mIsMultiparty = info.isMultiparty;

            if (info.audioQuality > 0
                    && mCallProfile.getMediaProfile().getAudioQuality() != info.audioQuality) {
                ensureVoiceMediaProfile(mCallProfile, info.audioQuality);
                ensureVoiceMediaProfile(mLocalProfile, info.audioQuality);
                ensureVoiceMediaProfile(mRemoteProfile, info.audioQuality);
                if (mEstablishedNotified) {
                    emitUpdated = true;
                }
            }

            switch (info.state) {
                case ImsCallInfo.STATE_DIALING:
                    mState = State.NEGOTIATING;
                    break;
                case ImsCallInfo.STATE_ALERTING:
                    mState = State.ESTABLISHING;
                    if (!mProgressingNotified) {
                        mProgressingNotified = true;
                        emitProgressing = true;
                    }
                    break;
                case ImsCallInfo.STATE_INCOMING:
                case ImsCallInfo.STATE_WAITING:
                    mState = State.NEGOTIATING;
                    break;
                case ImsCallInfo.STATE_ACTIVE:
                    mState = State.ESTABLISHED;
                    setAudioDirection(mCallProfile, ImsStreamMediaProfile.DIRECTION_SEND_RECEIVE);
                    if (!mEstablishedNotified) {
                        mEstablishedNotified = true;
                        mHeld = false;
                        emitInitiated = true;
                    } else if (mHeld) {
                        mHeld = false;
                        emitResumed = true;
                    }
                    break;
                case ImsCallInfo.STATE_HOLDING:
                    mState = State.ESTABLISHED;
                    setAudioDirection(mCallProfile, ImsStreamMediaProfile.DIRECTION_SEND);
                    if (!mHeld) {
                        mHeld = true;
                        emitHeld = true;
                    }
                    break;
                case ImsCallInfo.STATE_DISCONNECTING:
                    mState = State.TERMINATING;
                    break;
                case ImsCallInfo.STATE_TERMINATED:
                    emitTerminated = true;
                    termCause = info.disconnectCause != 0
                            ? info.disconnectCause
                            : (mLocalTerminateRequested
                                    ? ImsReasonInfo.CODE_USER_TERMINATED
                                    : ImsReasonInfo.CODE_USER_TERMINATED_BY_REMOTE);
                    termSip = info.sipCode;
                    termMsg = info.disconnectMessage != null ? info.disconnectMessage : "";
                    break;
                default:
                    break;
            }

            listener = mListener;
            profileSnapshot = mCallProfile;
            mediaSnapshot = mCallProfile.getMediaProfile();
        }

        if (listener != null) {
            if (emitProgressing) {
                Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId() + ": PROGRESSING");
                listener.callSessionProgressing(mediaSnapshot);
            }
            if (emitInitiated) {
                Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId() + ": ESTABLISHED");
                listener.callSessionInitiated(profileSnapshot);
            }
            if (emitHeld) {
                Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId() + ": HELD");
                listener.callSessionHeld(profileSnapshot);
            }
            if (emitResumed) {
                Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId() + ": RESUMED");
                listener.callSessionResumed(profileSnapshot);
            }
            if (emitUpdated && !emitInitiated && !emitHeld && !emitResumed) {
                listener.callSessionUpdated(profileSnapshot);
            }
        }
        if (emitTerminated) {
            notifyFailedOrTerminated(termCause, termSip, termMsg);
        }
    }

    public void notifyRingbackTone(boolean playTone) {
        ImsCallSessionListener listener;
        ImsStreamMediaProfile media;
        synchronized (mLock) {
            if (mTerminatedNotified || mEstablishedNotified || mIsIncoming) {
                return;
            }
            listener = mListener;
            setAudioDirection(mCallProfile, playTone
                    ? ImsStreamMediaProfile.DIRECTION_RECEIVE
                    : ImsStreamMediaProfile.DIRECTION_SEND_RECEIVE);
            media = mCallProfile.getMediaProfile();
            if (!mProgressingNotified) {
                mProgressingNotified = true;
                mState = State.ESTABLISHING;
            }
        }
        if (listener != null) {
            listener.callSessionProgressing(media);
        }
    }

    public void updateAudioCodec(int audioQuality) {
        if (audioQuality <= 0) {
            return;
        }
        ImsCallSessionListener listener;
        ImsCallProfile profileSnapshot;
        synchronized (mLock) {
            if (mTerminatedNotified) {
                return;
            }
            if (mCallProfile.getMediaProfile().getAudioQuality() == audioQuality) {
                return;
            }
            ensureVoiceMediaProfile(mCallProfile, audioQuality);
            ensureVoiceMediaProfile(mLocalProfile, audioQuality);
            ensureVoiceMediaProfile(mRemoteProfile, audioQuality);
            listener = mListener;
            profileSnapshot = mCallProfile;
        }
        if (listener != null) {
            listener.callSessionUpdated(profileSnapshot);
        }
    }

    public void notifyFailedOrTerminated(int reasonCode, int sipCode, String message) {
        ImsCallSessionListener listener;
        boolean useInitiatedFailed;
        synchronized (mLock) {
            if (mTerminatedNotified) {
                return;
            }
            mTerminatedNotified = true;
            useInitiatedFailed = (!mIsIncoming && !mEstablishedNotified && !mLocalTerminateRequested);
            mState = State.TERMINATED;
            listener = mListener;
        }

        ImsReasonInfo reason = new ImsReasonInfo(reasonCode, sipCode,
                message != null ? message : "");
        Log.i(TAG, "slot" + (mSlotId + 1) + " call=" + getCallId()
                + ": ended (initFailed=" + useInitiatedFailed
                + ", code=" + reasonCode + ", sip=" + sipCode + ")");

        if (listener != null) {
            if (useInitiatedFailed) {
                listener.callSessionInitiatedFailed(reason);
            } else {
                listener.callSessionTerminated(reason);
            }
        }
        mSessionCallback.onSessionClosed(this);
    }

    public static void populateIncomingProfile(ImsCallProfile profile, ImsCallInfo info) {
        if (profile == null || info == null) {
            return;
        }
        if (info.number != null && !info.number.isEmpty()) {
            profile.setCallExtra(ImsCallProfile.EXTRA_OI, info.number);
        }
        profile.setCallExtraInt(ImsCallProfile.EXTRA_OIR,
                mapPresentationToOir(info.numberPresentation));
        if (info.name != null && !info.name.isEmpty()) {
            profile.setCallExtra(ImsCallProfile.EXTRA_CNA, info.name);
        }
        profile.setCallExtra(ImsCallProfile.EXTRA_CALL_RAT_TYPE,
                String.valueOf(ServiceState.RIL_RADIO_TECHNOLOGY_LTE));
        ensureVoiceMediaProfile(profile,
                info.audioQuality > 0
                        ? info.audioQuality
                        : ImsStreamMediaProfile.AUDIO_QUALITY_AMR_WB);
    }

    private static int mapPresentationToOir(int presentation) {
        switch (presentation) {
            case ImsCallInfo.PRESENTATION_ALLOWED:
                return ImsCallProfile.OIR_PRESENTATION_NOT_RESTRICTED;
            case ImsCallInfo.PRESENTATION_RESTRICTED:
                return ImsCallProfile.OIR_PRESENTATION_RESTRICTED;
            case ImsCallInfo.PRESENTATION_PAYPHONE:
                return ImsCallProfile.OIR_PRESENTATION_PAYPHONE;
            default:
                return ImsCallProfile.OIR_DEFAULT;
        }
    }

    private static void ensureVoiceMediaProfile(ImsCallProfile profile, int audioQuality) {
        profile.getMediaProfile().copyFrom(new ImsStreamMediaProfile(
                audioQuality,
                ImsStreamMediaProfile.DIRECTION_SEND_RECEIVE,
                0 /* videoQuality */,
                ImsStreamMediaProfile.DIRECTION_INACTIVE));
    }

    private static void setAudioDirection(ImsCallProfile profile, int direction) {
        ImsStreamMediaProfile cur = profile.getMediaProfile();
        cur.copyFrom(new ImsStreamMediaProfile(
                cur.getAudioQuality(),
                direction,
                cur.getVideoQuality(),
                cur.getVideoDirection()));
    }
}
