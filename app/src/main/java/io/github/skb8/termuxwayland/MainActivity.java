package io.github.skb8.termuxwayland;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.TextView;

public final class MainActivity extends Activity implements Bridge.Listener {
    private static final int BACKGROUND = Color.rgb(16, 23, 26);
    private static final int PANEL = Color.rgb(29, 42, 45);
    private static final int FOREGROUND = Color.rgb(237, 247, 245);
    private static final int SECONDARY = Color.rgb(166, 186, 184);
    private static final int ACCENT = Color.rgb(164, 235, 203);

    private DesktopView desktop;
    private Bridge connection;
    private EditText code;
    private Button connect, mode, fullscreen, ctrl, alt;
    private TextView status;
    private View setup, session;
    private boolean trackpad;
    private boolean immersive;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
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
            openConnection();
            return true;
        });
        addWithTop(form, code, 22);

        connect = button(getString(R.string.connect), view -> openConnection());
        connect.setBackground(panel(ACCENT));
        connect.setTextColor(BACKGROUND);
        addWithTop(form, connect, 12);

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

        var controls = toolbar();
        mode = button(getString(R.string.direct_touch), view -> {
            trackpad = !trackpad;
            desktop.setTrackpad(trackpad);
            mode.setText(trackpad ? R.string.trackpad : R.string.direct_touch);
            desktop.requestFocus();
        });
        fullscreen = button(getString(R.string.fullscreen), view -> setFullscreenMode(!immersive));
        addButton(controls, mode);
        addButton(controls, button(getString(R.string.keyboard), view -> {
            desktop.requestFocus();
            InputMethodManager keyboard = getSystemService(InputMethodManager.class);
            if (Build.VERSION.SDK_INT >= 30 && desktop.getRootWindowInsets() != null &&
                    desktop.getRootWindowInsets().isVisible(WindowInsets.Type.ime())) {
                keyboard.hideSoftInputFromWindow(desktop.getWindowToken(), 0);
            } else {
                keyboard.showSoftInput(desktop, InputMethodManager.SHOW_IMPLICIT);
            }
        }));
        addButton(controls, fullscreen);
        addButton(controls, button(getString(R.string.disconnect), view -> closeConnection(0)));
        layout.addView(scroller(controls));

        desktop = new DesktopView(this);
        layout.addView(desktop, new LinearLayout.LayoutParams(-1, 0, 1));

        var keys = toolbar();
        addButton(keys, extraKey("Esc", Keyboard.ESCAPE));
        addButton(keys, extraKey("Tab", Keyboard.TAB));
        ctrl = modifier("Ctrl", Keyboard.CTRL);
        alt = modifier("Alt", Keyboard.ALT);
        addButton(keys, ctrl);
        addButton(keys, alt);
        addButton(keys, extraKey("←", Keyboard.LEFT));
        addButton(keys, extraKey("↑", Keyboard.UP));
        addButton(keys, extraKey("↓", Keyboard.DOWN));
        addButton(keys, extraKey("→", Keyboard.RIGHT));
        layout.addView(scroller(keys));
        return layout;
    }

    private LinearLayout toolbar() {
        var bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(6), dp(4), dp(6), dp(4));
        bar.setBackgroundColor(BACKGROUND);
        return bar;
    }

    private View scroller(LinearLayout bar) {
        var scroll = new HorizontalScrollView(this);
        scroll.setHorizontalScrollBarEnabled(false);
        scroll.setFillViewport(true);
        scroll.addView(bar);
        return scroll;
    }

    private void addButton(LinearLayout row, Button button) {
        var params = new LinearLayout.LayoutParams(-2, dp(48));
        params.setMargins(dp(3), 0, dp(3), 0);
        row.addView(button, params);
    }

    private Button extraKey(String name, int key) {
        return button(name, view -> {
            desktop.tapKey(key);
            desktop.requestFocus();
        });
    }

    private Button modifier(String name, int key) {
        return button(name, view -> {
            boolean selected = !view.isSelected();
            view.setSelected(selected);
            ((Button) view).setTextColor(selected ? ACCENT : FOREGROUND);
            desktop.sendKey(key, selected);
            desktop.requestFocus();
        });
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

    private void openConnection() {
        if (connection != null) {
            return;
        }
        Bridge.Endpoint endpoint;
        try {
            endpoint = Bridge.Endpoint.parse(code.getText().toString());
        } catch (IllegalArgumentException invalid) {
            code.setError(getString(R.string.invalid_code));
            return;
        }

        getSystemService(InputMethodManager.class).hideSoftInputFromWindow(code.getWindowToken(), 0);
        status.setText(R.string.connecting);
        status.setVisibility(View.VISIBLE);
        connect.setEnabled(false);
        connection = new Bridge(endpoint, this);
        desktop.connect(connection);
        connection.start();
    }

    @Override
    public void onFrame(Bridge source, Bridge.Frame frame) {
        if (source != connection) {
            return;
        }
        if (session.getVisibility() != View.VISIBLE) {
            setup.setVisibility(View.GONE);
            session.setVisibility(View.VISIBLE);
            desktop.requestFocus();
        }
        desktop.showFrame(frame);
    }

    @Override
    public void onFailure(Bridge source) {
        if (source == connection) {
            closeConnection(R.string.connection_failed);
        }
    }

    private void closeConnection(int message) {
        if (connection != null) {
            getSystemService(InputMethodManager.class).hideSoftInputFromWindow(desktop.getWindowToken(), 0);
            connection.close();
            connection = null;
        }
        setFullscreenMode(false);
        desktop.connect(null);
        session.setVisibility(View.GONE);
        setup.setVisibility(View.VISIBLE);
        resetModifiers();
        connect.setEnabled(true);
        status.setVisibility(message == 0 ? View.GONE : View.VISIBLE);
        if (message != 0) {
            status.setText(message);
        }
    }

    private void resetModifiers() {
        for (Button button : new Button[] { ctrl, alt }) {
            button.setSelected(false);
            button.setTextColor(FOREGROUND);
        }
    }

    @SuppressWarnings("deprecation")
    private void setFullscreenMode(boolean enabled) {
        immersive = enabled;
        fullscreen.setText(enabled ? R.string.exit_fullscreen : R.string.fullscreen);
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
            closeConnection(0);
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
