#!/usr/bin/env python3
"""只读汇总脱敏采集文件；退出码仅表示覆盖度，不判断设备是否合格。"""
import argparse
from datetime import datetime
import re

if __package__:
    from .sample_heap import EVENT, MEM
else:
    from sample_heap import EVENT, MEM

START = re.compile(r'\[capture\] START seconds=(\d{1,9}) warmup=(\d{1,9}) pid=\d+')
END = re.compile(r'\[capture\] END reason=complete samples=(\d{1,9}) gaps=0 rc=0')


def analyze(lines, expected_seconds=None):
    start = last = end = previous = None
    samples = offline = boots = tls = disconnects = invalid = 0
    duration = warmup = max_gap = 0
    minimum = {}
    subscription_timeouts = 0
    uptime_rollbacks = 0
    phases = {}
    max_skew = last_uptime = None
    for line in lines:
        stamp, _, text = line.rstrip('\r\n').partition(' ')
        try:
            instant = datetime.fromisoformat(stamp)
            if instant.tzinfo is None:
                raise ValueError
            now = instant.timestamp()
            data = text.encode('ascii')
        except (ValueError, OverflowError, OSError):
            invalid += 1
            continue
        if end is not None or (previous is not None and now < previous):
            invalid += 1
        first = previous is None
        previous = now
        header = START.fullmatch(text)
        footer = END.fullmatch(text)
        if header and first:
            duration, warmup = map(int, header.groups())
            start = now + warmup
        elif footer:
            end = now
            if int(footer[1]) != samples:
                invalid += 1
        elif len(data) < 200 and MEM.fullmatch(data):
            if last is not None or start is not None:
                gap = now - (last if last is not None else start)
                if gap < 0:
                    invalid += 1
                max_gap = max(max_gap, gap)
            last = now
            samples += 1
            values = dict(field.split('=') for field in text.split()[1:])
            offline += int(values['mqtt'] == '0')
            for key in ('free', 'largest', 'min'):
                value = int(values[key])
                minimum[key] = min(minimum.get(key, value), value)
        elif text == '[boot] ROM marker':
            boots += 1
            last_uptime = None
        elif len(data) < 260 and EVENT.fullmatch(data):
            tls += text.startswith('[mqtt-tls] esp=')
            disconnects += text == '[mqtt] DISCONNECTED'
            subscription_timeouts += text == '[mqtt] command subscription timeout'
            if text.startswith('[mqtt-phase] '):
                _, phase, *fields = text.split()
                utc, uptime, free, largest = (int(f.split('=')[1]) for f in fields)
                if last_uptime is not None and uptime < last_uptime:
                    uptime_rollbacks += 1
                    # 不以单条时间倒退推断重启。
                last_uptime = uptime
                max_skew = max(max_skew or 0, abs(now - utc))
                low = phases.get(phase, (free, largest))
                phases[phase] = (min(low[0], free), min(low[1], largest))
        else:
            invalid += 1
    if end is not None and last is not None:
        max_gap = max(max_gap, end - last)
    complete = bool(start is not None and end is not None and duration > 0
                    and end - start >= duration - 0.01 and samples and not invalid
                    and max_gap <= 90 and expected_seconds in (None, duration))
    return dict(complete=complete, seconds=duration, samples=samples, offline=offline,
                has_start=start is not None, clean_end=end is not None,
                rejected_lines=invalid,
                max_gap_s=round(max_gap, 2), minimum=minimum, tls_details=tls,
                uptime_rollbacks=uptime_rollbacks, subscription_timeouts=subscription_timeouts,
                disconnects=disconnects, boots=boots, phases=phases,
                max_utc_delta_s=None if max_skew is None else round(max_skew, 2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log')
    parser.add_argument('--seconds', type=int, help='要求 START 记录的目标时长一致')
    args = parser.parse_args()
    with open(args.log, encoding='utf-8', errors='replace') as source:
        result = analyze(source, args.seconds)
    for name, value in result.items():
        print(f'{name}: {value}')
    raise SystemExit(0 if result['complete'] else 1)
