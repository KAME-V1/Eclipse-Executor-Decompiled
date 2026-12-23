package org.dev.runtime744;

import android.content.Context;
import android.os.Process;
import android.os.SystemClock;
import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import org.json.JSONException;
import org.json.JSONObject;

final class ControlServer {
    private static final int AUTH_TIMEOUT_MS = 10000;
    private static final int MAX_AUTH_LINE = 4096;
    private static final int MAX_CLIENTS = 8;
    private static final int MAX_LINE = 8392704;
    private static final int PREFERRED_PORT = 38474;
    private static int port;
    private static String run;
    private static ServerSocket server;
    private static String token;
    private static final AtomicInteger clients = new AtomicInteger();
    private static final AtomicBoolean started = new AtomicBoolean();

    private static final class LineLimitException extends IOException {
        private static final long serialVersionUID = 1;

        LineLimitException() {
            super("control line limit");
        }
    }

    private static String readBoundedLine(BufferedReader bufferedReader, int i3, long j2) throws IOException {
        StringBuilder sb = new StringBuilder();
        while (true) {
            if (j2 != 0 && System.nanoTime() - j2 > 0) {
                throw new SocketTimeoutException("control authentication deadline");
            }
            int i4 = bufferedReader.read();
            if (i4 < 0) {
                if (sb.length() == 0) {
                    return null;
                }
                return sb.toString();
            }
            if (i4 == 10) {
                return sb.toString();
            }
            if (i4 != 13) {
                if (sb.length() >= i3) {
                    throw new LineLimitException();
                }
                sb.append((char) i4);
            }
        }
    }

    private ControlServer() {
    }

    static String start(Context context, String str) {
        if (!started.compareAndSet(false, true)) {
            return info();
        }
        run = str;
        token = newToken();
        try {
            server = new ServerSocket(PREFERRED_PORT, 8, InetAddress.getByName("127.0.0.1"));
        } catch (Exception e2) {
            try {
                server = new ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"));
            } catch (Exception e3) {
                return null;
            }
        }
        port = server.getLocalPort();
        Thread thread = new Thread(new Runnable() {
            @Override
            public void run() {
                ControlServer.acceptLoop();
            }
        }, "runtime744-control");
        thread.setDaemon(true);
        thread.start();
        String strInfo = info();
        try {
            File file = new File(context.getExternalFilesDir(null), "runtime744-control.json");
            File file2 = new File(file.getParentFile(), "runtime744-control.tmp");
            String str2 = "{\"run\":\"" + run + "\",\"pid\":" + Process.myPid() + ",\"port\":" + port + ",\"token\":\"" + token + "\"}";
            try (FileOutputStream fileOutputStream = new FileOutputStream(file2)) {
                fileOutputStream.write(str2.getBytes(StandardCharsets.UTF_8));
            }
            if (!file2.renameTo(file)) {
                throw new IOException("discovery rename failed");
            }
        } catch (Exception e4) {
        }
        return strInfo;
    }

    private static String info() {
        return "{\"port\":" + port + ",\"token\":\"" + token + "\"}";
    }

    private static String newToken() {
        byte[] bArr = new byte[24];
        new SecureRandom().nextBytes(bArr);
        StringBuilder sb = new StringBuilder(48);
        for (int i3 = 0; i3 < 24; i3++) {
            String hexString = Integer.toHexString(bArr[i3] & 255);
            if (hexString.length() == 1) {
                sb.append('0');
            }
            sb.append(hexString);
        }
        return sb.toString();
    }

    private static void acceptLoop() {
        while (true) {
            try {
                final Socket accepted = server.accept();
                AtomicInteger atomicInteger = clients;
                if (atomicInteger.incrementAndGet() > MAX_CLIENTS) {
                    atomicInteger.decrementAndGet();
                    closeQuietly(accepted);
                } else {
                    try {
                        accepted.setTcpNoDelay(true);
                        Thread thread = new Thread(new Runnable() {
                            @Override
                            public void run() {
                                try {
                                    ControlServer.serve(accepted);
                                } finally {
                                    ControlServer.clients.decrementAndGet();
                                }
                            }
                        }, "runtime744-control-client");
                        thread.setDaemon(true);
                        thread.start();
                    } catch (Exception e2) {
                        clients.decrementAndGet();
                        closeQuietly(accepted);
                    }
                }
            } catch (Exception e3) {
                if (server.isClosed()) {
                    return;
                }
            }
        }
    }

    private static void closeQuietly(Socket socket) {
        try {
            socket.close();
        } catch (IOException e2) {
        }
    }

    private static void serve(Socket socket) {
        try (BufferedReader bufferedReader = new BufferedReader(new InputStreamReader(socket.getInputStream(), StandardCharsets.UTF_8));
             BufferedWriter bufferedWriter = new BufferedWriter(new OutputStreamWriter(socket.getOutputStream(), StandardCharsets.UTF_8));
             Socket client = socket) {
            socket.setSoTimeout(AUTH_TIMEOUT_MS);
            long jNanoTime = System.nanoTime() + 10000000000L;
            boolean z = false;
            while (true) {
                String boundedLine;
                try {
                    boundedLine = readBoundedLine(bufferedReader, z ? MAX_LINE : MAX_AUTH_LINE, z ? 0L : jNanoTime);
                } catch (LineLimitException e4) {
                    fail(bufferedWriter, 0L, "control line limit");
                    return;
                }
                if (boundedLine == null) {
                    return;
                }
                JSONObject jSONObject;
                try {
                    jSONObject = new JSONObject(boundedLine);
                } catch (Exception e2) {
                    fail(bufferedWriter, 0L, "invalid json");
                    continue;
                }
                long jOptLong = jSONObject.optLong("id", 0L);
                String strOptString = jSONObject.optString("op", "");
                if (!z) {
                    if (!"hello".equals(strOptString) || !sameToken(jSONObject.optString("token", ""))) {
                        fail(bufferedWriter, jOptLong, "authentication required");
                        return;
                    }
                    socket.setSoTimeout(0);
                    try {
                        JSONObject jSONObject2 = new JSONObject();
                        jSONObject2.put("run", run);
                        jSONObject2.put("pid", Process.myPid());
                        jSONObject2.put("version", "dev");
                        send(bufferedWriter, jOptLong, jSONObject2.toString());
                    } catch (Exception e3) {
                        fail(bufferedWriter, jOptLong, "hello failed");
                    }
                    z = true;
                } else if ("ping".equals(strOptString)) {
                    send(bufferedWriter, jOptLong, "{\"pong\":true}");
                } else if ("status".equals(strOptString)) {
                    raw(bufferedWriter, jOptLong, NativeBridge.status(jSONObject.optLong("ticket", 0L)));
                } else if ("jobs".equals(strOptString)) {
                    raw(bufferedWriter, jOptLong, NativeBridge.status(0L));
                } else if ("run".equals(strOptString)) {
                    runScript(bufferedWriter, jOptLong, jSONObject);
                } else if ("cancel".equals(strOptString)) {
                    send(bufferedWriter, jOptLong, "{\"cancelled\":" + NativeBridge.cancel(jSONObject.optLong("ticket", 0L)) + "}");
                } else if ("crash_test".equals(strOptString)) {
                    crashTest(bufferedWriter, jOptLong);
                } else if ("shutdown".equals(strOptString)) {
                    send(bufferedWriter, jOptLong, "{\"shutdown\":true}");
                    server.close();
                    return;
                } else {
                    fail(bufferedWriter, jOptLong, "unknown operation");
                }
            }
        } catch (Exception e) {
        }
    }

    private static void runScript(BufferedWriter bufferedWriter, long j2, JSONObject jSONObject) throws Exception {
        String strOptString = jSONObject.optString("source", null);
        if (strOptString == null || strOptString.isEmpty()) {
            fail(bufferedWriter, j2, "source is required");
            return;
        }
        byte[] bytes = strOptString.getBytes(StandardCharsets.UTF_8);
        if (bytes.length > 8388608) {
            fail(bufferedWriter, j2, "source exceeds 8 MiB");
            return;
        }
        long jSubmit = NativeBridge.submit(bytes);
        if (jSubmit <= 0) {
            String strLastSubmitError = NativeBridge.lastSubmitError();
            fail(bufferedWriter, j2, (strLastSubmitError == null || strLastSubmitError.isEmpty()) ? "submit rejected" : "submit rejected: " + strLastSubmitError);
        } else {
            send(bufferedWriter, j2, "{\"ticket\":" + jSubmit + "}");
        }
    }

    private static void crashTest(BufferedWriter bufferedWriter, long j2) throws Exception {
        if (!NativeBridge.crashTestAvailable()) {
            fail(bufferedWriter, j2, "crash test trigger is not built in (configure with -DR744_CRASH_TEST_TRIGGER=ON)");
            return;
        }
        send(bufferedWriter, j2, "{\"crashing\":true}");
        Thread thread = new Thread(new Runnable() {
            @Override
            public void run() {
                SystemClock.sleep(500L);
                NativeBridge.crashTest();
            }
        }, "runtime744-crash-test");
        thread.setDaemon(true);
        thread.start();
    }

    private static boolean sameToken(String str) {
        if (str == null || token == null) {
            return false;
        }
        return MessageDigest.isEqual(str.getBytes(StandardCharsets.UTF_8), token.getBytes(StandardCharsets.UTF_8));
    }

    private static void raw(BufferedWriter bufferedWriter, long j2, String str) throws Exception {
        String str2;
        if (str == null) {
            fail(bufferedWriter, j2, "status unavailable");
            return;
        }
        try {
            new JSONObject(str);
            sendRaw(bufferedWriter, j2, str);
        } catch (JSONException e2) {
            if (str.startsWith("code=-92")) {
                str2 = "native status result exceeds the response buffer";
            } else {
                str2 = "native status returned invalid JSON";
            }
            fail(bufferedWriter, j2, str2);
        }
    }

    private static void send(BufferedWriter bufferedWriter, long j2, String str) throws Exception {
        sendRaw(bufferedWriter, j2, str);
    }

    private static void sendRaw(BufferedWriter bufferedWriter, long j2, String str) throws Exception {
        bufferedWriter.write("{\"id\":" + j2 + ",\"ok\":true,\"result\":" + str + "}\n");
        bufferedWriter.flush();
    }

    private static void fail(BufferedWriter bufferedWriter, long j2, String str) throws IOException {
        try {
            bufferedWriter.write("{\"id\":" + j2 + ",\"ok\":false,\"error\":" + JSONObject.quote(str) + "}\n");
            bufferedWriter.flush();
        } catch (Exception e2) {
        }
    }
}
