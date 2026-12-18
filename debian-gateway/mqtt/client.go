package mqtt

import (
	"encoding/json"
	"log"
	"time"

	mqtt "github.com/eclipse/paho.mqtt.golang"
)

// Handler 由 main 提供，处理具体命令（协议/BLE 操作）
type Handler interface {
	OnCommand(cmd Command) (respOk bool)
	// Devices 返回当前已连接的墨水屏（心跳和 list 上报用）
	Devices() []Device
}

type Client struct {
	client    mqtt.Client
	gwID      string
	handler   Handler
	cmdCh     chan Command
	heartbeat chan time.Duration
}

func New(broker, user, pass, clientID, gwID string, handler Handler) *Client {
	c := &Client{
		gwID: gwID, handler: handler,
		cmdCh: make(chan Command, 32), heartbeat: make(chan time.Duration, 4),
	}
	opts := mqtt.NewClientOptions().
		AddBroker(broker).
		SetClientID(clientID).
		SetUsername(user).
		SetPassword(pass).
		SetAutoReconnect(true).
		SetConnectRetry(true).
		SetConnectRetryInterval(3 * time.Second).
		SetKeepAlive(60 * time.Second).
		SetOnConnectHandler(func(cl mqtt.Client) {
			topic := "gw/" + gwID + "/cmd"
			tok := cl.Subscribe(topic, 0, func(_ mqtt.Client, msg mqtt.Message) {
				var cmd Command
				if err := json.Unmarshal(msg.Payload(), &cmd); err != nil {
					log.Printf("[mqtt] bad json: %v", err)
					return
				}
				c.cmdCh <- cmd
			})
			if tok.Wait(); tok.Error() != nil {
				log.Printf("[mqtt] subscribe fail: %v", tok.Error())
			} else {
				log.Printf("[mqtt] subscribed %s", topic)
			}
		})
	c.client = mqtt.NewClient(opts)
	return c
}

func (c *Client) Connect() error {
	tok := c.client.Connect()
	if tok.Wait() && tok.Error() != nil {
		return tok.Error()
	}
	return nil
}

// Run 启动命令 worker + 心跳 goroutine（阻塞）
func (c *Client) Run(initialHB int) {
	go c.worker()
	go c.heartbeatLoop(initialHB)
	select {}
}

func (c *Client) worker() {
	for cmd := range c.cmdCh {
		ok := c.handler.OnCommand(cmd)
		// 服务端按 ack 节奏推流：每个 img_c 分片也必须回 resp，否则 6s 超时后
		// 整帧重发且永远不会下发 img_e，价签就停在半帧不刷新。
		c.PublishResp(cmd.Cmd, ok)
		if cmd.Cmd == "list" {
			c.PublishStatus(c.handler.Devices())
		}
		if cmd.Cmd == "set_hb" {
			c.heartbeat <- clampHB(cmd.Sec)
		}
	}
}

func clampHB(n int) time.Duration {
	if n < 2 { n = 2 }
	if n > 55 { n = 55 }
	return time.Duration(n) * time.Second
}

func (c *Client) heartbeatLoop(sec int) {
	ticker := time.NewTicker(clampHB(sec))
	defer ticker.Stop()
	for {
		select {
		case <-ticker.C:
			c.PublishStatus(c.handler.Devices())
		case d := <-c.heartbeat:
			ticker.Reset(d)
		}
	}
}

func (c *Client) PublishStatus(devices []Device) {
	if devices == nil {
		devices = []Device{}
	}
	b, _ := json.Marshal(Status{Gw: c.gwID, Online: true, Devices: devices})
	c.client.Publish("gw/"+c.gwID+"/status", 0, false, b)
}

func (c *Client) PublishResp(cmd string, ok bool) {
	b, _ := json.Marshal(Resp{Gw: c.gwID, Cmd: cmd, Ok: ok})
	c.client.Publish("gw/"+c.gwID+"/resp", 0, false, b)
}

func (c *Client) Close() {
	if c.client.IsConnected() {
		c.client.Disconnect(250)
	}
}
