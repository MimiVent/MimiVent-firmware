#!/usr/bin/env python3
"""只读采集已就绪的 USB 串口，默认仅输出内存，可选脱敏连接事件，不修改串口参数。"""
import argparse
from datetime import datetime
import os
import re
import select
import time

MEM = re.compile(rb'\[mem\] free=\d+ largest=\d+ min=\d+ mqtt=[01]')


# 只允许已知格式和数字字段，不记录主机、设备标识或凭据。
EVENT = re.compile(
    rb'\[mqtt\] (?:CONNECTED|DISCONNECTED|ERROR \(no handle\)|'
    rb'ERROR type=-?\d+ sockErrno=-?\d+ connectReturn=-?\d+|'
    rb'reconnect backoff=\d+ ms|start retry backoff=\d+ ms clock=[01]|'
    rb'idle ota=[01] wifi=[01] binding=[01] auth=[01] configured=[01]|'
    rb'state envelope allocation failed)|'
    rb'\[mqtt-tls\] waiting for network time before verified TLS|'
    rb'\[mqtt-tls\] esp=0x[\da-f]+ stack=-?\d+ verify=0x[\da-f]+ free=\d+ largest=\d+'
)


def sample(port, seconds, events=False, warmup=0):
    count = 0
    buf = b''
    fd = os.open(port, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        start = time.monotonic() + warmup
        deadline = start + seconds
        while time.monotonic() < deadline:
            if not select.select([fd], [], [], 1)[0]:
                continue
            try:
                data = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if not data:
                break
            now = time.monotonic()
            if now >= deadline:
                break
            if now < start:
                # 丢弃缓冲数据。跨界的半行也不能拼进新样本。
                buf = b'?' if not data.endswith(b'\n') else b''
                continue
            buf += data
            lines = buf.split(b'\n')
            buf = lines.pop()[-512:]
            for line in lines:
                line = line.rstrip(b'\r')
                match = MEM.fullmatch(line)
                if events and not match:
                    match = EVENT.fullmatch(line)
                if match:
                    print(datetime.now().astimezone().isoformat(),
                          match[0].decode('ascii'), flush=True)
                    count += 1
    finally:
        os.close(fd)
    return count


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--seconds', type=int, default=130)
    parser.add_argument("--events", action="store_true", help="同时记录脱敏 MQTT/TLS 事件")
    parser.add_argument('--warmup', type=int, default=0,
                        help='正式计时前丢弃指定秒数的串口数据，避免统计积压日志')
    args = parser.parse_args()
    if args.warmup < 0:
        parser.error('预读时长不能为负数')
    if args.seconds <= 0:
        parser.error('采样时长必须大于零')
    if not sample(args.port, args.seconds, args.events, args.warmup):
        raise SystemExit('未采集到匹配的日志行，请检查端口和设备日志周期')
