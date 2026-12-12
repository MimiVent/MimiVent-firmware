"""Build the Remote TLS library against the exact Arduino ESP32 3.3.12 SDK."""
import filecmp
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

MBEDTLS_REV = "9d669eadb1955d348986b9280156710aaaadf79f"
MBEDTLS_SHA256 = "45f5e3ca387dfc1dbc41bd221f56971a6d254eb1a88d8a0faadfa9e0d193719d"
# Keep the stock ESP-IDF port. Rebuild the objects affected by record sizes and date checks.
CONFIG = {
    "MBEDTLS_HAVE_TIME_DATE": ("y", "1"),
    "MBEDTLS_ASYMMETRIC_CONTENT_LEN": ("y", "1"),
    "MBEDTLS_SSL_IN_CONTENT_LEN": ("8192", "8192"),
    # 只收不发的大头在 IN（要装 1765 B 证书链，必须留 8 KiB）；
    # OUT 只装我方消息（state 最大 1136 B），2 KiB 足够，省下的 2 KiB 直接抬高 largest。
    "MBEDTLS_SSL_OUT_CONTENT_LEN": ("2048", "2048"),
}


def run(*args):
    return subprocess.check_output(args, text=True)


def configure(source, target, header=False):
    content = source.read_text()
    for key, values in CONFIG.items():
        macro = f"CONFIG_{key}"
        pattern = rf"^(?:#define {macro} |{macro}=|# {macro} is not set$).*\n?"
        content = re.sub(pattern, "", content, flags=re.MULTILINE)
        setting = f"#define {macro} {values[1]}" if header else f"{macro}={values[0]}"
        content += f"\n{setting}\n"
    target.write_text(content)


def build(sdk, toolchain, target, archive):
    if sdk.name != "3.3.12" or toolchain.parent.name != "2601":
        raise SystemExit("Remote requires Arduino ESP32 3.3.12 and RISC-V toolchain 2601")
    if "esp-idf: v5.5.5 b774170ff46" not in (sdk / "versions.txt").read_text().splitlines():
        raise SystemExit("Unexpected ESP-IDF revision in Arduino SDK")
    if hashlib.sha256(archive.read_bytes()).hexdigest() != MBEDTLS_SHA256:
        raise SystemExit("Unexpected Mbed TLS source archive checksum")

    ar = toolchain / "riscv32-esp-elf-ar"
    gcc = toolchain / "riscv32-esp-elf-gcc"
    nm = toolchain / "riscv32-esp-elf-nm"
    with tempfile.TemporaryDirectory(prefix="remote-mbedtls-") as tmp:
        work = Path(tmp)
        run("tar", "-xf", archive, "-C", work)
        source = work / f"mbedtls-{MBEDTLS_REV}"
        for name in ("ssl.h", "mbedtls_config.h"):
            if not filecmp.cmp(source / "include/mbedtls" / name,
                               sdk / "include/mbedtls/mbedtls/include/mbedtls" / name,
                               shallow=False):
                raise SystemExit(f"Mbed TLS source does not match SDK: {name}")

        if os.environ.get("MIMIVENT_TLS_DIAGNOSTICS") == "1":
            tls_source = source / "library/ssl_tls.c"
            content = tls_source.read_text()
            # ESP-TLS 在失败事件中有时只留下零值，直接记录告警发送前的证书标志。
            marker = "        /* The certificate may have been rejected for several reasons."
            if content.count(marker) != 1:
                raise SystemExit("Cannot locate Remote certificate diagnostic point")
            diagnostic = (
                '        printf("[mqtt-tls-verify] ret=%d flags=0x%08x utc=%lld\\n",\n'
                '               ret, (unsigned int) ssl->session_negotiate->verify_result,\n'
                '               (long long) time(NULL));\n\n'
            )
            tls_source.write_text(
                "#include <stdio.h>\n#include <time.h>\n" +
                content.replace(marker, diagnostic + marker)
            )

        target.mkdir()
        for entry in sdk.iterdir():
            if entry.name not in ("lib", "qio_qspi", "dio_qspi", "sdkconfig"):
                (target / entry.name).symlink_to(entry)
        configure(sdk / "sdkconfig", target / "sdkconfig")
        for variant in ("qio_qspi", "dio_qspi"):
            variant_dir = target / variant
            (variant_dir / "include").mkdir(parents=True)
            for entry in (sdk / variant).iterdir():
                if entry.name != "include":
                    (variant_dir / entry.name).symlink_to(entry)
            for entry in (sdk / variant / "include").iterdir():
                if entry.name != "sdkconfig.h":
                    (variant_dir / "include" / entry.name).symlink_to(entry)
            configure(sdk / variant / "include/sdkconfig.h",
                      variant_dir / "include/sdkconfig.h", header=True)

        (target / "lib").mkdir()
        date_members = {
            "libmbedx509.a": {"x509.c.obj", "x509_crt.c.obj", "pkcs7.c.obj"},
            "libmbedcrypto.a": {"platform_util.c.obj", "version_features.c.obj"},
        }
        tls_archive = "libmbedtls_2.a"
        for entry in (sdk / "lib").iterdir():
            if entry.name not in {tls_archive, *date_members}:
                (target / "lib" / entry.name).symlink_to(entry)

        flags = ["-Os", "-iprefix", str(sdk / "include") + "/"]
        for file in ("defines", "c_flags", "includes"):
            flags += shlex.split((sdk / "flags" / file).read_text())
        flags += ["-I", str(target / "qio_qspi/include")]

        def symbols(path):
            return set(re.findall(r"^[0-9a-f]+ [A-Za-z] (\S+)$",
                                  run(nm, "-g", "--defined-only", path), re.MULTILINE))

        for name in (tls_archive, *date_members):
            original = sdk / "lib" / name
            library = target / "lib" / name
            shutil.copy2(original, library)
            members = run(ar, "t", original).splitlines()
            required = date_members.get(name, {"ssl_tls.c.obj", "ssl_msg.c.obj"})
            objects = []
            for member in members:
                # ESP-IDF 的 net_sockets 对象和上游同名，必须保留原版。
                if member == "net_sockets.c.obj" or (name in date_members and member not in required):
                    continue
                unit = source / "library" / member.removesuffix(".obj")
                if unit.is_file():
                    obj = work / member
                    # ESP32 的 newlib 提供 gmtime_r。明确选用它，避免依赖
                    # gmtime 的共享返回缓冲。
                    extra = (["-D_POSIX_THREAD_SAFE_FUNCTIONS=200112L"]
                             if member == "platform_util.c.obj" else [])
                    subprocess.run([gcc, *flags, *extra, "-c", unit, "-o", obj], check=True)
                    if member == "platform_util.c.obj" and " U gmtime_r" not in run(nm, "-u", obj):
                        raise SystemExit("Remote certificate dates require reentrant gmtime_r")
                    objects.append(obj)
            if not required.issubset(p.name for p in objects):
                raise SystemExit(f"Required objects were not rebuilt: {name}")
            run(ar, "rs", library, *objects)
            if run(ar, "t", library).splitlines() != members:
                raise SystemExit(f"Unexpected library member list: {name}")
            added = {
                "libmbedcrypto.a": {"mbedtls_platform_gmtime_r"},
                "libmbedx509.a": {"mbedtls_x509_time_gmtime"},
            }.get(name, set())
            if symbols(original) | added != symbols(library):
                raise SystemExit(f"Unexpected rebuilt library exports: {name}")
    print('Remote TLS SDK prepared: RX=' + CONFIG["MBEDTLS_SSL_IN_CONTENT_LEN"][1] + ' TX=' + CONFIG["MBEDTLS_SSL_OUT_CONTENT_LEN"][1] + ', certificate dates enabled')


if __name__ == "__main__":
    build(*(Path(arg).resolve() for arg in sys.argv[1:]))
