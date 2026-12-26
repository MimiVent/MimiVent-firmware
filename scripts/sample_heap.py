#!/usr/bin/env python3
"""只读采集已就绪的 USB 串口，默认仅输出内存，可选脱敏连接事件，不修改串口参数。"""
import argparse
from datetime import datetime
import os
import re
import select
import signal
import time

MEM = re.compile(rb'\[mem\] free=\d+ largest=\d+ min=\d+ mqtt=[01]')


# 只允许已知格式和数字字段，不记录主机、设备标识或凭据。
EVENT = re.compile(
    rb'\[mqtt-phase\] (?:start|released|query) utc=-?\d+ up_ms=\d+ free=\d+ largest=\d+|'
    rb'\[mqtt\] (?:CONNECTED|DISCONNECTED|start attempt -> [01]|ERROR \(no handle\)|'
    rb'ERROR type=-?\d+ sockErrno=-?\d+ connectReturn=-?\d+|'
    rb'command subscription timeout|reconnect backoff=\d+ ms|start retry backoff=\d+ ms clock=[01]|'
    rb'idle ota=[01] wifi=[01] binding=[01] auth=[01] configured=[01]|'
    rb'state (?:envelope allocation|fingerprint|auth snapshot) failed)|'
    rb'\[mqtt-time\] (?:synchronized source=nas accuracy=-?\d+ms rtt=\d+ ms|reply timeout)|'
    rb'\[mqtt-tls\] waiting for network time before verified TLS|'
    rb'\[mqtt-tls\] esp=0x[\da-f]+ stack=-?\d+ verify=0x[\da-f]+ free=\d+ largest=\d+'
)


class CaptureInterrupted(Exception):
    pass


class Record:
    """覆盖度只按内存快照判定，MQTT 事件不填补缺失样本。"""
    def __init__(self, output):
        self.output = output
        self.samples = self.gaps = 0
        self.last = self.last_tick = None
        self.in_gap = False

    def log(self, text):
        print(datetime.now().astimezone().isoformat(), text, file=self.output, flush=True)

    def check(self, memory=False):
        now = time.time()
        tick = time.monotonic()
        # 挂起时部分平台单调时钟暂停；墙钟回拨则由单调时钟兜底。
        silence = max(now - self.last, tick - self.last_tick)
        if not self.in_gap and silence > 90:
            self.log(f'[capture] GAP silence_s={int(silence)}')
            self.gaps += 1
            self.in_gap = True
        if memory:
            self.samples += 1
            self.last, self.last_tick = now, tick
            self.in_gap = False


def sample(port, seconds, events=False, warmup=0, record=None):
    count = 0
    buf = b''
    fd = os.open(port, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        start = time.monotonic() + warmup
        deadline = start + seconds
        if record:
            record.last = time.time() + warmup
            record.last_tick = start
        while time.monotonic() < deadline:
            if record:
                record.check()
            if not select.select([fd], [], [], 1)[0]:
                continue
            try:
                data = os.read(fd, 4096)
            except BlockingIOError:
                continue
            if not data:
                if record:
                    raise CaptureInterrupted('eof')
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
                memory = bool(match)
                if events and not match:
                    match = EVENT.fullmatch(line)
                    if record and line.startswith(b'ESP-ROM:esp32c3'):
                        record.log('[boot] ROM marker')
                if match:
                    text = match[0].decode('ascii')
                    if record:
                        record.check(memory)
                        record.log(text)
                    else:
                        print(datetime.now().astimezone().isoformat(), text, flush=True)
                    count += 1
    finally:
        os.close(fd)
    return count


def capture(args, output):
    record = Record(output)
    reason = 'unexpected'
    rc = 1
    record.log(f'[capture] START seconds={args.seconds} warmup={args.warmup} pid={os.getpid()}')
    try:
        sample(args.port, args.seconds, args.events, args.warmup, record)
        record.check()
        if not record.samples:
            reason = 'no_memory'
        elif record.gaps:
            reason = 'gaps'
        else:
            reason, rc = 'complete', 0
    except CaptureInterrupted as exc:
        reason = str(exc)
    except KeyboardInterrupt:
        reason = 'interrupt'
    except OSError as exc:
        reason = f'io_{exc.errno}'
    finally:
        record.log(f'[capture] END reason={reason} samples={record.samples} '
                   f'gaps={record.gaps} rc={rc}')
    return rc


def stop(signum, frame):
    raise CaptureInterrupted(f'signal_{signum}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--seconds', type=int, default=130)
    parser.add_argument("--events", action="store_true", help="同时记录脱敏 MQTT/TLS 事件")
    parser.add_argument('--warmup', type=int, default=0,
                        help='正式计时前丢弃指定秒数的串口数据，避免统计积压日志')
    parser.add_argument('--record', help='独占新建脱敏日志；无内存记录、中断或间隔超过 90 秒均返回失败')
    args = parser.parse_args()
    if args.warmup < 0:
        parser.error('预读时长不能为负数')
    if args.seconds <= 0:
        parser.error('采样时长必须大于零')
    if args.record is not None:
        signal.signal(signal.SIGTERM, stop)
        if hasattr(signal, "SIGHUP") and signal.getsignal(signal.SIGHUP) != signal.SIG_IGN:
            signal.signal(signal.SIGHUP, stop)
        try:
            with open(args.record, 'x', encoding='utf-8') as output:
                raise SystemExit(capture(args, output))
        except FileExistsError:
            parser.error('记录文件已存在，请使用新文件名')
    if not sample(args.port, args.seconds, args.events, args.warmup):
        raise SystemExit('未采集到匹配的日志行，请检查端口和设备日志周期')
