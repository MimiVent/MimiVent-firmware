"""只用 Remote 固件内置根证书检查指定 Broker 的 TLS，不发送 MQTT 数据。"""
import argparse
from pathlib import Path
import re
import socket
import ssl
import sys


def firmware_context():
    source = (Path(__file__).resolve().parents[1] / 'WifiMqttTransport.cpp').read_text()
    match = re.search(r'kRemoteBrokerRootCa\[\]\s*=\s*R"pem\((.*?)\)pem"', source, re.S)
    if not match:
        raise ValueError('找不到固件根证书')
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.load_verify_locations(cadata=match[1])
    return context


def check(host, port):
    context = firmware_context()
    with socket.create_connection((host, port), timeout=8) as connection:
        with context.wrap_socket(connection, server_hostname=host) as tls:
            return tls.getpeercert()['notAfter']


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host', help='设备实际使用的 MQTT 域名')
    parser.add_argument('--port', type=int, default=8883)
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error('端口范围为 1 至 65535')
    try:
        expiry = check(args.host, args.port)
    except ssl.SSLCertVerificationError as error:
        sys.exit(f'证书校验失败 ({error.verify_code}) {error.verify_message}')
    except socket.gaierror:
        sys.exit('域名解析失败，未验证证书')
    except (OSError, ValueError) as error:
        sys.exit(f'未完成 TLS 验证，{error}')
    print(f'本机证书链和主机名验证通过，服务端证书有效期至 {expiry}')
