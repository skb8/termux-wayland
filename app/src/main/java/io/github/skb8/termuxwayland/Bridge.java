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

    static final int COORD_MAX = 65535;
    static final int MAX_WIDTH = 1280;
    static final int MAX_HEIGHT = 960;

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
    private record Input(int type, int a, int b, int c) {}

    interface Listener {
        void onFrame(Bridge source, Frame frame);
        void onFailure(Bridge source);
    }

    private final Endpoint endpoint;
    private final String proof;
    private final Listener listener;
    private final Socket socket = new Socket();
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ArrayBlockingQueue<Input> input = new ArrayBlockingQueue<>(512);
    private final ArrayBlockingQueue<byte[]> buffers = new ArrayBlockingQueue<>(3);
    private final AtomicReference<Frame> pendingFrame = new AtomicReference<>();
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
            while (!closed.get()) {
                int type = stream.readInt();
                int width = stream.readInt();
                int height = stream.readInt();
                if (type != 1 || width < 160 || width > MAX_WIDTH || height < 120 || height > MAX_HEIGHT) {
                    throw new IOException("Invalid Wayland frame");
                }

                int length = width * height * 4;
                byte[] bytes = buffers.poll();
                if (bytes == null || bytes.length != length) {
                    bytes = new byte[length];
                }
                stream.readFully(bytes);
                if (firstFrame) {
                    socket.setSoTimeout(0);
                    firstFrame = false;
                }
                postFrame(new Frame(width, height, bytes));
            }
        } catch (IOException failure) {
            fail();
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
