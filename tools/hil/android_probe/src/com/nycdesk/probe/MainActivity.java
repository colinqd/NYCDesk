package com.nycdesk.probe;

import android.app.Activity;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

import java.io.InputStream;
import java.net.InetSocketAddress;
import java.security.KeyStore;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;

import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManagerFactory;

/**
 * 测试用最小探针：展示设备信息，并用内置开发 CA 对 Win 主机做一次 TLS 1.3 握手。
 * mode=input 时改为向 nycdesk_host 的明文 TCP 通道发送 Input 消息（P1-8 G1）。
 * 不是产品客户端，不实现信令业务。
 */
public class MainActivity extends Activity {
    private static final String TAG = "NYCDESK_PROBE";
    private TextView view;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        view = new TextView(this);
        view.setTextSize(16);
        view.setPadding(48, 48, 48, 48);
        setContentView(view);

        Intent it = getIntent();
        String h = it.getStringExtra("host");
        final String host = (h == null || h.length() == 0) ? "192.168.110.228" : h;
        final int port = it.getIntExtra("port", 39000);
        String m = it.getStringExtra("mode");
        final boolean inputMode = m != null && m.equals("input");
        final String head = "NYCDesk Android Probe\n"
                + "model=" + Build.MODEL + "\n"
                + "android=" + Build.VERSION.RELEASE + " (sdk " + Build.VERSION.SDK_INT + ")\n"
                + "abi=" + abi() + "\n"
                + "mode=" + (inputMode ? "input" : "tls") + "\n"
                + "target=" + host + ":" + port + "\n\n";
        if (inputMode) {
            // 联调期间保持亮屏，避免 Activity 被息屏流程挂起
            getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        }
        view.setText(head + (inputMode ? "input send ..." : "TLS 1.3 handshake ..."));
        Log.i(TAG, "START " + head.replace('\n', ';'));
        new Thread(new Runnable() {
            @Override
            public void run() {
                final String result = inputMode ? InputProbe.run(host, port) : probe(host, port);
                Log.i(TAG, result);
                runOnUiThread(new Runnable() {
                    @Override
                    public void run() {
                        view.setText(head + result);
                    }
                });
            }
        }, inputMode ? "input-probe" : "tls-probe").start();
    }

    private static String abi() {
        return Build.SUPPORTED_ABIS.length > 0 ? Build.SUPPORTED_ABIS[0] : "?";
    }

    private String probe(String host, int port) {
        SSLSocket socket = null;
        try {
            CertificateFactory cf = CertificateFactory.getInstance("X.509");
            InputStream in = getAssets().open("ca.pem");
            X509Certificate ca = (X509Certificate) cf.generateCertificate(in);
            in.close();

            KeyStore store = KeyStore.getInstance(KeyStore.getDefaultType());
            store.load(null, null);
            store.setCertificateEntry("nycdesk-ca", ca);
            TrustManagerFactory tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
            tmf.init(store);

            SSLContext ctx = SSLContext.getInstance("TLS");
            ctx.init(null, tmf.getTrustManagers(), null);
            socket = (SSLSocket) ctx.getSocketFactory().createSocket();
            socket.connect(new InetSocketAddress(host, port), 6000);
            socket.setSoTimeout(6000);
            socket.setEnabledProtocols(new String[] {"TLSv1.3"});
            SSLParameters params = socket.getSSLParameters();
            params.setEndpointIdentificationAlgorithm("HTTPS");
            socket.setSSLParameters(params);
            socket.startHandshake();

            return "RESULT=OK host=" + host + ":" + port
                    + " proto=" + socket.getSession().getProtocol()
                    + " cipher=" + socket.getSession().getCipherSuite();
        } catch (Exception e) {
            return "RESULT=FAIL " + e.getClass().getSimpleName() + ": " + e.getMessage();
        } finally {
            if (socket != null) {
                try {
                    socket.close();
                } catch (Exception ignored) {
                }
            }
        }
    }
}
