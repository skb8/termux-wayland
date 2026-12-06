package io.github.skb8.termuxwayland;

import android.os.Handler;
import android.os.Looper;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

final class Bridge implements AutoCloseable {
    static final int RESIZE = 1;
    static final int POINTER_MOVE = 2;
    static final int POINTER_BUTTON = 3;
    static final int POINTER_SCROLL = 4;
    static final int TOUCH_DOWN = 5;
    static final int TOUCH_MOVE = 6;
    static final int TOUCH_UP = 7;
    static final int TOUCH_CANCEL = 8;
    static final int KEY = 9;
    static final int RESET_INPUT = 10;
    static final int TEXT_KEY = 11;
    private static final int ENABLE_CURSOR = 12;
    private static final int GET_OUTPUT_LIMITS = 13;
    static final int TEXT_UNICODE = 14;

    private static final int FRAME_PACKET = 1;
    private static final int CURSOR_PACKET = 2;
    private static final int OUTPUT_LIMITS_PACKET = 3;
    private static final int CURSOR_MAX_SIZE = 256;
    private static final int CURSOR_KEEP_IMAGE = -1;

    static final int COORD_MAX = 65535;
    private static final int MAX_DIMENSION = 4096;
    private static final int MAX_PIXELS = 3840 * 2160;

    record OutputLimits(int width, int height, int pixels) {
        static final OutputLimits LEGACY = new OutputLimits(1280, 960, 1280 * 960);
    }

    record Endpoint(int port, String key) {
        static Endpoint parse(String text) {
            String value = text.trim();
            if (!value.matches("[0-9]{1,5}:[0-9a-f]{32}")) {
                throw new IllegalArgumentException();
            }
            int separator = value.indexOf(':');
            int port = Integer.parseInt(value.substring(0, separator));
            if (port < 1 || port > 65535) {
                throw new IllegalArgumentException();
            }
            return new Endpoint(port, value.substring(separator + 1));
        }
    }

    record Frame(int width, int height, byte[] rgba) {}
    record CursorImage(int width, int height, int hotX, int hotY, byte[] rgba) {}
    record Cursor(int x, int y, CursorImage shape) {}
    private record Input(int type, int a, int b, int c) {}

    interface Listener {
        void onFrame(Bridge source, Frame frame);
        void onCursor(Bridge source, Cursor cursor);
        void onOutputLimits(Bridge source, OutputLimits limits);
        void onFailure(Bridge source);
    }

    private final Endpoint endpoint;
    private final String proof;
    private final Listener listener;
    private final Socket socket = new Socket();
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ArrayBlockingQueue<Input> input = new ArrayBlockingQueue<>(512);
    private final ArrayBlockingQueue<byte[]> buffers = new ArrayBlockingQueue<>(2);
    private final AtomicReference<Frame> pendingFrame = new AtomicReference<>();
    private final AtomicReference<Cursor> pendingCursor = new AtomicReference<>();
    private final AtomicBoolean cursorPosted = new AtomicBoolean();
    private final AtomicBoolean framePosted = new AtomicBoolean();
    private final AtomicBoolean closed = new AtomicBoolean();
    private final Thread reader = new Thread(this::read, "Wayland frames");
    private final Thread writer = new Thread(this::write, "Wayland input");

    Bridge(Endpoint endpoint, String proof, Listener listener) {
        this.endpoint = endpoint;
        this.proof = proof;
        this.listener = listener;
    }

    void start() {
        reader.start();
    }

    void send(int type, int a, int b, int c) {
        if (!closed.get() && !input.offer(new Input(type, a, b, c))) {
            fail();
        }
    }

    private void read() {
        try {
            socket.connect(new InetSocketAddress("127.0.0.1", endpoint.port()), 3500);
            socket.setTcpNoDelay(true);
            socket.setSoTimeout(5000);

            var output = new DataOutputStream(socket.getOutputStream());
            String authentication = proof == null ? endpoint.key() : "!" + endpoint.key();
            output.write(authentication.getBytes(StandardCharsets.US_ASCII));

            var stream = new DataInputStream(new BufferedInputStream(socket.getInputStream(), 64 * 1024));
            if (proof != null) {
                byte[] expected = proof.getBytes(StandardCharsets.US_ASCII);
                byte[] received = new byte[expected.length];
                stream.readFully(received);
                if (!MessageDigest.isEqual(received, expected)) {
                    throw new IOException("Invalid Wayland server proof");
                }
            }
            writer.start();
            boolean firstFrame = true;
            CursorImage cursorImage = null;
            Runnable assumeLegacyLimits = () -> {
                if (!closed.get()) {
                    listener.onOutputLimits(this, OutputLimits.LEGACY);
                }
            };
            while (!closed.get()) {
                int type = stream.readInt();
                int a = stream.readInt();
                int b = stream.readInt();
                if (type == CURSOR_PACKET && !firstFrame) {
                    cursorImage = readCursor(stream, a, b, cursorImage);
                    postCursor(new Cursor(a, b, cursorImage));
                    continue;
                }
                if (type == OUTPUT_LIMITS_PACKET && !firstFrame) {
                    int pixels = stream.readInt();
                    if (a < 320 || a > MAX_DIMENSION || b < 200 || b > MAX_DIMENSION ||
                            pixels < 320 * 200 || pixels > MAX_PIXELS) {
                        throw new IOException("Invalid Wayland output limits");
                    }
                    var limits = new OutputLimits(a, b, pixels);
                    main.removeCallbacks(assumeLegacyLimits);
                    main.post(() -> {
                        if (!closed.get()) {
                            listener.onOutputLimits(this, limits);
                        }
                    });
                    continue;
                }
                int width = a;
                int height = b;
                if (type != FRAME_PACKET || width < 160 || width > MAX_DIMENSION ||
                        height < 120 || height > MAX_DIMENSION || width * height > MAX_PIXELS) {
                    throw new IOException("Invalid Wayland frame");
                }

                int length = width * height * 4;
                byte[] bytes;
                do {
                    bytes = buffers.poll();
                } while (bytes != null && bytes.length != length);
                if (bytes == null) {
                    bytes = new byte[length];
                }
                stream.readFully(bytes);
                if (firstFrame) {
                    socket.setSoTimeout(0);
                    firstFrame = false;
                    main.postDelayed(assumeLegacyLimits, 800);
                    send(GET_OUTPUT_LIMITS, 0, 0, 0);
                    send(ENABLE_CURSOR, 0, 0, 0);
                }
                postFrame(new Frame(width, height, bytes));
            }
        } catch (IOException failure) {
            fail();
        }
    }

    private CursorImage readCursor(DataInputStream stream, int x, int y, CursorImage previous) throws IOException {
        int width = stream.readInt();
        int height = stream.readInt();
        int hotX = stream.readInt();
        int hotY = stream.readInt();
        if (x < 0 || x > COORD_MAX || y < 0 || y > COORD_MAX) {
            throw new IOException("Invalid Wayland cursor position");
        }
        if (width == CURSOR_KEEP_IMAGE) {
            return previous;
        }
        if (width == 0 && height == 0) {
            return null;
        }
        if (width < 1 || width > CURSOR_MAX_SIZE || height < 1 || height > CURSOR_MAX_SIZE) {
            throw new IOException("Invalid Wayland cursor size");
        }

        byte[] pixels = new byte[width * height * 4];
        stream.readFully(pixels);
        return new CursorImage(width, height, hotX, hotY, pixels);
    }

    private void postCursor(Cursor cursor) {
        pendingCursor.set(cursor);
        if (cursorPosted.compareAndSet(false, true)) {
            main.post(() -> {
                cursorPosted.set(false);
                Cursor newest = pendingCursor.getAndSet(null);
                if (newest != null && !closed.get()) {
                    listener.onCursor(this, newest);
                }
            });
        }
    }

    private void postFrame(Frame frame) {
        Frame replaced = pendingFrame.getAndSet(frame);
        if (replaced != null) {
            buffers.offer(replaced.rgba());
        }
        if (framePosted.compareAndSet(false, true)) {
            main.post(() -> {
                framePosted.set(false);
                Frame newest = pendingFrame.getAndSet(null);
                if (newest != null) {
                    if (!closed.get()) {
                        listener.onFrame(this, newest);
                    }
                    buffers.offer(newest.rgba());
                }
            });
        }
    }

    private void write() {
        try {
            var stream = new DataOutputStream(socket.getOutputStream());
            byte[] packed = new byte[16];
            var packet = java.nio.ByteBuffer.wrap(packed);
            while (!closed.get()) {
                Input event = input.take();
                packet.clear();
                packet.putInt(event.type()).putInt(event.a()).putInt(event.b()).putInt(event.c());
                stream.write(packed);
            }
        } catch (InterruptedException shutdown) {
            Thread.currentThread().interrupt();
        } catch (IOException failure) {
            fail();
        }
    }

    private void fail() {
        if (shutdown()) {
            main.post(() -> listener.onFailure(this));
        }
    }

    private boolean shutdown() {
        if (!closed.compareAndSet(false, true)) {
            return false;
        }
        writer.interrupt();
        input.clear();
        try {
            socket.close();
        } catch (IOException ignored) {
            // Closing is best effort during shutdown.
        }
        return true;
    }

    @Override
    public void close() {
        shutdown();
    }
}
