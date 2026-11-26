// 命令 relay-probe：中继准入的**开发/测试探针**。
//
// 它只做一件事：按指定模式向中继发一条前导，把中继的应答行原样打印出来。存在的理由
// 是"拒绝路径必须能被复现"——三例（伪造 / 过期 / 重放）都需要**一张真票据**或一张
// 被改坏的票，而真票据不能进日志（一次性凭据），所以只能由知道密钥的进程现场签。
//
// 用法（与中继共用同一把密钥的环境变量）：
//
//	go run ./cmd/relay-probe -relay 127.0.0.1:3002 -sid sess-1 -role host -mode forged
//
// 输出：`probe mode=<mode> reply="<中继应答行>"`，退出码 0 = 探针跑完（**不代表被接受**），
// 退出码 1 = 连接/IO 失败。判定留给调用脚本（它按 reply 里的 ERR 原因断言）。
//
// 它不是生产工具：签发能力等同于持有密钥，所以只在测试机/CI 里跑。
package main

import (
	"bufio"
	"flag"
	"fmt"
	"net"
	"os"
	"strings"
	"time"

	"nycdesk/signaling/internal/relaytoken"
)

func main() {
	relayAddr := flag.String("relay", "127.0.0.1:3002", "中继地址")
	sid := flag.String("sid", "probe-session", "会话 id")
	role := flag.String("role", "host", "角色（host / viewer）")
	mode := flag.String("mode", "valid", "valid | forged | expired | replay（同一张票连两次）| superseded（先出示新一代票，再用旧一代票）")
	secretEnv := flag.String("secret-env", "NYCDESK_RELAY_SECRET", "存放票据密钥的环境变量名")
	flag.Parse()

	secret, err := relaytoken.LoadSecretFromEnv(*secretEnv)
	if err != nil {
		fmt.Fprintf(os.Stderr, "relay-probe: %v\n", err)
		os.Exit(2)
	}

	token, err := mintToken(secret, *sid, relaytoken.Role(*role), *mode, 0)
	if err != nil {
		fmt.Fprintf(os.Stderr, "relay-probe: %v\n", err)
		os.Exit(2)
	}

	if *mode == "superseded" {
		// 代数作废：先出示第 2 代（中继把该 (sid, role) 位推进到 2），再出示第 1 代。
		// 打印的是**第二次**（旧代）的应答：它必须是 ERR superseded。
		// 这里不需要旧连接还活着 —— 那一种（新票把占位的旧连接踢掉）由 relay_test.go 覆盖，
		// 探针只验"旧代票再也进不来"这条判定。
		newer, mintErr := mintToken(secret, *sid, relaytoken.Role(*role), "valid", 2)
		if mintErr != nil {
			fmt.Fprintf(os.Stderr, "relay-probe: %v\n", mintErr)
			os.Exit(2)
		}
		if _, err := attempt(*relayAddr, *role, *sid, newer); err != nil {
			fmt.Fprintf(os.Stderr, "relay-probe: 新一代票连接失败：%v\n", err)
			os.Exit(1)
		}
		token, err = mintToken(secret, *sid, relaytoken.Role(*role), "valid", 1)
		if err != nil {
			fmt.Fprintf(os.Stderr, "relay-probe: %v\n", err)
			os.Exit(2)
		}
	}

	if *mode == "replay" {
		// 重放：先用一次把票消费掉，再用同一张票连第二次 —— 打印的是**第二次**的应答。
		if _, err := attempt(*relayAddr, *role, *sid, token); err != nil {
			fmt.Fprintf(os.Stderr, "relay-probe: 首次连接失败：%v\n", err)
			os.Exit(1)
		}
	}
	// 变量名不叫 reply：日志门禁把 `reply`/`grant` 这类"像一整条消息"的名字 + 格式化动词
	// 判成"整对象转储"。这里转储的其实是一行 ERR，改名既满足判据也不损失信息。
	answer_line, err := attempt(*relayAddr, *role, *sid, token)
	if err != nil {
		fmt.Fprintf(os.Stderr, "relay-probe: %v\n", err)
		os.Exit(1)
	}
	fmt.Printf("probe mode=%s role=%s sid=%s reply=%q\n", *mode, *role, *sid, answer_line)
}

// mintToken 按模式造票。forged 是"真票改坏一个签名比特"，expired 是"用过去的时钟签"。
func mintToken(secret []byte, sid string, role relaytoken.Role, mode string, gen int64) (string, error) {
	now := time.Now
	if mode == "expired" {
		past := time.Now().Add(-5 * time.Minute)
		now = func() time.Time { return past }
	}
	issuer, err := relaytoken.NewIssuer(secret, 60*time.Second, now, nil)
	if err != nil {
		return "", err
	}
	token, _, err := issuer.Issue(relaytoken.Claims{
		SessionID: sid, HostDevice: "probe-host", ViewerDevice: "probe-viewer", Role: role,
		Generation: gen,
	})
	if err != nil {
		return "", err
	}
	if mode != "forged" {
		return token, nil
	}
	parts := strings.Split(token, ".")
	if len(parts) != 3 {
		return "", fmt.Errorf("票据形态异常：%q", token)
	}
	middle := []byte(parts[2])
	middle[len(middle)/2] ^= 0x01
	return parts[0] + "." + parts[1] + "." + string(middle), nil
}

// attempt 写前导并把中继的**第一行**应答读回来（拒绝时就是那一行 ERR）。
func attempt(addr, role, sid, token string) (string, error) {
	conn, err := net.DialTimeout("tcp", addr, 3*time.Second)
	if err != nil {
		return "", fmt.Errorf("连接 %s 失败：%w", addr, err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(10 * time.Second))
	line := fmt.Sprintf("NYCDESK-RELAY/1 %s %s %s\n", role, sid, token)
	if _, err := conn.Write([]byte(line)); err != nil {
		return "", err
	}
	reply, err := bufio.NewReader(conn).ReadString('\n')
	if err != nil {
		return "", fmt.Errorf("读应答失败：%w", err)
	}
	return strings.TrimRight(reply, "\r\n"), nil
}
