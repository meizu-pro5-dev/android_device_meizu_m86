/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts.mback;

import android.content.BroadcastReceiver;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.database.ContentObserver;
import android.media.AudioManager;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.UserHandle;
import android.os.Vibrator;
import android.provider.Settings;
import android.util.Log;
import android.view.KeyEvent;

import com.android.internal.os.DeviceKeyHandler;

import lineageos.providers.LineageSettings;

/**
 * Meizu PRO 5 (m86) mBack DeviceKeyHandler loaded by PhoneWindowManager.
 *
 * Responsibilities:
 *   1. Synchronize mechanical physical Home press (gpio-keys scancode 125) with
 *      LineageOS FORCE_SHOW_NAVBAR: when on-screen navbar / Gesture mode is enabled,
 *      suppress interactive Home presses (unless user opts in via M86Parts) while
 *      preserving screen-off Home wake and fingerprint unlock.
 *   2. Guard against accidental capacitive mBack Back (uinput-fpc scancode 158)
 *      triggered when lifting a finger after pressing or long-pressing the physical
 *      Home dome switch (400 ms cooldown window, matching Meizu M6 Note m1721).
 *   3. Deliver crisp TI DRV2605 linear motor haptic feedback and optional touch
 *      sound on deliberate mBack light-touch Back events, deduplicated across
 *      interceptKeyBeforeQueueing / interceptKeyBeforeDispatching.
 *
 * All settings are cached via ContentObserver so handleKeyEvent() performs zero
 * blocking IPC on the real-time InputDispatcher thread.
 */
public class KeyHandler implements DeviceKeyHandler {
    private static final String TAG = "M86MBackKeyHandler";

    // Meizu PRO 5 scancodes (gpio-keys.kl: KEY_LEFTMETA=125->HOME, uinput-fpc.kl: KEY_BACK=158->BACK)
    private static final int SCANCODE_HOME = 125;
    private static final int SCANCODE_MBACK = 158;

    // Suppress stray capacitive Back events immediately after releasing the physical Home dome.
    private static final long POST_HOME_BACK_GUARD_MS = 400L;

    private final Context mContext;
    private final PowerManager mPowerManager;
    private final Vibrator mVibrator;
    private final AudioManager mAudioManager;

    private volatile boolean mUserSetupComplete;
    private volatile boolean mForceShowNavbar;
    private volatile boolean mKeepHomeWithNavbar;
    private volatile int mHapticStrength = MBackSettings.DEFAULT_HAPTIC_STRENGTH;
    private volatile boolean mTouchSoundEnabled;

    // Key state tracked on the InputReader/InputDispatcher thread (synchronized for safety).
    private final Object mKeyLock = new Object();
    private boolean mHomePressed;
    private boolean mHomeDownSuppressed;
    private boolean mLastHomeUpSuppressed;
    private int mLastHomeAction = -1;
    private long mLastHomeEventTime = -1L;
    private long mLastHomeUpTimeMs = -POST_HOME_BACK_GUARD_MS;

    private boolean mBackDownSuppressed;
    private boolean mLastBackUpSuppressed;
    private int mLastBackAction = -1;
    private long mLastBackEventTime = -1L;

    public KeyHandler(Context context) {
        mContext = context;
        mPowerManager = context.getSystemService(PowerManager.class);
        mVibrator = context.getSystemService(Vibrator.class);
        mAudioManager = context.getSystemService(AudioManager.class);

        final Handler handler = new Handler(Looper.getMainLooper());
        final ContentObserver observer = new ContentObserver(handler) {
            @Override
            public void onChange(boolean selfChange) {
                refreshSettings();
            }
        };

        final ContentResolver resolver = context.getContentResolver();
        resolver.registerContentObserver(
                LineageSettings.System.getUriFor(LineageSettings.System.FORCE_SHOW_NAVBAR),
                false, observer, UserHandle.USER_ALL);
        resolver.registerContentObserver(
                Settings.Secure.getUriFor(MBackSettings.KEY_HAPTIC_STRENGTH),
                false, observer, UserHandle.USER_ALL);
        resolver.registerContentObserver(
                Settings.Secure.getUriFor(MBackSettings.KEY_TOUCH_SOUND),
                false, observer, UserHandle.USER_ALL);
        resolver.registerContentObserver(
                Settings.Secure.getUriFor(MBackSettings.KEY_KEEP_HOME_WITH_NAVBAR),
                false, observer, UserHandle.USER_ALL);
        resolver.registerContentObserver(
                Settings.Secure.getUriFor(Settings.Secure.USER_SETUP_COMPLETE),
                false, observer, UserHandle.USER_ALL);

        final IntentFilter userFilter = new IntentFilter(Intent.ACTION_USER_SWITCHED);
        context.registerReceiverAsUser(new BroadcastReceiver() {
            @Override
            public void onReceive(Context ctx, Intent intent) {
                refreshSettings();
            }
        }, UserHandle.ALL, userFilter, null, handler);

        refreshSettings();
        Log.i(TAG, "Initialized Meizu PRO 5 mBack KeyHandler (forceNavbar=" + mForceShowNavbar
                + ", haptic=" + mHapticStrength + ")");
    }

    private void refreshSettings() {
        final ContentResolver resolver = mContext.getContentResolver();
        mUserSetupComplete = Settings.Secure.getIntForUser(
                resolver, Settings.Secure.USER_SETUP_COMPLETE, 0, UserHandle.USER_CURRENT) != 0;
        mForceShowNavbar = LineageSettings.System.getIntForUser(
                resolver, LineageSettings.System.FORCE_SHOW_NAVBAR, 1, UserHandle.USER_CURRENT) != 0;
        mKeepHomeWithNavbar = Settings.Secure.getIntForUser(
                resolver, MBackSettings.KEY_KEEP_HOME_WITH_NAVBAR, 0, UserHandle.USER_CURRENT) != 0;
        mHapticStrength = Settings.Secure.getIntForUser(
                resolver, MBackSettings.KEY_HAPTIC_STRENGTH,
                MBackSettings.DEFAULT_HAPTIC_STRENGTH, UserHandle.USER_CURRENT);
        mTouchSoundEnabled = Settings.Secure.getIntForUser(
                resolver, MBackSettings.KEY_TOUCH_SOUND, 0, UserHandle.USER_CURRENT) != 0;
    }

    @Override
    public KeyEvent handleKeyEvent(KeyEvent event) {
        if (event == null || !mUserSetupComplete) {
            return event;
        }

        final int scanCode = event.getScanCode();
        final int keyCode = event.getKeyCode();
        final int action = event.getAction();
        final long eventTime = event.getEventTime();

        if (scanCode == SCANCODE_HOME && keyCode == KeyEvent.KEYCODE_HOME) {
            return handlePhysicalHome(event, action, eventTime);
        }

        if (scanCode == SCANCODE_MBACK && keyCode == KeyEvent.KEYCODE_BACK) {
            return handleCapacitiveBack(event, action, eventTime);
        }

        return event;
    }

    private KeyEvent handlePhysicalHome(KeyEvent event, int action, long eventTime) {
        synchronized (mKeyLock) {
            if (action == KeyEvent.ACTION_DOWN) {
                if (event.getRepeatCount() == 0
                        && !(mLastHomeAction == KeyEvent.ACTION_DOWN
                                && mLastHomeEventTime == eventTime)) {
                    mLastHomeAction = KeyEvent.ACTION_DOWN;
                    mLastHomeEventTime = eventTime;
                    mHomePressed = true;
                    final boolean interactive =
                            mPowerManager != null && mPowerManager.isInteractive();
                    // Only suppress interactive presses; screen-off wake remains intact.
                    mHomeDownSuppressed = interactive && mForceShowNavbar && !mKeepHomeWithNavbar;
                }
                return mHomeDownSuppressed ? null : event;
            }

            if (action == KeyEvent.ACTION_UP) {
                if (!(mLastHomeAction == KeyEvent.ACTION_UP && mLastHomeEventTime == eventTime)) {
                    mLastHomeAction = KeyEvent.ACTION_UP;
                    mLastHomeEventTime = eventTime;
                    mHomePressed = false;
                    mLastHomeUpTimeMs = eventTime;
                    mLastHomeUpSuppressed = mHomeDownSuppressed;
                    mHomeDownSuppressed = false;
                }
                return mLastHomeUpSuppressed ? null : event;
            }
        }
        return event;
    }

    private KeyEvent handleCapacitiveBack(KeyEvent event, int action, long eventTime) {
        boolean triggerFeedback = false;
        boolean suppress = false;

        synchronized (mKeyLock) {
            if (action == KeyEvent.ACTION_DOWN) {
                if (!(mLastBackAction == KeyEvent.ACTION_DOWN
                        && mLastBackEventTime == eventTime)) {
                    mLastBackAction = KeyEvent.ACTION_DOWN;
                    mLastBackEventTime = eventTime;

                    final boolean interactive =
                            mPowerManager == null || mPowerManager.isInteractive();
                    final long sinceHomeUp = eventTime - mLastHomeUpTimeMs;
                    final boolean inPostHomeGuard =
                            sinceHomeUp >= 0 && sinceHomeUp < POST_HOME_BACK_GUARD_MS;

                    mBackDownSuppressed = !interactive || mForceShowNavbar
                            || mHomePressed || inPostHomeGuard;
                    triggerFeedback = !mBackDownSuppressed;
                }
                suppress = mBackDownSuppressed;
            } else if (action == KeyEvent.ACTION_UP) {
                if (!(mLastBackAction == KeyEvent.ACTION_UP
                        && mLastBackEventTime == eventTime)) {
                    mLastBackAction = KeyEvent.ACTION_UP;
                    mLastBackEventTime = eventTime;
                    mLastBackUpSuppressed = mBackDownSuppressed;
                    mBackDownSuppressed = false;
                }
                suppress = mLastBackUpSuppressed;
            }
        }

        if (triggerFeedback) {
            performBackFeedback();
        }
        return suppress ? null : event;
    }

    private void performBackFeedback() {
        MBackSettings.vibrate(mVibrator, mHapticStrength);
        if (mTouchSoundEnabled && mAudioManager != null
                && mAudioManager.getRingerModeInternal() == AudioManager.RINGER_MODE_NORMAL) {
            mAudioManager.playSoundEffect(AudioManager.FX_KEY_CLICK);
        }
    }
}
