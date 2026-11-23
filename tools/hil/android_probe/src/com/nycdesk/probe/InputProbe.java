package com.nycdesk.probe;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.Charset;

/**
 * P1-8 G1：把 Input 消息发到 nycdesk_host 的既有 TCP 通道。
 *
 * 帧格式与 native/common/transport/framing.hpp 一致：[u32 小端长度][JSON 载荷]；
 * 载荷字段见 protocol_codec_gen.hpp 的 EncodeInput（kind 使用 wire 名 MouseMove/Key/ReleaseAll）。
 * 通道是明文 TCP（host_runner 的通道不带 TLS），与本探针原来的 TLS 握手自检是两条独立路径。
 */
final class InputProbe {
    private static final String TAG = "NYCDESK_PROBE";
    private static final Charset UTF8 = Charset.forName("UTF-8");
    private static final int CONNECT_TIMEOUT_MS = 6000;
    private static final int READ_TIMEOUT_MS = 1500;

    private InputProbe() {}

    /** 发送 5 条确定性消息（2 次绝对坐标移动 + A 按下/抬起 + ReleaseAll），返回结果行。 */
    static String run(String host, int port) {
        final String[] messages = new String[] {
                "{\"kind\":\"MouseMove\",\"seq\":1,\"x\":2000,\"y\":3000}",
                "{\"kind\":\"MouseMove\",\"seq\":2,\"x\":8000,\"y\":6000}",
                "{\"kind\":\"Key\",\"seq\":3,\"scan_code\":30,\"down\":true,\"modifiers\":0}",
                "{\"kind\":\"Key\",\"seq\":4,\"scan_code\":30,\"down\":false,\"modifiers\":0}",
                "{\"kind\":\"ReleaseAll\",\"seq\":5}"
        };
        Socket socket = null;
        int sent = 0;
        int echoes = 0;
        int bytes = 0;
        try {
            socket = new Socket();
            socket.connect(new InetSocketAddress(host, port), CONNECT_TIMEOUT_MS);
            socket.setSoTimeout(READ_TIMEOUT_MS);
            OutputStream out = socket.getOutputStream();

            for (String json : messages) {
                final byte[] payload = json.getBytes(UTF8);
                final byte[] frame = new byte[4 + payload.length];
                // u32 小端长度前缀
                frame[0] = (byte) (payload.length & 0xFF);
                frame[1] = (byte) ((payload.length >> 8) & 0xFF);
                frame[2] = (byte) ((payload.length >> 16) & 0xFF);
                frame[3] = (byte) ((payload.length >> 24) & 0xFF);
                System.arraycopy(payload, 0, frame, 4, payload.length);
                out.write(frame);
                out.flush();
                ++sent;
                bytes += frame.length;
                Log.i(TAG, "SENT " + json + " payload=" + payload.length + " frame=" + frame.length
                        + " total_bytes=" + bytes);
                Thread.sleep(100);
            }
            Log.i(TAG, "SEND_DONE sent=" + sent + " bytes=" + bytes);

            // host 带 --echo-input 时会把解码后的 JSON 原样回发，读回来说明双向通道可用。
            final InputStream in = socket.getInputStream();
            try {
                while (true) {
                    final byte[] head = new byte[4];
                    if (!readFully(in, head)) {
                        break;
                    }
                    final int length = (head[0] & 0xFF) | ((head[1] & 0xFF) << 8)
                            | ((head[2] & 0xFF) << 16) | ((head[3] & 0xFF) << 24);
                    if (length < 0) {
                        break;
                    }
                    final byte[] body = new byte[length];
                    if (!readFully(in, body)) {
                        break;
                    }
                    ++echoes;
                    Log.i(TAG, "ECHO " + new String(body, UTF8));
                }
            } catch (SocketTimeoutException expected) {
                // 回声读空，属于正常收尾
            }
            return "INPUT_RESULT=OK host=" + host + ":" + port + " sent=" + sent + " echoes=" + echoes;
        } catch (Exception e) {
            return "INPUT_RESULT=FAIL sent=" + sent + " " + e.getClass().getSimpleName() + ": " + e.getMessage();
        } finally {
            if (socket != null) {
                try {
                    socket.close();
                } catch (Exception ignored) {
                }
            }
        }
    }

    private static boolean readFully(InputStream in, byte[] buffer) throws IOException {
        int offset = 0;
        while (offset < buffer.length) {
            final int read = in.read(buffer, offset, buffer.length - offset);
            if (read < 0) {
                return false;
            }
            offset += read;
        }
        return true;
    }
}
