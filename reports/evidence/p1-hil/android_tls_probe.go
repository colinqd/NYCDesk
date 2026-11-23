// Android TLS 1.3 探针（仅测试用，不属于产品代码）。
// 构建：GOOS=android GOARCH=arm64 CGO_ENABLED=1 \
//   CC=<NDK>/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android33-clang.cmd \
//   go build -buildmode=pie -trimpath -ldflags "-s -w" -o tlsprobe_android_arm64 main.go
// 推送：adb push tlsprobe_android_arm64 /data/local/tmp/ && adb shell chmod 755 /data/local/tmp/tlsprobe_android_arm64
// 运行：adb shell /data/local/tmp/tlsprobe_android_arm64 <host:port> <serverName> <ca.pem>
package main

import (
	"crypto/tls"
	"crypto/x509"
	"fmt"
	"net"
	"os"
	"time"
)

func main() {
	if len(os.Args) < 4 {
		fmt.Println("usage: probe <addr> <serverName> <caFile>")
		os.Exit(2)
	}
	addr, serverName, caFile := os.Args[1], os.Args[2], os.Args[3]
	pem, err := os.ReadFile(caFile)
	if err != nil {
		fmt.Printf("RESULT=FAIL read_ca err=%v\n", err)
		os.Exit(1)
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(pem) {
		fmt.Println("RESULT=FAIL parse_ca")
		os.Exit(1)
	}
	d := &net.Dialer{Timeout: 5 * time.Second}
	raw, err := d.Dial("tcp", addr)
	if err != nil {
		fmt.Printf("RESULT=FAIL dial err=%v\n", err)
		os.Exit(1)
	}
	defer raw.Close()
	tc := tls.Client(raw, &tls.Config{
		MinVersion: tls.VersionTLS13,
		ServerName: serverName,
		RootCAs:    pool,
	})
	tc.SetDeadline(time.Now().Add(5 * time.Second))
	if err := tc.Handshake(); err != nil {
		fmt.Printf("RESULT=FAIL handshake err=%v\n", err)
		os.Exit(1)
	}
	st := tc.ConnectionState()
	fmt.Printf("RESULT=OK addr=%s sni=%s ver=%x cipher=%s\n", addr, serverName, st.Version, tls.CipherSuiteName(st.CipherSuite))
	for _, c := range st.PeerCertificates {
		fmt.Printf("PEER subject=%s dns=%v ips=%v\n", c.Subject.CommonName, c.DNSNames, c.IPAddresses)
	}
}
