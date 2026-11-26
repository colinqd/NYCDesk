// 命令 signtool：信令调试客户端，把每次请求的回包原样打印成单行 JSON，供 shell 脚本断言。
//
// 子命令：register | lookup | connect | candidate | ping | bye
// 设计要点：
//   - 每条子命令一条连接（服务端无状态，设备身份由 device_id 显式携带）；
//   - 不做任何「美化输出」——脚本要 grep，人能读的版本交给 jq；
//   - 失败也用同一格式打印（服务端会回 ERROR 消息），退出码只反映「连不上/读写失败」；
//   - bye 是唯一有状态的子命令：它要证明「服务端真的把连接关掉了」（QA F9）。
//
// NYCD-30：信令地址不再写死。`--addr` 省略时按「端点配置」（内置默认 < `--endpoint-config`
// 文件）解析出 host:port，pins 也在同一份配置里（docs/endpoint-config.md）。
// 三者绑在一个端点对象里：换地址就必须同时换 pin，否则握手必然 TLS_PIN_MISMATCH。
//
// P1-1 增补：TLS 1.3 客户端能力（`--tls-ca` / `--tls-pin` / `--tls-server-name`）。
//   - **没有 `--tls-insecure`**：那等于给生产留一个「跳过证书校验」的开关，
//     总有一天会出现在某个运维脚本里。要连自签服务端，就 `--tls-ca` 把它的
//     CA 交给客户端（链校验 + SPKI 固定两道都过），这比"跳过校验只比对 pin"更强。
//   - pin 不匹配时打印 `TLS_PIN_MISMATCH` 且 **映射到协议错误码 AUTH_FAILED**，
//     退出码 3（与"连不上"的 1 区分）：脚本据此可以断言"是被安全策略拒掉，\n//     不是网络问题"。
package main

import (
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"net"
	"os"
	"strings"
	"time"

	"nycdesk/signaling/internal/app"
	"nycdesk/signaling/internal/endpointconfig"
	"nycdesk/signaling/internal/protocol"
	"nycdesk/signaling/internal/secure"
	"nycdesk/signaling/internal/wire"
)

// 退出码。脚本用这三档区分「业务成功」「连不上/读写失败」「被 TLS 策略拒绝」。
const (
	exitOK           = 0
	exitTransport    = 1
	exitUsage        = 2
	exitTLSRejection = 3
)

// dialTimeout 单次建连+握手超时。
const dialTimeout = 5 * time.Second

// closeWriter 支持半关闭（只关写方向）的连接。
//
// 为什么不用类型断言到 *net.TCPConn：TLS 连接是 *tls.Conn，它同样有 CloseWrite
// （发 close_notify）。用一个接口把两种承载统一起来，bye 的编排代码就只有一份。
type closeWriter interface {
	CloseWrite() error
}

// dial 建一条就绪的连接：建连（可选 TLS 1.3 握手）+ 按承载完成握手（NDJSON 无握手，WS 要 101）。
//
// 为什么两个返回值：bye 需要底层连接做半关闭，而业务只需要 wire.Conn。
// 承载名直接用 app 里的常量，避免「脚本传 ws、工具认 websocket」这种拼写漂移。
func dial(addr, transport string, clientTLS *tls.Config) (net.Conn, wire.Conn, error) {
	conn, err := openConn(addr, clientTLS)
	if err != nil {
		return nil, nil, err
	}
	switch transport {
	case app.TransportNDJSON:
		return conn, wire.NewNDJSON(conn), nil
	case app.TransportWS:
		client, wsErr := wire.NewWebSocketClient(conn, wire.WSClientOptions{Host: addr})
		if wsErr != nil {
			return nil, nil, errors.Join(wsErr, conn.Close())
		}
		return conn, client, nil
	default:
		return nil, nil, errors.Join(fmt.Errorf("signtool: 未知承载 %q（支持 %s | %s）",
			transport, app.TransportNDJSON, app.TransportWS), conn.Close())
	}
}

// openConn 建立裸连接：clientTLS 为 nil 走明文，否则走 TLS 1.3 + pin 校验。
func openConn(addr string, clientTLS *tls.Config) (net.Conn, error) {
	if clientTLS == nil {
		conn, err := net.DialTimeout("tcp", addr, dialTimeout)
		if err != nil {
			return nil, err
		}
		return conn, nil
	}
	return wire.DialTLS(addr, clientTLS, dialTimeout)
}

func roundTrip(addr, transport string, clientTLS *tls.Config, id protocol.MsgID, body any) ([]byte, error) {
	conn, client, err := dial(addr, transport, clientTLS)
	if err != nil {
		return nil, err
	}
	defer func() { _ = conn.Close() }()

	envelope, err := app.NewEnvelope(id, body)
	if err != nil {
		return nil, err
	}
	raw, err := json.Marshal(envelope)
	if err != nil {
		return nil, err
	}
	if err := client.WriteMessage(raw); err != nil {
		return nil, err
	}
	_ = conn.SetReadDeadline(time.Now().Add(10 * time.Second))
	return client.ReadMessage()
}

// bye 执行一次「真的再见」：连上 → 发一条 ping 确认链路活着 → 半关闭（发 FIN/close_notify）
// → 服务端读到 EOF 后关闭自己那一侧 → 我们读到 EOF/重置才算成功。
//
// 为什么不能只 print 一行 JSON（第一版就是这样）：那条路径什么都没验证——
// 服务端有没有收到 FIN、有没有主动关连接，全部靠「进程退出时 OS 顺手关掉」蒙混过去。
// 返回进程退出码：0 成功，1 失败（脚本据此断言）。
func bye(addr, transport string, clientTLS *tls.Config) int {
	conn, client, err := dial(addr, transport, clientTLS)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 连接 %s 失败：%v\n", addr, err)
		return exitTLSFailure(err)
	}
	defer func() { _ = conn.Close() }()

	envelope, err := app.NewEnvelope(protocol.MsgSignalingPing, protocol.SignalingPing{
		Nonce: 1, SentAtMs: uint64(time.Now().UnixMilli()),
	})
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 打包失败：%v\n", err)
		return exitTransport
	}
	raw, err := json.Marshal(envelope)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 序列化失败：%v\n", err)
		return exitTransport
	}
	if err := client.WriteMessage(raw); err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 发送失败：%v\n", err)
		return exitTransport
	}
	_ = conn.SetReadDeadline(time.Now().Add(10 * time.Second))
	if _, err := client.ReadMessage(); err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 没等到 ping_reply：%v\n", err)
		return exitTransport
	}

	half, ok := conn.(closeWriter)
	if !ok {
		fmt.Fprintf(os.Stderr, "signtool bye 需要支持半关闭的连接（*net.TCPConn / *tls.Conn），实际 %T\n", conn)
		return exitTransport
	}
	started := time.Now()
	if err := half.CloseWrite(); err != nil {
		fmt.Fprintf(os.Stderr, "signtool bye 半关闭失败：%v\n", err)
		return exitTransport
	}
	_ = conn.SetReadDeadline(time.Now().Add(5 * time.Second))
	_, readErr := client.ReadMessage()
	if readErr == nil {
		fmt.Fprintln(os.Stderr, "signtool bye 失败：半关闭后服务端仍能发消息（没有收尾）")
		return exitTransport
	}
	var netErr net.Error
	if errors.As(readErr, &netErr) && netErr.Timeout() {
		fmt.Fprintf(os.Stderr, "signtool bye 失败：5s 内服务端没有关闭连接（%v）\n", readErr)
		return exitTransport
	}
	fmt.Printf("{\"bye\":true,\"server_closed\":true,\"elapsed_ms\":%d}\n", time.Since(started).Milliseconds())
	return exitOK
}

// exitTLSFailure 把建连/握手错误映射成退出码，并在 pin 不匹配时输出可 grep 的 JSON。
//
// 输出的 `code` 是**协议错误码** AUTH_FAILED（语义：对端身份不被接受），
// `detail` 才是传输层分类 TLS_PIN_MISMATCH。这样脚本不必理解 TLS 细节，
// 也能与业务层的 AUTH_FAILED 处理路径合并。
func exitTLSFailure(err error) int {
	failure := wire.StatusFromTLSError(err)
	if failure.Code == "" {
		return exitTransport
	}
	fmt.Fprintf(os.Stderr, "signtool tls_failure code=%s detail=%s\n", failure.Code, failure.Detail)
	if failure.Code == wire.FailurePinMismatch {
		payload := map[string]any{
			"id":      int(protocol.MsgSignalingError),
			"code":    string(protocol.ErrorAuthFailed),
			"detail":  failure.Code,
			"message": failure.Detail,
		}
		if encoded, marshalErr := json.Marshal(payload); marshalErr == nil {
			fmt.Println(string(encoded))
		}
		return exitTLSRejection
	}
	return exitTransport
}

// clientTLSFromFlags 用 flag 值构造客户端 tls.Config；未配置则返回 (nil, nil) 表示明文。
func clientTLSFromFlags(caFile, pinCSV, serverName string) (*tls.Config, error) {
	if caFile == "" && pinCSV == "" {
		return nil, nil // 明文模式：与 P0 行为完全一致（回归路径）
	}
	pins, err := secure.ParsePins(pinCSV)
	if err != nil {
		return nil, err
	}
	var caPEM []byte
	if caFile != "" {
		caPEM, err = os.ReadFile(caFile)
		if err != nil {
			return nil, fmt.Errorf("读取 --tls-ca 失败：%w", err)
		}
	}
	return secure.NewClientConfig(secure.ClientConfig{
		Pins:       pins,
		RootCAPEM:  caPEM,
		ServerName: serverName,
	})
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "用法: signtool <register|lookup|connect|candidate|ping|bye> [flags]")
		os.Exit(exitUsage)
	}
	command := os.Args[1]
	flags := flag.NewFlagSet(command, flag.ExitOnError)
	addr := flags.String("addr", "", "信令服务器地址 host:port（省略则按端点配置解析）")
	endpointConfigPath := flags.String("endpoint-config", "",
		"端点配置文件路径（省略则用内置默认 signal.aisvr.asia:3000）")
	deviceID := flags.String("device-id", "signtool-device", "设备标识")
	code := flags.String("code", "", "配对码")
	sessionID := flags.String("session-id", "sess-signtool", "会话标识")
	port := flags.Int("port", 5000, "候选端口")
	proto := flags.String("proto", "udp", "候选传输协议")
	priority := flags.Uint("priority", 1, "候选优先级")
	nonce := flags.Uint64("nonce", 1, "ping 随机数")
	transport := flags.String("transport", app.TransportNDJSON, "承载：ndjson | ws")
	tlsCA := flags.String("tls-ca", "", "信任的 CA/自签证书 PEM（配合 --tls-pin 使用；不给则明文）")
	tlsPin := flags.String("tls-pin", "",
		"服务端 SPKI SHA-256 固定值，逗号分隔支持轮换；格式：64 位 hex（推荐）或 b64:<base64>")
	tlsServerName := flags.String("tls-server-name", "", "TLS 校验用的主机名（默认取 --addr 的 host）")
	// 设备公钥（P2.1）：`-pub-key-hex` 让脚本能把**真实**设备公钥（Windows CNG / Android
	// Keystore 产出的 SPKI DER）搬到 wire 上。不给时 register 沿用原来的字面量
	// （既有冒烟脚本依赖它），connect 则不带 pub_key（服务端按"不做 TOFU 绑定"处理）。
	pubKeyHex := flags.String("pub-key-hex", "", "register/connect 携带的设备公钥（DER SPKI 的 hex）")
	registerPubKeyHex := flags.String("register-pub-key-hex", "", "tofu：register 时携带的公钥 hex")
	connectPubKeyHex := flags.String("connect-pub-key-hex", "", "tofu：connect 时携带的公钥 hex")
	targetID := flags.String("target-id", "", "tofu：connect 的目标设备 id")
	_ = flags.Parse(os.Args[2:])

	// 端点解析：命令行地址（最高）> 配置文件 > 内置默认。任何一层非法都直接退出，
	// 不做「坏了就退到下一层」的静默回退。
	target, resolveErr := endpointconfig.ResolveAt(time.Now(), endpointconfig.Options{
		FilePath: *endpointConfigPath,
		CLIAddr:  *addr,
	})
	if resolveErr != nil {
		fmt.Fprintf(os.Stderr, "signtool 端点配置错误：%v\n", resolveErr)
		os.Exit(exitUsage)
	}
	resolvedAddr := target.Endpoint.Addr()
	// 只报来源与条数：pin 值本身不上日志（secret 门禁与"别把该伪造哪个公钥的清单打进日志"同理）。
	fmt.Fprintf(os.Stderr, "signtool 端点=%s 来源=%s pin来源=%s pin数=%d 配置版本=%d\n",
		resolvedAddr, target.Source, target.PinSource, len(target.Endpoint.Pins), target.Version)

	// pin 优先取 `--tls-pin`；没给则由端点配置提供（只在走 TLS 时才有意义）。
	pinCSV := *tlsPin
	if pinCSV == "" && *tlsCA != "" {
		pinCSV = strings.Join(target.Endpoint.Pins, ",")
	}
	clientTLS, tlsErr := clientTLSFromFlags(*tlsCA, pinCSV, *tlsServerName)
	if tlsErr != nil {
		fmt.Fprintf(os.Stderr, "signtool TLS 参数错误：%v\n", tlsErr)
		os.Exit(exitUsage)
	}

	// bye 有自己的连接编排（要观察服务端是否回关），不参与下面的「一请求一连接」流程。
	if command == "bye" {
		os.Exit(bye(resolvedAddr, *transport, clientTLS))
	}
	// tofu 同样要两条请求共用一个连接：服务端的 TOFU 判定要求 connect 与 register 在同一条
	// 连接上（peer.Device 只在 register 之后才有值），分两条连接测不出真实语义。
	if command == "tofu" {
		os.Exit(tofuCheck(*addr, *transport, clientTLS, *deviceID, *targetID, *sessionID,
			*registerPubKeyHex, *connectPubKeyHex))
	}

	var messageID protocol.MsgID
	var body any
	switch command {
	case "register":
		messageID = protocol.MsgSignalingRegister
		key, keyErr := keyBytes(*pubKeyHex, []byte("signtool-pubkey"))
		if keyErr != nil {
			fmt.Fprintf(os.Stderr, "signtool -pub-key-hex 非法：%v\n", keyErr)
			os.Exit(exitUsage)
		}
		body = protocol.SignalingRegister{
			DeviceID:     *deviceID,
			PubKey:       key,
			Candidates:   []protocol.Candidate{{Addr: "127.0.0.1", Port: uint16(*port), Proto: *proto, Kind: "host", Priority: uint32(*priority)}},
			Capabilities: []string{"h264"},
			Profile:      "office",
		}
	case "lookup":
		messageID = protocol.MsgSignalingLookup
		body = protocol.SignalingLookup{Code: *code, RequesterAddr: "127.0.0.1"}
	case "connect":
		messageID = protocol.MsgSignalingConnect
		connectBody := protocol.SignalingConnect{SessionID: *sessionID, DeviceID: *deviceID, RemoteAddr: "127.0.0.1"}
		if *pubKeyHex != "" {
			key, keyErr := keyBytes(*pubKeyHex, nil)
			if keyErr != nil {
				fmt.Fprintf(os.Stderr, "signtool -pub-key-hex 非法：%v\n", keyErr)
				os.Exit(exitUsage)
			}
			connectBody.PubKey = key
		}
		body = connectBody
	case "candidate":
		messageID = protocol.MsgSignalingCandidate
		body = protocol.SignalingCandidate{
			SessionID: *sessionID, Addr: "127.0.0.1", Port: uint16(*port),
			Proto: *proto, Kind: "host", Priority: uint32(*priority),
		}
	case "ping":
		messageID = protocol.MsgSignalingPing
		body = protocol.SignalingPing{Nonce: *nonce, SentAtMs: uint64(time.Now().UnixMilli())}
	default:
		fmt.Fprintf(os.Stderr, "未知子命令：%s\n", command)
		os.Exit(exitUsage)
	}

	reply, err := roundTrip(resolvedAddr, *transport, clientTLS, messageID, body)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool %s 失败：%v\n", command, err)
		os.Exit(exitTLSFailure(err))
	}
	fmt.Println(string(reply))

	// lookup 额外打两行：真实设备公钥的 hex 与其 SHA-256。
	// 为什么要多打这两行：脚本要拿**线上那串字节**去和 host 自己打印的指纹比对，
	// 从 JSON 里再抠一次 base64 等于在脚本里实现第二份解码。
	if command == "lookup" {
		var decoded protocol.SignalingLookupReply
		var envelope app.Envelope
		if err := json.Unmarshal(reply, &envelope); err == nil {
			if err := json.Unmarshal(envelope.Body, &decoded); err == nil {
				sum := sha256.Sum256(decoded.Device.PubKey)
				fmt.Printf("lookup_pub_key_hex=%s\n", hex.EncodeToString(decoded.Device.PubKey))
				fmt.Printf("lookup_pub_key_sha256=%s\n", hex.EncodeToString(sum[:]))
			}
		}
	}
}

// keyBytes 解析 -pub-key-hex；空串时用 fallback（nil 表示"不带这个字段"）。
func keyBytes(text string, fallback []byte) ([]byte, error) {
	if text == "" {
		return fallback, nil
	}
	raw, err := hex.DecodeString(text)
	if err != nil {
		return nil, err
	}
	if len(raw) == 0 {
		return nil, fmt.Errorf("解析结果为空")
	}
	return raw, nil
}

// tofuCheck 在**同一条连接**上先 register 再 connect，把两条回包原样打印。
//
// 这是 TOFU 的唯一可复现测法：服务端要求 connect 携带的 pub_key 与"这条连接注册时的公钥"
// 逐字节相同，且请求方必须已注册（registry/peer.go:122-134）。分成两条连接就只能测到
// "请求方未注册 → AUTH_FAILED"，测不到真正的比对。
func tofuCheck(addr, transport string, clientTLS *tls.Config, viewerID, targetID, sessionID,
	registerKeyHex, connectKeyHex string) int {
	if viewerID == "" || targetID == "" {
		fmt.Fprintf(os.Stderr, "signtool tofu 需要 -device-id（请求方）与 -target-id（目标设备）\n")
		return exitUsage
	}
	registerKey, err := keyBytes(registerKeyHex, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool tofu -register-pub-key-hex 非法：%v\n", err)
		return exitUsage
	}
	connectKey, err := keyBytes(connectKeyHex, nil)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool tofu -connect-pub-key-hex 非法：%v\n", err)
		return exitUsage
	}

	conn, client, err := dial(addr, transport, clientTLS)
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool tofu 连接 %s 失败：%v\n", addr, err)
		return exitTLSFailure(err)
	}
	defer func() { _ = conn.Close() }()

	registerReply, err := requestOn(conn, client, protocol.MsgSignalingRegister,
		protocol.SignalingRegister{DeviceID: viewerID, PubKey: registerKey})
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool tofu register 失败：%v\n", err)
		return exitTransport
	}
	fmt.Printf("tofu_register=%s\n", registerReply)

	connectReply, err := requestOn(conn, client, protocol.MsgSignalingConnect,
		protocol.SignalingConnect{SessionID: sessionID, DeviceID: targetID, PubKey: connectKey})
	if err != nil {
		fmt.Fprintf(os.Stderr, "signtool tofu connect 失败：%v\n", err)
		return exitTransport
	}
	fmt.Printf("tofu_connect=%s\n", connectReply)
	return exitOK
}

// requestOn 在既有连接上发一条请求并读一条回包（tofu 用；一请求一连接的子命令走 roundTrip）。
func requestOn(conn net.Conn, client wire.Conn, id protocol.MsgID, body any) ([]byte, error) {
	envelope, err := app.NewEnvelope(id, body)
	if err != nil {
		return nil, err
	}
	raw, err := json.Marshal(envelope)
	if err != nil {
		return nil, err
	}
	if err := client.WriteMessage(raw); err != nil {
		return nil, err
	}
	_ = conn.SetReadDeadline(time.Now().Add(10 * time.Second))
	return client.ReadMessage()
}
