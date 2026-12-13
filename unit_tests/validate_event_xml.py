#!/usr/bin/env python3
"""Validate generated Events XML using the pinned offline schema cache."""
import argparse
from pathlib import Path
import sys

from lxml import etree

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "experiments/rtsp_metadata"))
from contract import load_schema, load_service_schema

SOAP = "{http://www.w3.org/2003/05/soap-envelope}"
EVENTS = "{http://www.onvif.org/ver10/events/wsdl}"
DEVICE = "{http://www.onvif.org/ver10/device/wsdl}"

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--contract", type=Path, required=True)
parser.add_argument("--artifacts", type=Path, required=True, help="CTest XML directory")
parser.add_argument("--wire-artifacts", type=Path, help="HTTP XML from event_service_contract_smoke.py")
parser.add_argument("--release", choices=("24.12", "26.06"), default="24.12")
args = parser.parse_args()
schema = load_schema(args.contract, resource_faults=True, release=args.release)

def validate_faults(envelope, event_schema=None):
    detail = envelope.find(f".//{SOAP}Detail")
    if detail is not None:
        for fault in detail:
            if event_schema is not None and fault.tag.startswith(EVENTS):
                event_schema.validate(fault)
            else:
                schema.assertValid(fault)

for filename in ("stage2_metadata.xml", "stage2_metadata_empty.xml",
                 "ResourceUnknownFault.xml", "UnableToGetMessagesFault.xml"):
    root = etree.parse(str(args.artifacts / filename))
    schema.assertValid(root)
    validate_faults(root)
    print("PASS pinned XSD:", filename)

if args.wire_artifacts:
    event_schema = load_service_schema(args.contract, "wsdl/ver10/events/wsdl/event.wsdl", args.release)
    device_schema = load_service_schema(args.contract, "wsdl/ver10/device/wsdl/devicemgmt.wsdl", args.release)
    for artifact in sorted(args.wire_artifacts.glob("*.xml")):
        envelope = etree.parse(str(artifact))
        schema.assertValid(envelope)
        validate_faults(envelope, event_schema)
        operation, = envelope.find(f"{SOAP}Body")
        if operation.tag.startswith(EVENTS):
            event_schema.validate(operation)
        if operation.tag == f"{DEVICE}GetServicesResponse":
            device_schema.validate(operation)
            for caps in operation.findall(f".//{EVENTS}Capabilities"):
                event_schema.validate(caps)
        print("PASS pinned wire XML:", artifact.name)
