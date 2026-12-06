package io.github.skb8.termuxwayland;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.os.SystemClock;
import android.text.InputType;
import android.util.LongSparseArray;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;

import java.nio.ByteBuffer;

final class DesktopView extends View {
    static final int DEFAULT_SCALE = 100;
    private static final int MAX_SCALE = 200;
    private static final int MIN_DESKTOP_WIDTH = 320;
    private static final int MIN_DESKTOP_HEIGHT = 200;
    private static final int LEFT_BUTTON = 272;
    private static final int RIGHT_BUTTON = 273;
    private static final int MIDDLE_BUTTON = 274;
    private static final int BACK_BUTTON = 275;
    private static final int FORWARD_BUTTON = 276;

    private final LongSparseArray<Integer> unicodeKeys = new LongSparseArray<>();
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final RectF viewport = new RectF();
    private final Path arrow = new Path();
    private final float density;
    private final int slop;
    private Bridge bridge;
    private Bridge.OutputLimits outputLimits;
    private Bitmap bitmap;
    private Bitmap cursorBitmap;
    private Bridge.Cursor cursor;
    private boolean trackpad = true;
    private boolean gesture;
    private boolean multiple;
    private boolean moved;
    private boolean dragging;
    private long started;
    private float startX, startY, previousX, previousY;
    private float scrollX, scrollY;
    private float pointerX = 0.5f;
    private float pointerY = 0.5f;
    private int requestedWidth, requestedHeight;
    private int desktopScale = DEFAULT_SCALE;
    private boolean scaleUpdatePending;

    private final Runnable scaleUpdate = () -> {
        scaleUpdatePending = false;
        updateResolution();
    };

    private final Runnable longPress = () -> {
        if (trackpad && gesture && !multiple && !moved) {
            dragging = true;
            sendButton(LEFT_BUTTON, true);
        }
    };

    DesktopView(Context context) {
        super(context);
        density = getResources().getDisplayMetrics().density;
        slop = ViewConfiguration.get(context).getScaledTouchSlop();
        setFocusableInTouchMode(true);
        setContentDescription(context.getString(R.string.display));
        setBackgroundColor(Color.rgb(16, 23, 26));
        arrow.moveTo(0, 0);
        arrow.lineTo(0, 16);
        arrow.lineTo(4, 12);
        arrow.lineTo(7, 18);
        arrow.lineTo(10, 16);
        arrow.lineTo(7, 10);
        arrow.lineTo(13, 10);
        arrow.close();
    }

    void connect(Bridge connection) {
        unicodeKeys.clear();
        bridge = connection;
        outputLimits = null;
        requestedWidth = requestedHeight = 0;
        bitmap = null;
        cursor = null;
        cursorBitmap = null;
        pointerX = pointerY = 0.5f;
        viewport.setEmpty();
        resetGesture();
        finishScaleChange();
        invalidate();
    }

    void showFrame(Bridge.Frame frame) {
        if (bitmap == null || bitmap.getWidth() != frame.width() || bitmap.getHeight() != frame.height()) {
            bitmap = Bitmap.createBitmap(frame.width(), frame.height(), Bitmap.Config.ARGB_8888);
            updateViewport();
        }
        bitmap.copyPixelsFromBuffer(ByteBuffer.wrap(frame.rgba()));
        invalidate();
    }

    void updateCursor(Bridge.Cursor update) {
        Bridge.CursorImage shape = update.shape();
        if (cursor == null || shape != cursor.shape()) {
            if (shape == null) {
                cursorBitmap = null;
            } else {
                if (cursorBitmap == null || cursorBitmap.getWidth() != shape.width() ||
                        cursorBitmap.getHeight() != shape.height()) {
                    cursorBitmap = Bitmap.createBitmap(shape.width(), shape.height(), Bitmap.Config.ARGB_8888);
                }
                cursorBitmap.copyPixelsFromBuffer(ByteBuffer.wrap(shape.rgba()));
            }
        }
        cursor = update;
        invalidate();
    }

    boolean isTrackpad() {
        return trackpad;
    }

    @Override
    public PointerIcon onResolvePointerIcon(MotionEvent event, int pointerIndex) {
        if (bridge != null && bitmap != null) {
            return PointerIcon.getSystemIcon(getContext(), PointerIcon.TYPE_NULL);
        }
        return super.onResolvePointerIcon(event, pointerIndex);
    }

    void setTrackpad(boolean enabled) {
        resetGesture();
        send(Bridge.TOUCH_CANCEL, 0, 0, 0);
        trackpad = enabled;
        if (trackpad) {
            if (cursor != null) {
                pointerX = (float) cursor.x() / Bridge.COORD_MAX;
                pointerY = (float) cursor.y() / Bridge.COORD_MAX;
            }
            sendPointer();
        }
        invalidate();
    }

    void resetInput() {
        unicodeKeys.clear();
        resetGesture();
        send(Bridge.RESET_INPUT, 0, 0, 0);
    }

    private void send(int type, int a, int b, int c) {
        if (bridge != null) {
            bridge.send(type, a, b, c);
        }
    }

    void setOutputLimits(Bridge.OutputLimits limits) {
        outputLimits = limits;
        updateResolution();
    }

    int desktopScale() {
        return desktopScale;
    }

    int maxDesktopScale() {
        if (outputLimits == null || getWidth() == 0 || getHeight() == 0) {
            return MAX_SCALE;
        }
        return Math.max(DEFAULT_SCALE, Math.min(MAX_SCALE,
                (int) Math.round(DEFAULT_SCALE / minResolutionFactor())));
    }

    void setDesktopScale(int percentage) {
        desktopScale = Math.max(DEFAULT_SCALE, Math.min(MAX_SCALE, percentage));
        if (bridge != null && !scaleUpdatePending) {
            scaleUpdatePending = postDelayed(scaleUpdate, 64);
        }
    }

    void finishScaleChange() {
        removeCallbacks(scaleUpdate);
        scaleUpdate.run();
    }

    private double maxResolutionFactor() {
        double width = getWidth();
        double height = getHeight();
        double dimensionLimit = Math.min(outputLimits.width() / width, outputLimits.height() / height);
        return Math.min(dimensionLimit, Math.sqrt(outputLimits.pixels() / (width * height)));
    }

    private double minResolutionFactor() {
        return Math.max((double) MIN_DESKTOP_WIDTH / getWidth(), (double) MIN_DESKTOP_HEIGHT / getHeight());
    }

    private void updateResolution() {
        if (bridge == null || outputLimits == null || getWidth() == 0 || getHeight() == 0) {
            return;
        }
        double factor = Math.min(maxResolutionFactor(),
                                 Math.max((double) DEFAULT_SCALE / desktopScale, minResolutionFactor()));
        int width = Math.max(MIN_DESKTOP_WIDTH, (int) Math.floor(getWidth() * factor + 1e-6));
        int height = Math.max(MIN_DESKTOP_HEIGHT, (int) Math.floor(getHeight() * factor + 1e-6));
        if (width * height > outputLimits.pixels()) {
            if (width == MIN_DESKTOP_WIDTH) {
                height = outputLimits.pixels() / width;
            } else {
                width = outputLimits.pixels() / height;
            }
        }
        if (width != requestedWidth || height != requestedHeight) {
            requestedWidth = width;
            requestedHeight = height;
            send(Bridge.RESIZE, width, height, 0);
        }
    }

    private void updateViewport() {
        if (bitmap == null) {
            return;
        }
        float scale = Math.min((float) getWidth() / bitmap.getWidth(), (float) getHeight() / bitmap.getHeight());
        float width = bitmap.getWidth() * scale;
        float height = bitmap.getHeight() * scale;
        float left = (getWidth() - width) / 2;
        float top = (getHeight() - height) / 2;
        viewport.set(left, top, left + width, top + height);
    }

    @Override
    protected void onSizeChanged(int width, int height, int previousWidth, int previousHeight) {
        super.onSizeChanged(width, height, previousWidth, previousHeight);
        updateViewport();
        updateResolution();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (bitmap == null) {
            return;
        }
        paint.setStyle(Paint.Style.FILL);
        canvas.drawBitmap(bitmap, null, viewport, paint);
        if (trackpad) {
            drawCursor(canvas);
        }
    }

    private void drawCursor(Canvas canvas) {
        if (cursor != null && cursorBitmap == null) {
            return;
        }

        canvas.save();
        canvas.clipRect(viewport);
        if (cursorBitmap != null) {
            Bridge.CursorImage shape = cursor.shape();
            float scale = viewport.width() / bitmap.getWidth();
            float x = viewport.left + ((float) cursor.x() / Bridge.COORD_MAX) * (viewport.width() - scale);
            float y = viewport.top + ((float) cursor.y() / Bridge.COORD_MAX) * (viewport.height() - scale);
            canvas.translate(x, y);
            canvas.scale(scale, scale);
            canvas.drawBitmap(cursorBitmap, -(float) shape.hotX(), -(float) shape.hotY(), paint);
        } else {
            canvas.translate(viewport.left + pointerX * viewport.width(), viewport.top + pointerY * viewport.height());
            canvas.scale(density, density);
            paint.setColor(Color.WHITE);
            canvas.drawPath(arrow, paint);
            paint.setColor(Color.BLACK);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1);
            canvas.drawPath(arrow, paint);
        }
        canvas.restore();
    }

    private static float unit(float number) {
        return Math.max(0, Math.min(1, number));
    }

    private static int coordinate(float number) {
        return Math.round(unit(number) * Bridge.COORD_MAX);
    }

    private void sendPointer() {
        send(Bridge.POINTER_MOVE, coordinate(pointerX), coordinate(pointerY), 0);
    }

    private void jumpPointer(float x, float y) {
        pointerX = unit((x - viewport.left) / viewport.width());
        pointerY = unit((y - viewport.top) / viewport.height());
        sendPointer();
        invalidate();
    }

    private void sendTouch(MotionEvent event, int index, int type) {
        if (index == 0 && cursor == null) {
            pointerX = unit((event.getX(index) - viewport.left) / viewport.width());
            pointerY = unit((event.getY(index) - viewport.top) / viewport.height());
            invalidate();
        }
        send(type, event.getPointerId(index),
             coordinate((event.getX(index) - viewport.left) / viewport.width()),
             coordinate((event.getY(index) - viewport.top) / viewport.height()));
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (bridge == null || viewport.isEmpty()) {
            return false;
        }
        requestFocus();
        if (event.isFromSource(InputDevice.SOURCE_MOUSE)) {
            return mouse(event);
        }
        if (trackpad) {
            trackpad(event);
            return true;
        }

        int index = event.getActionIndex();
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> sendTouch(event, index, Bridge.TOUCH_DOWN);
            case MotionEvent.ACTION_MOVE -> {
                for (int i = 0; i < event.getPointerCount(); i++) {
                    sendTouch(event, i, Bridge.TOUCH_MOVE);
                }
            }
            case MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                sendTouch(event, index, Bridge.TOUCH_MOVE);
                sendTouch(event, index, Bridge.TOUCH_UP);
            }
            case MotionEvent.ACTION_CANCEL -> send(Bridge.TOUCH_CANCEL, 0, 0, 0);
            default -> { return false; }
        }
        return true;
    }

    @Override
    public boolean onGenericMotionEvent(MotionEvent event) {
        if (bridge != null && !viewport.isEmpty() && event.isFromSource(InputDevice.SOURCE_MOUSE) && mouse(event)) {
            return true;
        }
        return super.onGenericMotionEvent(event);
    }

    private boolean mouse(MotionEvent event) {
        int action = event.getActionMasked();
        switch (action) {
            case MotionEvent.ACTION_HOVER_ENTER, MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_MOVE -> {
                jumpPointer(event.getX(), event.getY());
            }
            case MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                jumpPointer(event.getX(), event.getY());
                int button = switch (event.getActionButton()) {
                    case MotionEvent.BUTTON_PRIMARY -> LEFT_BUTTON;
                    case MotionEvent.BUTTON_SECONDARY -> RIGHT_BUTTON;
                    case MotionEvent.BUTTON_TERTIARY -> MIDDLE_BUTTON;
                    case MotionEvent.BUTTON_BACK -> BACK_BUTTON;
                    case MotionEvent.BUTTON_FORWARD -> FORWARD_BUTTON;
                    default -> 0;
                };
                if (button != 0) {
                    sendButton(button, action == MotionEvent.ACTION_BUTTON_PRESS);
                }
            }
            case MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                jumpPointer(event.getX(), event.getY());
                if (action == MotionEvent.ACTION_UP || (event.getButtonState() & MotionEvent.BUTTON_PRIMARY) != 0) {
                    sendButton(LEFT_BUTTON, action == MotionEvent.ACTION_DOWN);
                }
            }
            case MotionEvent.ACTION_SCROLL -> {
                jumpPointer(event.getX(), event.getY());
                send(Bridge.POINTER_SCROLL, Math.round(event.getAxisValue(MotionEvent.AXIS_HSCROLL) * 24),
                     Math.round(-event.getAxisValue(MotionEvent.AXIS_VSCROLL) * 24), 1);
            }
            case MotionEvent.ACTION_CANCEL -> resetInput();
            default -> { return false; }
        }
        return true;
    }

    private void trackpad(MotionEvent event) {
        float x = event.getX();
        float y = event.getY();
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN -> {
                resetGesture();
                gesture = true;
                started = event.getEventTime();
                startX = previousX = x;
                startY = previousY = y;
                postDelayed(longPress, ViewConfiguration.getLongPressTimeout());
            }
            case MotionEvent.ACTION_POINTER_DOWN -> {
                multiple = true;
                removeCallbacks(longPress);
                if (dragging) {
                    sendButton(LEFT_BUTTON, false);
                    dragging = false;
                }
                if (event.getPointerCount() == 2) {
                    previousX = (x + event.getX(1)) / 2;
                    previousY = (y + event.getY(1)) / 2;
                } else {
                    moved = true;
                }
            }
            case MotionEvent.ACTION_MOVE -> {
                if (gesture && !multiple) {
                    if (Math.hypot(x - startX, y - startY) > slop) {
                        moved = true;
                        removeCallbacks(longPress);
                    }
                    if (moved || dragging) {
                        pointerX = unit(pointerX + (x - previousX) / viewport.width());
                        pointerY = unit(pointerY + (y - previousY) / viewport.height());
                        previousX = x;
                        previousY = y;
                        sendPointer();
                        invalidate();
                    }
                } else if (gesture && event.getPointerCount() == 2) {
                    scroll((x + event.getX(1)) / 2, (y + event.getY(1)) / 2);
                }
            }
            case MotionEvent.ACTION_UP -> {
                if (!dragging && gesture && !moved &&
                        event.getEventTime() - started < ViewConfiguration.getLongPressTimeout()) {
                    click(multiple ? RIGHT_BUTTON : LEFT_BUTTON);
                }
                resetGesture();
            }
            case MotionEvent.ACTION_CANCEL -> resetGesture();
            default -> { }
        }
    }

    private void scroll(float x, float y) {
        if (!moved && Math.hypot(x - previousX, y - previousY) < slop) {
            return;
        }
        moved = true;
        scrollX += (previousX - x) / density;
        scrollY += (previousY - y) / density;
        previousX = x;
        previousY = y;
        int horizontal = (int) scrollX;
        int vertical = (int) scrollY;
        if (horizontal != 0 || vertical != 0) {
            send(Bridge.POINTER_SCROLL, horizontal, vertical, 0);
            scrollX -= horizontal;
            scrollY -= vertical;
        }
    }

    private void resetGesture() {
        removeCallbacks(longPress);
        if (dragging) {
            sendButton(LEFT_BUTTON, false);
        }
        gesture = multiple = moved = dragging = false;
        scrollX = scrollY = 0;
    }

    private void sendButton(int code, boolean down) {
        send(Bridge.POINTER_BUTTON, code, down ? 1 : 0, 0);
    }

    private void click(int code) {
        sendPointer();
        sendButton(code, true);
        sendButton(code, false);
        performClick();
    }

    @Override
    public boolean performClick() {
        super.performClick();
        return true;
    }

    void sendKey(int code, boolean down) {
        send(Bridge.KEY, code, down ? 1 : 0, 0);
    }

    void tapKey(int code) {
        sendKey(code, true);
        sendKey(code, false);
    }

    private void sendText(CharSequence text) {
        text.toString().codePoints().forEach(codePoint -> {
            int key = Keyboard.textKey(codePoint);
            if (key != 0) {
                send(Bridge.TEXT_KEY, Math.abs(key), key < 0 ? 1 : 0, 0);
            } else if (codePoint >= 0xa0) {
                send(Bridge.TEXT_UNICODE, codePoint, 0, 0);
            }
        });
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        int androidKey = event.getKeyCode();
        if (bridge == null || androidKey == KeyEvent.KEYCODE_BACK || androidKey == KeyEvent.KEYCODE_HOME ||
            androidKey == KeyEvent.KEYCODE_VOLUME_UP || androidKey == KeyEvent.KEYCODE_VOLUME_DOWN ||
            androidKey == KeyEvent.KEYCODE_VOLUME_MUTE || androidKey == KeyEvent.KEYCODE_POWER) {
            return super.dispatchKeyEvent(event);
        }

        if (event.getAction() == KeyEvent.ACTION_MULTIPLE && event.getCharacters() != null) {
            sendText(event.getCharacters());
            return true;
        }

        long keyId = ((long) event.getDeviceId() << 32) | androidKey;
        Integer unicode = unicodeKeys.get(keyId);
        if (unicode != null) {
            if (event.getAction() == KeyEvent.ACTION_UP) {
                unicodeKeys.remove(keyId);
            } else if (event.getAction() == KeyEvent.ACTION_DOWN) {
                send(Bridge.TEXT_UNICODE, unicode, 0, 0);
            }
            return true;
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0 &&
                !event.isCtrlPressed() && !event.isMetaPressed()) {
            int codePoint = event.getUnicodeChar();
            if (codePoint >= 0xa0 && Character.isValidCodePoint(codePoint)) {
                unicodeKeys.put(keyId, codePoint);
                send(Bridge.TEXT_UNICODE, codePoint, 0, 0);
                return true;
            }
        }

        int key = Keyboard.evdev(event);
        if (key == 0) {
            return super.dispatchKeyEvent(event);
        }
        if (event.getAction() == KeyEvent.ACTION_UP) {
            sendKey(key, false);
        } else if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) {
            sendKey(key, true);
        }
        return true;
    }

    @Override
    public boolean onCheckIsTextEditor() {
        return true;
    }

    @Override
    public InputConnection onCreateInputConnection(EditorInfo info) {
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE;
        info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_NONE |
                          EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING;
        return new BaseInputConnection(this, false) {
            private String composing = "";

            @Override
            public boolean setComposingText(CharSequence text, int newCursorPosition) {
                composing = text.toString();
                return true;
            }

            @Override
            public boolean finishComposingText() {
                sendText(composing);
                composing = "";
                return true;
            }

            @Override
            public boolean commitText(CharSequence text, int newCursorPosition) {
                composing = "";
                sendText(text);
                return true;
            }

            @Override
            public boolean deleteSurroundingText(int beforeLength, int afterLength) {
                if (!composing.isEmpty()) {
                    composing = "";
                    return true;
                }
                for (int i = 0; i < Math.min(beforeLength, 32); i++) {
                    tapKey(Keyboard.BACKSPACE);
                }
                for (int i = 0; i < Math.min(afterLength, 32); i++) {
                    tapKey(111);
                }
                return true;
            }

            @Override
            public boolean deleteSurroundingTextInCodePoints(int beforeLength, int afterLength) {
                return deleteSurroundingText(beforeLength, afterLength);
            }
        };
    }
}
