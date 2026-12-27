#!/usr/bin/env python3
"""把 PlatformIO 构建产物打包为 APP OTA/USB 约定的 Release 资产并签名。

产物（输出目录）：
  car-assistant-firmware-v<version>-<board>.zip
    # firmware.bin + bootloader.bin + partitions.bin + manifest.json + manifest.sig
  SHA256SUMS.txt                                  # 所有 zip 的 sha256

bootloader.bin 与 partitions.bin 默认取 firmware.bin 同目录的 PlatformIO 构建产物。
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from typing import NoReturn

CONTRACT_PATH = Path(__file__).resolve().parents[2] / "release_contract.json"
ED25519_SPKI_PREFIX = bytes.fromhex("302a300506032b6570032100")

MAX_MANIFEST_BYTES = 64 * 1024
MAX_ZIP_BYTES = 8 * 1024 * 1024
MAX_CHANGELOG_LINES = 80
MAX_CHANGELOG_CHARS = 4000

SEMVER_RE = re.compile(r"^[vV]?(\d+)\.(\d+)\.(\d+)(?:[-+][0-9A-Za-z.-]+)?$")


def load_contract() -> dict:
    try:
        return json.loads(CONTRACT_PATH.read_text(encoding="utf-8"))
    except FileNotFoundError:
        fail(f"缺少契约文件: {CONTRACT_PATH}")
    except json.JSONDecodeError as error:
        fail(f"契约文件格式无效: {error}")


def fail(message: str) -> "NoReturn":
    print(f"[package_firmware] ERROR: {message}", file=sys.stderr)
    raise SystemExit(1)


def parse_version(raw: str) -> tuple[str, int]:
    value = raw.strip()
    if value[:1] in ("v", "V"):
        value = value[1:]
    match = SEMVER_RE.fullmatch(value)
    if match is None:
        fail(f"非法版本号: {raw!r}")
    version_code = int(match.group(1)) * 10000 + int(match.group(2)) * 100 + int(match.group(3))
    if version_code <= 0:
        fail(f"版本编码无效: {raw!r}")
    return value, version_code


def run_openssl(args: list[str], openssl: str) -> bytes:
    try:
        result = subprocess.run([openssl] + args, capture_output=True)
    except FileNotFoundError:
        fail(f"未找到 openssl/openssl: {openssl}")
    if result.returncode != 0:
        stderr = result.stderr.decode("utf-8", "replace").strip()
        fail(f"openssl 执行失败: {stderr or 'unknown error'}")
    return result.stdout


def public_key_hex_from_private(private_key: Path, openssl: str) -> str:
    der = run_openssl(["pkey", "-in", str(private_key), "-pubout", "-outform", "DER"], openssl)
    if len(der) != 44 or not der.startswith(ED25519_SPKI_PREFIX):
        fail("签名私钥不是合法的 Ed25519 私钥")
    return der[-32:].hex().lower()


def sign_manifest_bytes(
    manifest_bytes: bytes,
    private_key: Path,
    tmp_dir: Path,
    openssl: str,
    manifest_filename: str,
    signature_filename: str,
) -> bytes:
    manifest_file = tmp_dir / manifest_filename
    signature_file = tmp_dir / signature_filename
    public_file = tmp_dir / "public.pem"
    manifest_file.write_bytes(manifest_bytes)
    if signature_file.exists():
        signature_file.unlink()
    run_openssl(
        [
            "pkeyutl",
            "-sign",
            "-rawin",
            "-inkey",
            str(private_key),
            "-in",
            str(manifest_file),
            "-out",
            str(signature_file),
        ],
        openssl,
    )
    signature = signature_file.read_bytes()
    if len(signature) != 64:
        fail(f"签名长度必须为 64 字节，实际 {len(signature)}")
    run_openssl(["pkey", "-in", str(private_key), "-pubout", "-out", str(public_file)], openssl)
    result = subprocess.run(
        [
            openssl,
            "pkeyutl",
            "-verify",
            "-pubin",
            "-inkey",
            str(public_file),
            "-rawin",
            "-in",
            str(manifest_file),
            "-sigfile",
            str(signature_file),
        ],
        capture_output=True,
    )
    if result.returncode != 0:
        fail("manifest 签名自检失败")
    return signature


def load_changelog(path: Path | None, fallback_version: str) -> list[str]:
    lines: list[str] = []
    if path is not None and path.exists():
        for raw_line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            line = raw_line.strip()
            if line:
                lines.append(line)
    if not lines:
        lines = [f"自动构建 {fallback_version}"]
    lines = lines[:MAX_CHANGELOG_LINES]
    while len(lines) > 1 and sum(len(line) + 1 for line in lines) > MAX_CHANGELOG_CHARS:
        lines.pop()
    lines[-1] = lines[-1][:MAX_CHANGELOG_CHARS]
    return lines


def validate_esp_image(path: Path, label: str, board: str, contract: dict, max_size: int) -> bytes:
    data = path.read_bytes()
    if not data:
        fail(f"{board} {label} 为空: {path}")
    if len(data) > max_size:
        fail(f"{board} {label} 超过大小限制 {max_size}: {path}")
    if len(data) < 24 or data[0] != 0xE9:
        fail(f"{board} {label} 不是有效的 ESP32 镜像: {path}")
    chip_id = data[12] | (data[13] << 8)
    expected_chip = int(contract["board_chip_ids"][board])
    if chip_id != expected_chip:
        fail(f"{board} {label} 芯片 ID 不匹配（期望 {expected_chip}，实际 {chip_id}）: {path}")
    return data


def validate_partition_table(path: Path, board: str, contract: dict) -> bytes:
    data = path.read_bytes()
    if not data:
        fail(f"{board} 分区表为空: {path}")
    max_size = int(contract["partition_table_max_size"])
    if len(data) > max_size:
        fail(f"{board} 分区表超过大小限制 {max_size}: {path}")
    if len(data) < 32 or data[0] != 0xAA or data[1] != 0x50:
        fail(f"{board} 分区表标头无效: {path}")
    return data


def build_package(
    *,
    contract: dict,
    board: str,
    firmware_path: Path,
    bootloader_path: Path,
    partitions_path: Path,
    version: str,
    version_code: int,
    build_time: str,
    changelog: list[str],
    min_app_version: str,
    private_key: Path,
    openssl: str,
    output_dir: Path,
    tmp_dir: Path,
) -> Path:
    firmware_name = contract["firmware_filename"]
    bootloader_name = contract["bootloader_filename"]
    partitions_name = contract["partition_table_filename"]
    manifest_name = contract["manifest_filename"]
    signature_name = contract["signature_filename"]

    firmware = validate_esp_image(
        firmware_path,
        firmware_name,
        board,
        contract,
        int(contract["app_partition_size"]),
    )
    bootloader = validate_esp_image(
        bootloader_path,
        bootloader_name,
        board,
        contract,
        int(contract["bootloader_max_size"]),
    )
    partitions = validate_partition_table(partitions_path, board, contract)

    manifest = {
        "schema": contract["schema"],
        "project": contract["project"],
        "board": board,
        "version": version,
        "version_code": version_code,
        "filename": firmware_name,
        "size": len(firmware),
        "sha256": hashlib.sha256(firmware).hexdigest(),
        "bootloader": {
            "filename": bootloader_name,
            "offset": int(contract["bootloader_offset"]),
            "size": len(bootloader),
            "sha256": hashlib.sha256(bootloader).hexdigest(),
        },
        "partition_table": {
            "filename": partitions_name,
            "offset": int(contract["partition_table_offset"]),
            "size": len(partitions),
            "sha256": hashlib.sha256(partitions).hexdigest(),
        },
        "build_time": build_time,
        "min_app_version": min_app_version,
        "changelog": changelog,
    }
    manifest_bytes = (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
    if len(manifest_bytes) > MAX_MANIFEST_BYTES:
        fail(f"{board} manifest.json 超过 64KB")
    signature = sign_manifest_bytes(
        manifest_bytes, private_key, tmp_dir, openssl, manifest_name, signature_name
    )

    zip_name = f"{contract['zip_prefix']}-v{version}-{board}.zip"
    zip_path = output_dir / zip_name
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        archive.writestr(firmware_name, firmware)
        archive.writestr(bootloader_name, bootloader)
        archive.writestr(partitions_name, partitions)
        archive.writestr(manifest_name, manifest_bytes)
        archive.writestr(signature_name, signature)
    zip_size = zip_path.stat().st_size
    if zip_size > MAX_ZIP_BYTES:
        fail(f"{zip_name} 超过 8MB")

    # 重新读取 zip 做结构与内容自检。
    expected_entries = [firmware_name, bootloader_name, partitions_name, manifest_name, signature_name]
    with zipfile.ZipFile(zip_path, "r") as archive:
        if sorted(archive.namelist()) != sorted(expected_entries):
            fail(f"{zip_name} 条目不符合约定")
        if archive.read(manifest_name) != manifest_bytes:
            fail(f"{zip_name} 中 {manifest_name} 不一致")
        if archive.read(signature_name) != signature:
            fail(f"{zip_name} 中 {signature_name} 不一致")
        if archive.read(firmware_name) != firmware:
            fail(f"{zip_name} 中 {firmware_name} 不一致")
        if archive.read(bootloader_name) != bootloader:
            fail(f"{zip_name} 中 {bootloader_name} 不一致")
        if archive.read(partitions_name) != partitions:
            fail(f"{zip_name} 中 {partitions_name} 不一致")
    return zip_path


def main() -> None:
    parser = argparse.ArgumentParser(description="Package and sign car-assistant firmware release assets")
    parser.add_argument("--version", required=True, help="版本字符串（可带 v 前缀）")
    parser.add_argument("--signing-key", required=True, type=Path, help="Ed25519 私钥 PEM 路径")
    parser.add_argument("--output-dir", required=True, type=Path, help="发布产物输出目录")
    parser.add_argument("--changelog-file", type=Path, default=None, help="更新日志文本文件（每行一条）")
    parser.add_argument("--min-app-version", default="1.0.0", help="APP 最低版本，默认 1.0.0")
    parser.add_argument(
        "--firmware",
        action="append",
        required=True,
        metavar="BOARD=PATH",
        help="板型与 firmware.bin 路径，可重复传入，必须同时包含所有支持板型；bootloader.bin 与 partitions.bin 取同目录",
    )
    parser.add_argument("--openssl", default="openssl", help="openssl 可执行文件")
    args = parser.parse_args()

    contract = load_contract()
    boards = list(contract["boards"])
    version, version_code = parse_version(args.version)
    min_version, _ = parse_version(args.min_app_version)
    if not re.fullmatch(r"\d+\.\d+\.\d+", min_version):
        fail(f"min_app_version 必须为 x.y.z: {args.min_app_version}")

    firmwares: dict[str, Path] = {}
    for item in args.firmware:
        if "=" not in item:
            fail(f"--firmware 需要 BOARD=PATH 格式: {item!r}")
        board, raw_path = item.split("=", 1)
        board = board.strip().lower()
        if board not in boards:
            fail(f"不支持的板型: {board}")
        if board in firmwares:
            fail(f"重复的板型: {board}")
        firmwares[board] = Path(raw_path)
    if set(firmwares.keys()) != set(boards):
        fail(f"必须同时提供板型: {', '.join(boards)}")

    if not args.signing_key.is_file():
        fail(f"签名私钥不存在: {args.signing_key}")
    actual_public_key = public_key_hex_from_private(args.signing_key, args.openssl)
    expected_public_key = str(contract["signing_public_key_hex"]).lower()
    if actual_public_key != expected_public_key:
        fail(f"签名私钥与 APP 内置公钥不匹配（期望 {expected_public_key[:8]}...{expected_public_key[-8:]}）")

    args.output_dir.mkdir(parents=True, exist_ok=True)
    changelog = load_changelog(args.changelog_file, version)
    build_time = datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0).isoformat()
    checksums: list[str] = []

    with tempfile.TemporaryDirectory(prefix="fw-package-") as tmp:
        tmp_dir = Path(tmp)
        for board in boards:
            firmware_path = firmwares[board]
            build_dir = firmware_path.parent
            zip_path = build_package(
                contract=contract,
                board=board,
                firmware_path=firmware_path,
                bootloader_path=build_dir / contract["bootloader_filename"],
                partitions_path=build_dir / contract["partition_table_filename"],
                version=version,
                version_code=version_code,
                build_time=build_time,
                changelog=changelog,
                min_app_version=min_version,
                private_key=args.signing_key,
                openssl=args.openssl,
                output_dir=args.output_dir,
                tmp_dir=tmp_dir,
            )
            digest = hashlib.sha256(zip_path.read_bytes()).hexdigest()
            checksums.append(f"{digest}  {zip_path.name}")
            print(f"[package_firmware] {zip_path.name} size={zip_path.stat().st_size} sha256={digest}")

    sums_path = args.output_dir / contract["sha256sums_filename"]
    sums_path.write_text("\n".join(checksums) + "\n", encoding="utf-8")
    print(
        f"[package_firmware] version={version} version_code={version_code} "
        f"key_id={hashlib.sha256(bytes.fromhex(actual_public_key)).hexdigest()[:16]} wrote {sums_path.name}"
    )


if __name__ == "__main__":
    main()
