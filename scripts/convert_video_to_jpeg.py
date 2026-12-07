#!/usr/bin/env python3
"""Convert a stopped emulator's configuration and recording snapshots to JPEG in a new directory."""

import argparse
from decimal import Decimal, InvalidOperation
import json
import re
from pathlib import Path
import shutil
import tempfile

from validate_configs import load_json, load_validators, validate_candidate


CATALOGS = ("VideoEncoder", "VideoEncoderConfigurations")


def number(value, where, minimum, maximum, multiple=None):
    if isinstance(value, bool):
        raise ValueError(f"{where}: expected a number")
    requirement = f"must be within {minimum}–{maximum}"
    if multiple:
        requirement += f" and a multiple of {multiple}"
    try:
        result = Decimal(str(value))
        if result.is_finite() and minimum <= result <= maximum and (not multiple or result % multiple == 0):
            return format(result.normalize(), "f")
    except InvalidOperation:
        pass
    raise ValueError(f"{where}: {requirement}. Choose an explicit replacement in the backup copy.")


def convert_encoder(config, where):
    config["Encoding"] = "JPEG"
    for field in ("H264", "MPEG4", "GovLength", "Profile", "GuaranteedFrameRate"):
        config.pop(field, None)
    for axis in ("Width", "Height"):
        resolution = config["Resolution"]
        resolution[axis] = number(resolution[axis], f"{where}/Resolution/{axis}", 8, 2040, 8)
    rate = number(config["RateControl"]["FrameRateLimit"], f"{where}/RateControl/FrameRateLimit", 1, 120, 1)
    config["RateControl"] = {"FrameRateLimit": rate}
    config["Quality"] = number(config["Quality"], f"{where}/Quality", 0, 10)
    return (config["Name"], config["Resolution"], rate, config["Quality"])


def convert_catalog(media, where):
    media.pop("VideoEncoderConfigurationOptions2", None)
    entries = []
    for catalog in CATALOGS:
        settings = {}
        for config in media[catalog]:
            token = config["token"]
            if token in settings:
                raise ValueError(f"{where}/{catalog}: duplicate video encoder token {token}")
            settings[token] = convert_encoder(config, f"{where}/{catalog}/{token}")
        entries.append(settings)
    for token in sorted(entries[0].keys() | entries[1].keys()):
        if entries[0].get(token) != entries[1].get(token):
            raise ValueError(f"{where}/{token}: make both catalogs agree on the encoder token, name, "
                             "resolution, frame rate and quality in the backup copy")


def convert(source, destination):
    if not source.is_dir() or not (source / "channels.config").is_file():
        raise ValueError("Source must be a configuration directory with channels.config")
    if destination.exists() or destination.is_symlink() or source in destination.parents:
        raise ValueError("Choose a new destination outside the source directory")

    validators = load_validators()
    with tempfile.TemporaryDirectory(prefix=".osrv-jpeg-", dir=destination.parent) as temp:
        staging = Path(temp) / "config"
        shutil.copytree(source, staging)
        for filename in ("channels.config", "media_profiles.config", "recording_archive.json"):
            path = staging / filename
            if not path.exists():
                continue
            document = load_json(path)
            if filename == "channels.config":
                for channel in document["channels"]:
                    convert_catalog(channel["media"], f"{filename}/{channel['token']}")
            elif filename == "media_profiles.config":
                convert_catalog(document, filename)
            else:
                if int(document.get("version", 0)) == 1:
                    for recording in document["recordings"]:
                        for index, source in enumerate(recording["sources"]):
                            if source.get("video"):
                                convert_encoder(source["video"], f"{filename}/{recording['token']}/sources/{index}/video")
                else:
                    for channel, recording in (document["recordings"] or {}).items():
                        convert_encoder(recording["source"]["video"], f"{filename}/{channel}/source/video")
            text = json.dumps(document, indent=2, ensure_ascii=False) + "\n"
            if filename in validators:
                report = validate_candidate(filename, text, validators)
                if not report["valid"]:
                    details = "\n".join(f"{entry['path']}: {entry['message']}" for entry in report["errors"])
                    raise ValueError(f"{filename} failed validation:\n{details}")
            path.write_text(text, encoding="utf-8")
        device = staging / "device.config"
        if device.is_file():
            config = load_json(device)
            if config.get("GetScopes", {}).get("Profile") == "Streaming":
                del config["GetScopes"]["Profile"]
                device.write_text(json.dumps(config, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        probe = staging / "responses" / "ProbeMatch.response"
        if probe.is_file():
            original = probe.read_text(encoding="utf-8")
            converted = re.sub(r"(?<=[>\s])onvif://www\.onvif\.org/Profile/Streaming(?=[<\s])", "", original)
            if converted != original:
                probe.write_text(converted, encoding="utf-8")
        staging.rename(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Backup of the stopped emulator's configuration directory")
    parser.add_argument("destination", type=Path, help="New configuration directory")
    args = parser.parse_args()
    try:
        convert(args.source.resolve(), args.destination.parent.resolve() / args.destination.name)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f"JPEG conversion failed: {error}\n")


if __name__ == "__main__":
    main()
