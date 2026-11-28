package io.github.skb8.termuxwayland;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;

public final class SessionReceiver extends BroadcastReceiver {
    static final String OFFER = "offer";
    private static final String PROOF = "proof";
    private static final String OFFER_KEY = "offer_key";
    static final String TRUSTED_KEY = "trusted_key";

    private static final String ACTION = "io.github.skb8.termuxwayland.SESSION_AVAILABLE";

    static SharedPreferences preferences(Context context) {
        return context.getSharedPreferences("termux_session", Context.MODE_PRIVATE);
    }

    record Offer(String endpoint, String pairing, String proof) {
        static Offer read(SharedPreferences preferences) {
            String endpoint = preferences.getString(OFFER, null);
            if (endpoint == null) {
                return null;
            }
            return new Offer(endpoint, preferences.getString(OFFER_KEY, null),
                             preferences.getString(PROOF, null));
        }

        static void clear(SharedPreferences.Editor editor) {
            editor.remove(OFFER).remove(OFFER_KEY).remove(PROOF).apply();
        }
    }

    private static boolean isToken(String value) {
        return value != null && value.length() == 32 && value.matches("[0-9a-f]{32}");
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (!ACTION.equals(intent.getAction())) {
            return;
        }
        String endpoint = intent.getStringExtra("endpoint");
        String pairing = intent.getStringExtra("pairing");
        String proof = intent.getStringExtra("proof");
        if (endpoint == null || endpoint.length() > 38 ||
            !isToken(pairing) || !isToken(proof)) {
            return;
        }
        try {
            Bridge.Endpoint.parse(endpoint);
        } catch (IllegalArgumentException unused) {
            return;
        }

        SharedPreferences preferences = preferences(context);
        String trusted = preferences.getString(TRUSTED_KEY, null);
        if (trusted == null || trusted.equals(pairing)) {
            preferences.edit().putString(OFFER_KEY, pairing).putString(PROOF, proof)
                       .putString(OFFER, endpoint).apply();
        }
    }
}
