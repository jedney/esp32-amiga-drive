#!/usr/bin/env python3
"""Account for SourceBytes in metadata-only USB ETW captures made by usb_trace.ps1.

First decode the ETL with tracerpt -of XML -o events.xml. This analyser assumes
usb_check.ps1's command sequence: its 10-byte bulk OUT commands are SourceBytes.
It identifies the drive and endpoints from rundown, not hard-coded kernel pointers.
Cancelled URBs can contain received bytes that never reach the serial application.
The byte accounting locates that loss; this tool alone does not identify its caller.
Separate symbolised WPR captures identified usbser's receive-buffer stop worker for
Issue #1. The default 63-byte workaround and limits are in docs/usb-packet-loss.md.
"""

import argparse
import json
import xml.etree.ElementTree as ET
from pathlib import Path

NS = {"e": "http://schemas.microsoft.com/win/2004/08/events/event"}
CANCELLED = 0xC0010000


def number(fields, name):
    return int(fields.get(name, "0") or "0", 0)


def analyse(path, source_bytes):
    events = []
    for _, element in ET.iterparse(path, events=("end",)):
        if element.tag != "{" + NS["e"] + "}Event":
            continue
        system = element.find("e:System", NS)
        provider = system.find("e:Provider", NS).get("Name", "")
        fields = {item.get("Name"): (item.text or "").strip()
                  for item in element.findall(".//e:EventData//e:Data", NS)}
        if number(fields, "EventsLost") or number(fields, "BuffersLost"):
            raise ValueError("ETW lost events/buffers; byte accounting would be incomplete.")
        if provider.startswith("Microsoft-Windows-USB-"):
            if (provider.endswith("UCX")
                    and system.findtext("e:EventID", "0", NS) in ("26", "27")
                    and element.find("e:ProcessingErrorData", NS) is not None):
                raise ValueError("Undecoded bulk transfer event; rerun tracerpt with -lr.")
            events.append((provider, int(system.findtext("e:EventID", "0", NS)),
                           system.find("e:TimeCreated", NS).get("SystemTime"), fields))
        element.clear()

    devices = {number(f, "fid_UsbDevice") for _, _, _, f in events
               if number(f, "fid_idVendor") == 0x1209 and number(f, "fid_idProduct") == 0x4D69}
    if len(devices) != 1:
        raise ValueError("Expected exactly one Greaseweazle device handle in the capture.")
    pipes = {}
    for provider, event_id, _, fields in events:
        if (provider.endswith("UCX") and event_id == 6
                and number(fields, "fid_UsbDevice") in devices
                and number(fields, "fid_bmAttributes") & 3 == 2):
            pipes[number(fields, "fid_PipeHandle")] = number(fields, "fid_bEndpointAddress")
    if 0x83 not in pipes.values() or 0x02 not in pipes.values():
        raise ValueError("Drive bulk endpoints absent from rundown; capture Default + HeadersBusTrace.")

    transfers = []
    for provider, event_id, timestamp, fields in events:
        pipe = number(fields, "fid_PipeHandle")
        if provider.endswith("UCX") and event_id in (26, 27) and pipe in pipes:
            transfers.append({"event": event_id, "time": timestamp, "endpoint": pipes[pipe],
                              "length": number(fields, "fid_URB_TransferBufferLength"),
                              "status": number(fields, "fid_URB_Hdr_Status"),
                              "ntstatus": number(fields, "fid_IRP_NtStatus")})

    sources = []
    for index, row in enumerate(transfers):
        if row["event"] != 26 or row["endpoint"] != 0x02 or row["length"] != 10:
            continue
        end = next((j for j in range(index + 1, len(transfers))
                    if transfers[j]["event"] == 26 and transfers[j]["endpoint"] == 0x02),
                   len(transfers))
        received = success = cancelled = 0
        cancellations, errors = [], []
        for completion in transfers[index:end]:
            if completion["event"] != 27 or completion["endpoint"] != 0x83:
                continue
            length, status = completion["length"], completion["status"]
            if status == 0:
                success += length
            elif status == CANCELLED:
                cancellations.append({"body_offset": received - 2, "length": length,
                                      "time": completion["time"],
                                      "ntstatus": hex(completion["ntstatus"])})
                cancelled += length
            else:
                errors.append({"status": hex(status), "length": length})
                continue
            received += length
        sources.append({"source": len(sources) + 1, "start": row["time"],
                        "closed_by_next_command": end < len(transfers),
                        "expected_including_ack": source_bytes + 2,
                        "successful_including_ack": success, "cancelled_bytes": cancelled,
                        "received_including_cancelled": received,
                        "cancellations": cancellations, "other_errors": errors})
    return sources


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xml", type=Path)
    parser.add_argument("--source-bytes", type=int, default=512 * 1024)
    parser.add_argument("--json", type=Path, help="save the complete byte accounting")
    args = parser.parse_args()
    if args.source_bytes < 1:
        parser.error("--source-bytes must be positive")
    try:
        sources = analyse(args.xml, args.source_bytes)
    except (OSError, ET.ParseError, ValueError) as error:
        parser.exit(2, f"error: {error}\n")
    print(f"SourceBytes spans: {len(sources)} (10-byte OUT commands in usb_check.ps1)")
    for source in sources:
        if source["cancelled_bytes"] or source["other_errors"] or source is sources[-1]:
            print(f"  #{source['source']}: expected {source['expected_including_ack']}, "
                  f"successful {source['successful_including_ack']}, "
                  f"cancelled {source['cancelled_bytes']}, "
                  f"total {source['received_including_cancelled']} (includes ACK)")
            for cancelled in source["cancellations"]:
                print(f"    cancelled at body byte {cancelled['body_offset']}: "
                      f"{cancelled['length']} bytes received; NTSTATUS {cancelled['ntstatus']}")
            if not source["closed_by_next_command"]:
                print("    capture ended without a following command; span may be incomplete")
            if source["other_errors"]:
                print(f"    other USB errors: {source['other_errors']}")
    if args.json:
        args.json.write_text(json.dumps(sources, indent=2) + "\n", encoding="utf-8")
    return 0 if sources else 2


if __name__ == "__main__":
    raise SystemExit(main())
