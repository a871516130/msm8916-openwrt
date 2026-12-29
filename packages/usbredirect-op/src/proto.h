/*
 * usbredirect 共享协议定义（op-server / pc-agent 共用）
 *
 * 传输模型（反向 USB/IP，自研控制协议）：
 *   PC 主动连 OP —— 控制通道 OP:CTRL_PORT
 *   OP 接受，ATTACH_REQ 由 PC 发起
 *   OP 分配数据端口 Di（PC 连）+ 内部端口 Ii（vhci attach 连 127.0.0.1:Ii）
 *   op-server 在 Ii↔Di 之间双向 relay（桥接），vhci 与 usbip-host 的
 *   USB/IP 线协议在隧道中透明穿行，两端都不解析。
 */
#ifndef USBR_PROTO_H
#define USBR_PROTO_H

#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "platform.h"   /* usbr_read/usbr_write：Linux=read/write，Windows=recv/send */

#ifndef USBR_CTRL_PORT
#define USBR_CTRL_PORT    20800
#endif
#ifndef USBR_DATA_PORT_BASE
#define USBR_DATA_PORT_BASE 20801
#endif
#ifndef USBR_II_PORT_BASE
#define USBR_II_PORT_BASE   21001
#endif

/* 消息类型 */
enum {
	MSG_HELLO      = 0x01,
	MSG_HELLO_ACK  = 0x02,
	MSG_REG        = 0x03,
	MSG_SLOT_ACK   = 0x04,
	MSG_ATTACH_REQ = 0x05,
	MSG_ATTACH_ACK = 0x06,
	MSG_ATTACH_DONE= 0x07,
	MSG_DETACH_REQ = 0x08,
	MSG_UNREG      = 0x09,
	MSG_ERROR      = 0x0A,
	MSG_DEVLIST_REQ = 0x0B,   /* PC→OP 方向B：请求 OP 设备列表 */
	MSG_DEVLIST_REP = 0x0C,   /* OP→PC：OP 设备列表 */
	MSG_SELECT_REQ  = 0x0D,   /* PC→OP 方向B：选择 OP 设备重定向 */
	MSG_SELECT_ACK  = 0x0E,   /* OP→PC：SELECT 确认 {Di,Ii_n} */
	MSG_PING        = 0x0F,   /* PC→OP 心跳 */
	MSG_PONG        = 0x10,   /* OP→PC 心跳应答 {remaining_slots:u8} */
	/* 转发/打洞（relay-only）信令：打洞优先、失败回落 OP 转发 */
	MSG_JOIN_REQ    = 0x11,   /* PC→OP：中继登记 {role:u8,key:str,devinfo:str,hole_port:u16} */
	MSG_JOIN_ACK    = 0x12,   /* OP→PC：登记确认 {status:u8, relay_port:u16, di:u16} */
	MSG_HOLE_PUNCH  = 0x13,   /* OP→PC：下发对端地址促其打洞 {peer_ip:str,peer_port:u16,my_port:u16} */
	MSG_HOLE_RESULT = 0x14,   /* PC→OP：打洞结果 {ok:u8} */
};

/* 数据方向（HELLO 声明，握手时确定本次会话方向） */
enum {
	DIR_PC_TO_OP = 0,   /* 反向：PC 设备 → OP（OP vhci 呈现）*/
	DIR_OP_TO_PC = 1,   /* 正向：OP 设备 → PC（OP 列列表，PC 选择）*/
};

/* HELLO_ACK payload：u8 server_mode（服务端在握手时告知运行模式，PC 据此决定后续流程） */
enum {
	OP_SERVER_VHCI  = 0,   /* 默认：OP vhci 呈现设备（反向重定向，会回 ATTACH_DONE） */
	OP_SERVER_RELAY = 1,   /* relay-only：OP 纯字节中间人，不挂 vhci，无 ATTACH_DONE */
};

/* 转发/打洞角色（JOIN_REQ.role）：中继模式下手握时声明身份 */
enum {
	RELAY_ROLE_SERVER = 0,   /* 服务端 = 真实 USB 设备生产者（libusb stub） */
	RELAY_ROLE_CLIENT = 1,   /* 客户端 = 接收者（vhci/usbip attach） */
};

/* JOIN_ACK.status */
enum {
	JOIN_WAITING  = 0,   /* 已登记，等待对端输入相同密钥 */
	JOIN_PAIRED   = 1,   /* 对端已到且密钥匹配，可打洞 */
	JOIN_FALLBACK = 2,   /* 打洞失败/超时，回落 OP 转发（relay_port/di 有效） */
};

/* 转发/打洞模式（客户端经心跳 PING 上传当前模式/角色，OP 据此触发回落） */
enum {
	RELAY_MODE_PUNCH = 0,   /* 尝试 P2P 打洞 */
	RELAY_MODE_FALLBACK = 1, /* 已请求/处于 OP 转发回落 */
};

/* ---- 字节序 helper（小端）---- */
static inline void p_u16(uint8_t *p, uint16_t v){p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8);}
static inline void p_u32(uint8_t *p, uint32_t v){p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8);
                                                 p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);}
static inline uint16_t g_u16(const uint8_t *p){return (uint16_t)p[0]|((uint16_t)p[1]<<8);}
static inline uint32_t g_u32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|
                                               ((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}

/* str = [u8 len][bytes]，len>255 截断。返回写入字节数。 */
static inline size_t p_str(uint8_t *p, const char *s)
{
	size_t l = strlen(s);
	if (l > 255)
		l = 255;
	p[0] = (uint8_t)l;
	memcpy(p + 1, s, l);
	return l + 1;
}
static inline size_t s_str(const uint8_t *p, char *out, size_t max)
{
	size_t l = p[0];
	if (l >= max)
		l = max - 1;
	memcpy(out, p + 1, l);
	out[l] = 0;
	return l + 1;
}

/* ---- 完整读写 ---- */
static inline int write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = buf;
	while (len > 0) {
		ssize_t w = usbr_write(fd, p, len);
		if (w <= 0)
			return -1;
		p += w;
		len -= w;
	}
	return 0;
}
static inline int read_all(int fd, void *buf, size_t len)
{
	uint8_t *p = buf;
	while (len > 0) {
		ssize_t r = usbr_read(fd, p, len);
		if (r <= 0)
			return -1;
		p += r;
		len -= r;
	}
	return 0;
}

/* ---- 帧：[u32 len][u8 type][payload] ---- */
static inline int frame_write(int fd, uint8_t type, const uint8_t *p, uint32_t len)
{
	uint8_t hdr[5];
	p_u32(hdr, len);
	hdr[4] = type;
	if (write_all(fd, hdr, 5) < 0)
		return -1;
	if (len > 0 && write_all(fd, p, len) < 0)
		return -1;
	return 0;
}
static inline int frame_read(int fd, uint8_t *type, uint8_t *p, uint32_t max, uint32_t *len)
{
	uint8_t hdr[5];
	if (read_all(fd, hdr, 5) < 0)
		return -1;
	*len = g_u32(hdr);
	*type = hdr[4];
	if (*len > max)
		return -1;
	if (*len > 0 && read_all(fd, p, *len) < 0)
		return -1;
	return 0;
}

#endif /* USBR_PROTO_H */