## dw virtual hub

### virtual hub

​	bmc 芯片领域，有一个特别的 usb 控制器，叫做 vhub （virtual hub）。bmc 芯片的 usb 口接入主机后，主机端够看到一个 hub 设备接入进来。在 bmc 芯片内部，可以通过软件的方式，把 hid、msc 等设备接入 hub，主机端能够看到 hub 上接了多个 usb 设备。

​	与正常的 hub 芯片不同的是：

* vhub 无多个下行（站在 hub 芯片的角度） usb 口，所以
* vhub 不能接入真实的 usb 设备（由于无下行口）
* vhub 完全用软件模拟 usb 设备

### 应用场景

​	bmc 芯片有了 vhub，能够通过软件的方式，暴漏多个设备给主机端。这样可以非常灵活，如通过网络远程挂载鼠标、键盘、U 盘等 usb 设备，直接远程操作键盘鼠标，做到在物理层面的键鼠操控。

### 概要设计

​	核心主要围绕 vhub ep map 寄存器展开。通过 ep map 寄存器，可以将 usb 控制器的 32 个物理端点，分配给不通的设备，从而实现多设备共享一个 usb 控制器。

1. 不同的物理端点，不能映射同一逻辑端点，否则出现歧义
2. 物理端点中，遵循奇数为 IN 方向的物理端点，偶数为 OUT 方向
3. 物理端点是单向的，只能当作一个方向使用
4. 物理端点 0，物理端点 1，只接收 0 地址 0 端点的包
4. vhub 同 device 一样，都需要从端点池中申请端点

#### vhub

vhub 用于管理端口状态，提供设备插拔接口。vhub 占用5个物理端点

* 两个：自己的控制端点，用于 ep0 setup 传输
* 一个：中断端点，用户通知 host，端口有变化
* 两个：公共的控制端点，用于接收 0 地址，0 端点的 setup 包。dwc3 默认的物理端点 0 与 物理端点 1

当有一个设备接入时，该设备的端点该怎么分配？如何从端点池中分配端点？一个设备至少需要三个端点：

* 两个：控制端点，用于 ep0 setup 传输
* 一个：数据端点，用户传输具体协议层数据

**endpoint 映射**

一共 32 个物理端点，按照 1：1 映射

**ep_map 寄存器**

一共 30 个 map 寄存器，每个 map 寄存器，占用 4 个字节

| 位图          | 意义                     |
| ------------- | ------------------------ |
| bit0 ~ bit7   | 设备地址                 |
| bit8 ~ bit11  | usb 包中的端点号（0~15） |
| bit12 ~ bit32 | 保留                     |

寄存器映射

| 物理端点 | usb 端点 | ep_map       | 方向 | gadget  ep                             | 地址  |
| -------- | -------- | ------------ | ---- | -------------------------------------- | ----- |
| 0        | 0x0      | null         | null | null                                   | 0     |
| 1        | 0x80     | null         | null | null                                   | 0     |
| 2        | 0x1      | ep_map[0]    | OUT  | random，填入 ep_map 的 ep_num 字段即可 | 1~127 |
| 3        | 0x81     | ep_map[0+15] | IN   | random                                 | 1~127 |
| 4        | 0x2      | ep_map[1]    | OUT  | random                                 | 1~127 |
| 5        | 0x82     | ep_map[1+15] | IN   | random                                 | 1~127 |
| 6        | 0x3      | ep_map[2]    | OUT  | random                                 | 1~127 |
| 7        | 0x83     | ep_map[2+15] | IN   | random                                 | 1~127 |
| 8        | 0x4      | ep_map[3]    | OUT  | random                                 | 1~127 |
| 9        | 0x84     | ep_map[3+15] | IN   | random                                 | 1~127 |
| 10       | 0x5      | ep_map[4]    | OUT  | random                                 | 1~127 |
| 11       | 0x85     | ep_map[4+15] | IN   | random                                 | 1~127 |
| 12       | 0x6      | ep_map[5]    | OUT  | random                                 | 1~127 |
| 13       | 0x86     | ep_map[5+15] | IN   | random                                 | 1~127 |
| 14       | 0x7      | ep_map[6]    | OUT  | random                                 | 1~127 |
| 15       | 0x87     | ep_map[6+15] | IN   | random                                 | 1~127 |
| 16       | 0x8      | ep_map[7]    | OUT  | random                                 | 1~127 |
| 17       | 0x88     | ep_map[7+15] | IN   | random                                 | 1~127 |
| 18       | 0x9      | ep_map[8]    | OUT  | random                                 | 1~127 |
| 19       | 0x89     | ep_map[8+15] | IN   | random                                 | 1~127 |
| 20       | 0xA      | ep_map[9]    | OUT  | random                                 | 1~127 |
| 21       | 0x8A     | ep_map[9+15] | IN   | random                                 | 1~127 |
| 22       | 0xB      | ep_map[10]   | OUT  | random                                 | 1~127 |
| 23       | 0x8B     | ep_map[10+15] | IN  | random                                 | 1~127 |
| 24       | 0xC      | ep_map[11]   | OUT  | random                                 | 1~127 |
| 25       | 0x8C     | ep_map[11+15] | IN  | random                                 | 1~127 |
| 26       | 0xD      | ep_map[12]   | OUT  | random                                 | 1~127 |
| 27       | 0x8D     | ep_map[12+15] | IN  | random                                 | 1~127 |
| 28       | 0xE      | ep_map[13]   | OUT  | random                                 | 1~127 |
| 29       | 0x8E     | ep_map[13+15] | IN  | random                                 | 1~127 |
| 30       | 0xF      | ep_map[14]   | OUT  | random                                 | 1~127 |
| 31       | 0x8F     | ep_map[14+15] | IN  | random                                 | 1~127 |

按照 1:1 映射，端点池所操作的核心对象变为 ep_map 寄存器。每个端点绑定了映射该端点的 map 寄存器，如：

```c
struct ls_vhub_ep
{
	struct usb_ep endpoint;
	struct ls_vhub_ep_map *map;
};
```

**dwc3 vhub 端点特性**

| 物理端点 | 职责                        |
| -------- | --------------------------- |
| 0        | 用于 接收 0 地址 0 端点的包 |
| 1        | 用于 发送 0 地址 0 端点的包 |
| 其他端点 | 用于 接收/发送 具体地址的包 |

所以，对于还未分配地址的设备（包括 hub 自身），该设备的控制传输，都要依赖于物理端点 0 与 1。所以，当主机发送了 set_address 控制传输后，设备要将地址配置到自己的控制端点上，用于 接收/发送 接下来主机发送该地址的 usb 包。但，该 set_address 控制传输的结束，还是需要使用物理端点 0 与 1。

物理端点0 与 1，用于处理所有设备的 0 地址 0 端点的请求。


### 详细设计

#### 目录结构

```
vhub/
├── dev.c       // UDC 实现，usb_add_gadget_udc，处理设备级 EP0 标准请求
├── ep0.c       // 控制端点 EP0 状态机（SETUP → DATA → STATUS）
├── epn.c       // 非控制端点（bulk/interrupt），request 队列、TRB kick、scatter-gather
├── ep_pool.c   // 物理端点池，管理 32 个端点的分配与释放
├── vhub.c      // vhub platform driver，初始化 DWC3 控制器，中断处理，hub 描述符，端口管理
├── vhub.h      // 对外暴露的数据结构
├── vhub_def.h  // DWC3 寄存器偏移、位定义、TRB、event 等核心数据结构
└── scripts/    // 测试脚本（setup_mouse.sh、mouse_test.sh 等）
```





