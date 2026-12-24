#!/usr/bin/env python3
"""Turn a built firmware image into a signed release.

    python tools/make_release.py sensor --key D:\\private\\sensor-ota.pem --out D:\\release\\sensor

It checks that the image is for the right unit and version, signs it, signs the
update manifest the app reads, and verifies everything again. Nothing is
uploaded. The private key must be kept outside the repository.

Needs the `openssl` command. Build the image first:
    pio run -d ESG_Sensor_Unit
"""
import argparse, base64, datetime, hashlib, json, pathlib, re, struct, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
UNITS = {"sensor": "ESG_Sensor_Unit", "buzzer": "ESG_Buzzer_Unit"}
REPOSITORY = "https://github.com/Deepakkr545/esg-firmware-releases"  # public: signed images and manifests only
VERSION = re.compile(r"(0|[1-9]\d{0,5})(\.(0|[1-9]\d{0,5})){2}")
MAX_IMAGE = 2097152


def fail(text):
    sys.exit("Stopped: " + text)


def openssl(*args):
    result = subprocess.run(["openssl", *map(str, args)], capture_output=True)
    if result.returncode:
        fail("openssl could not complete: " + result.stderr.decode(errors="replace").strip())
    return result.stdout


def parts(version):
    return tuple(int(p) for p in version.split("."))


def trusted_public_key(unit):
    """The key compiled into the firmware. A release signed with another key would be refused."""
    text = (ROOT / UNITS[unit] / "esg_ota_public_key.h").read_text(encoding="utf-8")
    pem = re.search(r"-----BEGIN PUBLIC KEY-----.*?-----END PUBLIC KEY-----", text, re.S)
    if not pem:
        fail("no public key in esg_ota_public_key.h")
    return base64.b64decode("".join(pem.group(0).splitlines()[1:-1]))


def sign(key, public, data, work):
    source, signature = work / "data", work / "signature"
    source.write_bytes(data)
    openssl("dgst", "-sha256", "-sign", key, "-out", signature, source)
    openssl("dgst", "-sha256", "-keyform", "DER", "-verify", public, "-signature", signature, source)
    value = signature.read_bytes()
    if len(value) != 256:
        fail("the signing key must be RSA 2048")
    return value


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("unit", choices=UNITS)
    p.add_argument("--key", required=True, type=pathlib.Path, help="private signing key (PEM)")
    p.add_argument("--out", required=True, type=pathlib.Path, help="new, empty output folder")
    p.add_argument("--image", type=pathlib.Path, help="built firmware.bin (default: the PlatformIO build)")
    p.add_argument("--min-version", default="1.3.0", help="oldest version that may update directly")
    p.add_argument("--new", action="append", default=[], metavar="TEXT", help="new feature shown in the app")
    p.add_argument("--fix", action="append", default=[], metavar="TEXT", help="bug fix shown in the app")
    a = p.parse_args()

    unit, folder = a.unit, UNITS[a.unit]
    key, out = a.key.resolve(), a.out.resolve()
    image = (a.image or ROOT / folder / ".pio/build/nodemcuv2/firmware.bin").resolve()
    if not key.is_file() or not image.is_file():
        fail(f"file not found: {key if not key.is_file() else image}")
    if ROOT in key.parents:
        fail("keep the private key outside the repository")
    if out.exists() and any(out.iterdir()):
        fail("the output folder is not empty")

    header = (ROOT / "shared/EsgShared/src/esg_version.h").read_text(encoding="utf-8")
    version = re.search(r'#define FIRMWARE_VERSION "([^"]+)"', header).group(1)
    if not VERSION.fullmatch(version) or not VERSION.fullmatch(a.min_version) or parts(a.min_version) > parts(version):
        fail("invalid version")
    raw = image.read_bytes()
    if not 1024 <= len(raw) <= MAX_IMAGE - 260 or raw[0] != 0xE9:
        fail("this is not an ESP8266 firmware image")
    if raw.count(f"[ESG09_IMAGE:{unit}:{version}:END]".encode()) != 1:
        fail(f"the image is not {unit} version {version}; build it again")

    with tempfile.TemporaryDirectory() as temp:
        work = pathlib.Path(temp)
        public = work / "public.der"
        openssl("pkey", "-in", key, "-pubout", "-outform", "DER", "-out", public)
        if public.read_bytes() != trusted_public_key(unit):
            fail(f"this key does not belong to the {unit}")
        signed = raw + sign(key, public, raw, work) + struct.pack("<I", 256)
        payload = json.dumps({
            "schema": "esg-release-v1", "device_type": unit, "latest_version": version,
            "min_supported_version": a.min_version, "release_date": datetime.date.today().isoformat(),
            "download_url": f"{REPOSITORY}/releases/download/{unit}-v{version}/{folder}.bin",
            "file_size_bytes": len(signed), "sha256": hashlib.sha256(signed).hexdigest(), "mandatory": False,
            "changelog": {"new_features": a.new, "bug_fixes": a.fix},
        }, ensure_ascii=False, separators=(",", ":")).encode()
        manifest = json.dumps({
            "schema": "esg-signed-manifest-v1", "payload": base64.b64encode(payload).decode(),
            "signature": base64.b64encode(sign(key, public, payload, work)).decode(),
        }, separators=(",", ":"))

    out.mkdir(parents=True, exist_ok=True)
    (out / f"{folder}.bin").write_bytes(signed)
    (out / "manifest.json").write_text(manifest, encoding="utf-8")
    print(f"""Signed {unit} {version} in {out}

To publish, after testing this exact file on a real unit:
  1. Create the GitHub release {unit}-v{version} and attach {folder}.bin
  2. Copy manifest.json to {folder}/manifest.json, commit and push to main
The app offers the update only after step 2.""")


if __name__ == "__main__":
    main()
