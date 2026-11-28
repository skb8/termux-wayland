package io.github.skb8.termuxwayland;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.SharedPreferences;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.PopupMenu;
import android.widget.PopupWindow;
import android.widget.SeekBar;
import android.widget.TextView;

public final class MainActivity extends Activity implements Bridge.Listener {
    private static final int BACKGROUND = Color.rgb(16, 23, 26);
    private static final int PANEL = Color.rgb(29, 42, 45);
    private static final int FOREGROUND = Color.rgb(237, 247, 245);
    private static final int SECONDARY = Color.rgb(166, 186, 184);
    private static final String DESKTOP_SCALE = "desktop_scale";
    private static final String SHOW_CURSOR = "show_cursor";
    private static final int ACCENT = Color.rgb(164, 235, 203);

    private DesktopView desktop;
    private Bridge connection;
    private EditText code;
    private Button connect, ctrl, alt, resetPairing;
    private TextView status;
    private View setup, session;
    private boolean trackpad;
    private boolean immersive;
    private SharedPreferences pairingPreferences;
    private AlertDialog pairingDialog;
    private PopupWindow scalePopup;
    private SessionReceiver.Offer lastOffer, activeOffer;
    private boolean started;
    private final Runnable requestAnnouncement = () -> {
        if (started && connection == null && pairingDialog == null) {
            SessionReceiver.requestAnnouncement();
        }
    };
    private final SharedPreferences.OnSharedPreferenceChangeListener offerListener = (preferences, key) -> {
        if (SessionReceiver.OFFER.equals(key)) {
            connectPendingSession();
        }
    };

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        pairingPreferences = SessionReceiver.preferences(this);
        getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        var root = new FrameLayout(this);
        root.setBackgroundColor(BACKGROUND);
        setup = createSetup();
        session = createSession();
        session.setVisibility(View.GONE);
        root.addView(setup, new FrameLayout.LayoutParams(-1, -1));
        root.addView(session, new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);

        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            root.setOnApplyWindowInsetsListener((view, insets) -> {
                var safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout() |
                                            WindowInsets.Type.ime());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
                return insets;
            });
            root.requestApplyInsets();
        }
    }

    private View createSetup() {
        var container = new android.widget.ScrollView(this);
        container.setFillViewport(true);
        var centered = new FrameLayout(this);
        container.addView(centered);
        var form = new LinearLayout(this);
        form.setPadding(dp(24), dp(24), dp(24), dp(24));
        form.setOrientation(LinearLayout.VERTICAL);
        centered.addView(form, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));

        var title = label(R.string.app_name, 30, FOREGROUND);
        title.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        form.addView(title);
        var instructions = label(R.string.setup, 16, SECONDARY);
        addWithTop(form, instructions, 12);

        var manual = new LinearLayout(this);
        manual.setOrientation(LinearLayout.VERTICAL);
        manual.setVisibility(View.GONE);
        var manualButton = button(getString(R.string.manual_connect), view -> {
            manual.setVisibility(manual.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE);
        });
        addWithTop(form, manualButton, 18);
        form.addView(manual);

        code = new EditText(this);
        code.setSingleLine();
        code.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS |
                          InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        code.setImeOptions(EditorInfo.IME_ACTION_GO | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
        code.setSaveEnabled(false);
        code.setTextColor(FOREGROUND);
        code.setHintTextColor(SECONDARY);
        code.setHint(R.string.session_hint);
        code.setTextSize(16);
        code.setPadding(dp(14), dp(12), dp(14), dp(12));
        code.setBackground(panel(PANEL));
        code.setOnEditorActionListener((view, action, event) -> {
            if (action != EditorInfo.IME_ACTION_GO) {
                return false;
            }
            openManualConnection();
            return true;
        });
        addWithTop(manual, code, 12);

        connect = button(getString(R.string.connect), view -> openManualConnection());
        connect.setBackground(panel(ACCENT));
        connect.setTextColor(BACKGROUND);
        addWithTop(manual, connect, 12);

        resetPairing = button(getString(R.string.reset_pairing), view -> {
            SessionReceiver.Offer.clear(pairingPreferences.edit().remove(SessionReceiver.TRUSTED_KEY));
            lastOffer = null;
            resetPairing.setVisibility(View.GONE);
        });
        addWithTop(form, resetPairing, 12);

        status = label(0, 14, SECONDARY);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        status.setVisibility(View.GONE);
        addWithTop(form, status, 12);
        form.setFocusableInTouchMode(true);
        form.requestFocus();
        return container;
    }

    private View createSession() {
        var layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);

        desktop = new DesktopView(this);
        SharedPreferences displaySettings = getPreferences(MODE_PRIVATE);
        desktop.setDesktopScale(displaySettings.getInt(DESKTOP_SCALE, DesktopView.DEFAULT_SCALE));
        desktop.setShowCursor(displaySettings.getBoolean(SHOW_CURSOR, true));
        layout.addView(desktop, new LinearLayout.LayoutParams(-1, 0, 1));

        var keyBar = new LinearLayout(this);
        keyBar.setOrientation(LinearLayout.VERTICAL);
        keyBar.setBackgroundColor(PANEL);
        var divider = new View(this);
        divider.setBackgroundColor(0xff405154);
        keyBar.addView(divider, new LinearLayout.LayoutParams(-1, dp(1)));

        var top = keyRow(keyBar);
        addKey(top, extraKey("ESC", Keyboard.ESCAPE));
        addKey(top, extraKey("/", Keyboard.SLASH));
        addKey(top, extraKey("-", Keyboard.MINUS));
        addKey(top, extraKey("HOME", Keyboard.HOME));
        addKey(top, extraKey("↑", Keyboard.UP));
        addKey(top, extraKey("END", Keyboard.END));
        addKey(top, extraKey("PGUP", Keyboard.PAGE_UP));
        var keyboard = keyButton("⌨", view -> toggleKeyboard());
        keyboard.setContentDescription(getString(R.string.keyboard));
        addKey(top, keyboard);

        var bottom = keyRow(keyBar);
        addKey(bottom, extraKey("TAB", Keyboard.TAB));
        ctrl = modifier("CTRL", Keyboard.CTRL);
        alt = modifier("ALT", Keyboard.ALT);
        addKey(bottom, ctrl);
        addKey(bottom, alt);
        addKey(bottom, extraKey("←", Keyboard.LEFT));
        addKey(bottom, extraKey("↓", Keyboard.DOWN));
        addKey(bottom, extraKey("→", Keyboard.RIGHT));
        addKey(bottom, extraKey("PGDN", Keyboard.PAGE_DOWN));
        var options = keyButton("⋮", this::showSessionOptions);
        options.setContentDescription(getString(R.string.session_options));
        addKey(bottom, options);

        layout.addView(keyBar);
        return layout;
    }

    private LinearLayout keyRow(LinearLayout bar) {
        var row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        bar.addView(row, new LinearLayout.LayoutParams(-1, dp(32)));
        return row;
    }

    private void addKey(LinearLayout row, Button key) {
        row.addView(key, new LinearLayout.LayoutParams(0, -1, 1));
    }

    private Button extraKey(String name, int key) {
        return keyButton(name, view -> {
            desktop.tapKey(key);
            desktop.requestFocus();
        });
    }

    private Button modifier(String name, int key) {
        return keyButton(name, view -> {
            boolean selected = !view.isSelected();
            view.setSelected(selected);
            desktop.sendKey(key, selected);
            desktop.requestFocus();
        });
    }

    private Button keyButton(String name, View.OnClickListener click) {
        var key = new Button(this);
        key.setText(name);
        key.setAllCaps(false);
        key.setSingleLine(true);
        key.setLetterSpacing(0);
        key.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        key.setAutoSizeTextTypeUniformWithConfiguration(8, 12, 1, TypedValue.COMPLEX_UNIT_SP);
        key.setMinWidth(0);
        key.setMinimumWidth(0);
        key.setMinHeight(0);
        key.setMinimumHeight(0);
        key.setPadding(0, 0, 0, 0);

        int[] selected = {android.R.attr.state_selected};
        key.setTextColor(new ColorStateList(new int[][] {selected, new int[0]},
                                            new int[] {ACCENT, FOREGROUND}));
        var background = new StateListDrawable();
        background.addState(selected, new ColorDrawable(0xff314b47));
        background.addState(new int[0], new ColorDrawable(Color.TRANSPARENT));
        key.setBackground(new RippleDrawable(ColorStateList.valueOf(0x44a4ebcb), background,
                                             new ColorDrawable(Color.WHITE)));
        key.setBackgroundTintList(null);
        key.setOnClickListener(click);
        return key;
    }

    @SuppressWarnings("deprecation")
    private void toggleKeyboard() {
        desktop.requestFocus();
        var keyboard = getSystemService(InputMethodManager.class);
        if (Build.VERSION.SDK_INT < 30) {
            keyboard.toggleSoftInputFromWindow(desktop.getWindowToken(), InputMethodManager.SHOW_IMPLICIT, 0);
        } else if (desktop.getRootWindowInsets() != null &&
                   desktop.getRootWindowInsets().isVisible(WindowInsets.Type.ime())) {
            keyboard.hideSoftInputFromWindow(desktop.getWindowToken(), 0);
        } else {
            keyboard.showSoftInput(desktop, InputMethodManager.SHOW_IMPLICIT);
        }
    }

    private void showSessionOptions(View anchor) {
        var menu = new PopupMenu(this, anchor);
        var inputMode = menu.getMenu().add(trackpad ? R.string.direct_touch : R.string.trackpad);
        inputMode.setOnMenuItemClickListener(item -> {
            trackpad = !trackpad;
            desktop.setTrackpad(trackpad);
            desktop.requestFocus();
            return true;
        });
        var fullscreen = menu.getMenu().add(immersive ? R.string.exit_fullscreen : R.string.fullscreen);
        fullscreen.setOnMenuItemClickListener(item -> {
            setFullscreenMode(!immersive);
            return true;
        });
        menu.getMenu().add(R.string.desktop_scale).setOnMenuItemClickListener(item -> {
            anchor.post(this::showScalePopup);
            return true;
        });
        menu.getMenu().add(R.string.show_cursor).setCheckable(true).setChecked(desktop.showsCursor())
                .setOnMenuItemClickListener(item -> {
                    boolean enabled = !desktop.showsCursor();
                    desktop.setShowCursor(enabled);
                    getPreferences(MODE_PRIVATE).edit().putBoolean(SHOW_CURSOR, enabled).apply();
                    return true;
                });
        menu.getMenu().add(R.string.disconnect).setOnMenuItemClickListener(item -> {
            disconnectSession();
            return true;
        });
        menu.show();
    }

    private void showScalePopup() {
        if (scalePopup != null || connection == null || session.getVisibility() != View.VISIBLE) {
            return;
        }

        var content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(12), dp(8), dp(12), dp(8));
        content.setBackground(panel(0xb81d2a2d));

        int maximum = desktop.maxDesktopScale();
        int initial = Math.min(desktop.desktopScale(), maximum);
        var value = label(0, 14, FOREGROUND);
        value.setText(getString(R.string.desktop_scale_value, initial));
        content.addView(value);

        var slider = new SeekBar(this);
        slider.setContentDescription(getString(R.string.desktop_scale));
        slider.setMin(DesktopView.DEFAULT_SCALE);
        slider.setMax(maximum);
        slider.setProgress(initial);
        slider.setEnabled(maximum > DesktopView.DEFAULT_SCALE);
        content.addView(slider, new LinearLayout.LayoutParams(-1, dp(40)));

        scalePopup = new PopupWindow(content, Math.min(dp(320), session.getWidth() - dp(16)), -2, true);
        scalePopup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        scalePopup.setOutsideTouchable(true);
        scalePopup.setInputMethodMode(PopupWindow.INPUT_METHOD_NOT_NEEDED);
        scalePopup.setElevation(dp(4));

        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar view, int percentage, boolean fromUser) {
                value.setText(getString(R.string.desktop_scale_value, percentage));
                if (fromUser) {
                    desktop.setDesktopScale(percentage);
                }
            }

            @Override
            public void onStartTrackingTouch(SeekBar view) {}

            @Override
            public void onStopTrackingTouch(SeekBar view) {
                desktop.finishScaleChange();
            }
        });
        scalePopup.setOnDismissListener(() -> {
            scalePopup = null;
            desktop.finishScaleChange();
            getPreferences(MODE_PRIVATE).edit().putInt(DESKTOP_SCALE, desktop.desktopScale()).apply();
        });
        int[] origin = new int[2];
        desktop.getLocationInWindow(origin);
        scalePopup.showAtLocation(session, Gravity.TOP | Gravity.CENTER_HORIZONTAL, 0, origin[1] + dp(12));
    }

    private Button button(String name, View.OnClickListener click) {
        var button = new Button(this);
        button.setAllCaps(false);
        button.setText(name);
        button.setTextSize(14);
        button.setTextColor(FOREGROUND);
        button.setMinWidth(dp(48));
        button.setMinimumWidth(dp(48));
        button.setMinHeight(dp(48));
        button.setPadding(dp(10), 0, dp(10), 0);
        button.setBackground(panel(PANEL));
        button.setOnClickListener(click);
        return button;
    }

    private TextView label(int resource, int size, int color) {
        var label = new TextView(this);
        if (resource != 0) {
            label.setText(resource);
        }
        label.setTextSize(size);
        label.setTextColor(color);
        return label;
    }

    private void addWithTop(LinearLayout parent, View child, int margin) {
        var params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(margin);
        parent.addView(child, params);
    }

    private GradientDrawable panel(int color) {
        var shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(8));
        return shape;
    }

    private int dp(float value) {
        return Math.round(getResources().getDisplayMetrics().density * value);
    }

    @Override
    protected void onStart() {
        super.onStart();
        started = true;
        if (connection == null) {
            lastOffer = null;
        }
        pairingPreferences.registerOnSharedPreferenceChangeListener(offerListener);
        connectPendingSession();
        requestAnnouncement.run();
        setup.postDelayed(requestAnnouncement, 1400);
    }

    @Override
    protected void onStop() {
        started = false;
        setup.removeCallbacks(requestAnnouncement);
        if (scalePopup != null) {
            scalePopup.dismiss();
        }
        pairingPreferences.unregisterOnSharedPreferenceChangeListener(offerListener);
        if (pairingDialog != null) {
            pairingDialog.dismiss();
        }
        super.onStop();
    }

    private void connectPendingSession() {
        String trusted = pairingPreferences.getString(SessionReceiver.TRUSTED_KEY, null);
        resetPairing.setVisibility(trusted == null ? View.GONE : View.VISIBLE);
        if (!started || connection != null || pairingDialog != null) {
            return;
        }

        SessionReceiver.Offer offer = SessionReceiver.Offer.read(pairingPreferences);
        if (offer == null || offer.equals(lastOffer)) {
            return;
        }
        if (trusted != null) {
            if (trusted.equals(offer.pairing())) {
                openOfferedConnection(offer);
            }
            return;
        }

        pairingDialog = new AlertDialog.Builder(this)
            .setTitle(R.string.pair_title)
            .setMessage(R.string.pair_message)
            .setPositiveButton(R.string.connect, (dialog, button) -> {
                if (offer.equals(SessionReceiver.Offer.read(pairingPreferences))) {
                    openOfferedConnection(offer);
                }
            })
            .setNegativeButton(android.R.string.cancel, (dialog, button) -> {
                if (offer.equals(SessionReceiver.Offer.read(pairingPreferences))) {
                    SessionReceiver.Offer.clear(pairingPreferences.edit());
                }
            })
            .create();
        pairingDialog.setOnDismissListener(dialog -> {
            pairingDialog = null;
            if (!offer.equals(SessionReceiver.Offer.read(pairingPreferences))) {
                connectPendingSession();
            }
        });
        pairingDialog.show();
    }

    private void openOfferedConnection(SessionReceiver.Offer offer) {
        lastOffer = offer;
        openConnection(Bridge.Endpoint.parse(offer.endpoint()), offer);
    }

    private void openManualConnection() {
        try {
            openConnection(Bridge.Endpoint.parse(code.getText().toString()), null);
        } catch (IllegalArgumentException invalid) {
            code.setError(getString(R.string.invalid_code));
        }
    }

    private void openConnection(Bridge.Endpoint endpoint, SessionReceiver.Offer offer) {
        if (connection != null) {
            return;
        }

        getSystemService(InputMethodManager.class).hideSoftInputFromWindow(code.getWindowToken(), 0);
        status.setText(R.string.connecting);
        status.setVisibility(View.VISIBLE);
        connect.setEnabled(false);
        activeOffer = offer;
        connection = new Bridge(endpoint, offer == null ? null : offer.proof(), this);
        desktop.connect(connection);
        connection.start();
    }

    @Override
    public void onFrame(Bridge source, Bridge.Frame frame) {
        if (source != connection) {
            return;
        }
        if (session.getVisibility() != View.VISIBLE) {
            if (activeOffer != null) {
                pairingPreferences.edit().putString(SessionReceiver.TRUSTED_KEY, activeOffer.pairing()).apply();
            }
            setup.setVisibility(View.GONE);
            session.setVisibility(View.VISIBLE);
            desktop.requestFocus();
        }
        desktop.showFrame(frame);
    }

    @Override
    public void onCursor(Bridge source, Bridge.Cursor cursor) {
        if (source == connection) {
            desktop.showCursor(cursor);
        }
    }

    @Override
    public void onOutputLimits(Bridge source, Bridge.OutputLimits limits) {
        if (source == connection) {
            desktop.setOutputLimits(limits);
        }
    }

    @Override
    public void onFailure(Bridge source) {
        if (source == connection) {
            boolean automatic = activeOffer != null;
            closeConnection(R.string.connection_failed);
            connectPendingSession();
            if (automatic) {
                requestAnnouncement.run();
            }
        }
    }

    private void disconnectSession() {
        if (activeOffer != null && activeOffer.equals(SessionReceiver.Offer.read(pairingPreferences))) {
            SessionReceiver.Offer.clear(pairingPreferences.edit());
        }
        closeConnection(0);
    }

    private void closeConnection(int message) {
        if (connection != null) {
            getSystemService(InputMethodManager.class).hideSoftInputFromWindow(desktop.getWindowToken(), 0);
            connection.close();
            connection = null;
        }
        activeOffer = null;
        if (scalePopup != null) {
            scalePopup.dismiss();
        }
        setFullscreenMode(false);
        desktop.connect(null);
        session.setVisibility(View.GONE);
        setup.setVisibility(View.VISIBLE);
        resetModifiers();
        connect.setEnabled(true);
        resetPairing.setVisibility(pairingPreferences.contains(SessionReceiver.TRUSTED_KEY) ?
                                   View.VISIBLE : View.GONE);
        status.setVisibility(message == 0 ? View.GONE : View.VISIBLE);
        if (message != 0) {
            status.setText(message);
        }
    }

    private void resetModifiers() {
        ctrl.setSelected(false);
        alt.setSelected(false);
    }

    @SuppressWarnings("deprecation")
    private void setFullscreenMode(boolean enabled) {
        immersive = enabled;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                if (enabled) {
                    controller.hide(WindowInsets.Type.systemBars());
                } else {
                    controller.show(WindowInsets.Type.systemBars());
                }
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(enabled ?
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN |
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION : 0);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (!focus && connection != null) {
            desktop.resetInput();
            resetModifiers();
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (immersive) {
            setFullscreenMode(false);
        } else if (connection != null) {
            disconnectSession();
        } else {
            super.onBackPressed();
        }
    }

    @Override
    protected void onDestroy() {
        if (connection != null) {
            connection.close();
        }
        super.onDestroy();
    }
}
