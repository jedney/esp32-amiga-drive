# USB packet loss: diagnosis and resolution

**Resolved for the default configuration, 27 November 2026; current tested firmware 0.52.** [GitHub Issue #1](https://github.com/jedney/esp32-amiga-drive/issues/1) covers serial data missing after the device had successfully transmitted and received USB acknowledgements. The firmware workaround uses 63-byte bulk IN payloads. The endpoint descriptor still advertises a maximum packet size of 64, and the Greaseweazle serial protocol is unchanged. Windows itself has not been patched.

The issue was updated and **closed as completed on 27 November 2026**, with the original report preserved and a [resolution comment](https://github.com/jedney/esp32-amiga-drive/issues/1#issuecomment-7209148533). At closure, firmware 0.52 and these documentation changes were tested local workspace changes, not yet committed or pushed; closure did not imply the default branch already contained them.

## Cause and evidence

The captured failure is in the Windows CDC receive path. When its receive buffer fills, `usbser.sys` schedules `UsbSerStopUSBReadWorker`. A symbolised trace records that worker calling `WdfIoTargetStop`, followed by `IoCancelIrp` and the xHCI Stop Endpoint command. A cancelled USB read can already contain received data which never reaches the serial application.

The matching installed `usbser.sys` binary, version **10.0.26100.9974**, schedules the stop above a buffer high-water threshold of 75%, and restarts reception at or below 50%. These thresholds come from static analysis; private types and live occupancy values were not captured. Microsoft's [continuous-reader stop implementation](https://github.com/microsoft/Windows-Driver-Frameworks/blob/b6191d9543441329154da32f7ab9bdd97228dd3c/src/framework/shared/targets/usb/fxusbpipe.cpp#L1239-L1250) forces cancellation of outstanding reads, and its [completion routine](https://github.com/microsoft/Windows-Driver-Frameworks/blob/b6191d9543441329154da32f7ab9bdd97228dd3c/src/framework/shared/targets/usb/fxusbpipe.cpp#L285-L304) delivers data through the normal callback only for successful reads.

Three captures account for the complete SourceBytes reply, including its two-byte ACK:

| Captured configuration | Successful USB bytes | Received bytes in cancelled read | Total expected | Missing payload offset / length |
|---|---:|---:|---:|---|
| 0.47, full 64-byte packets | 524,226 | 64 | 524,290 | 98,304 / 64 |
| 0.49, full-64 diagnostic mode, delayed reader | 524,098 | 192 | 524,290 | 102,400 / 192 |
| 0.50, ZLP after every full 64-byte packet | 524,226 | 64 | 524,290 | 12,352 / 64 |

No ETW events were lost. Independently regenerating the seeded data verifies each exact missing span. The later captures identify the cancelling worker, separately from the normal zero-byte cancellations on port close. This explains why the device sees acknowledgements and no corresponding FIFO or completion fault. Wi-Fi scanning changes the timing and exposes the problem more often; it is not necessary to reproduce it. Disabling scans is not the fix.

## Firmware behaviour and compatibility

A [short USB packet completes the host transfer](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/usb/ns-usb-_urb_bulk_or_interrupt_transfer). With a 64-byte endpoint maximum, a 63-byte payload makes the data packet itself short, avoiding accumulation of received data in an unfinished multi-packet read. No serial padding, extra protocol bytes or pacing gaps are added in this mode.

Keep **63 as the default**. With the emulator closed, use the UART console:

| Command | Behaviour |
|---|---|
| `usb packet 64` | Select full 64-byte payloads and save the choice in NVS. |
| `usb packet 63` | Select 63-byte payloads and save the choice. |
| `get usb.packet` | Show the selection. |
| `reset usb.packet` | Remove the saved override and restore 63. |

`set usb.packet 63` / `64` use the same setting. The saved value is applied by the USB task **before USB connects at startup**. Batch and pacing controls remain temporary diagnostics; existing full-64 pacing is unchanged. Full-64 remains available for compatibility testing on other hosts, but can still reproduce the Windows failure.

FloppyBridge and the reviewed Greaseweazle tools consume serial byte counts, not USB packet boundaries. Direct bulk-USB clients that assume full packets or complete replies in one USB read may need adjustment. Only the available Windows host was exercised on hardware; other operating systems, emulator GUIs and a real Greaseweazle were not comparison-tested.

## Rejected alternatives

Fixed delays passed some long soaks but still failed deliberate reader-stall tests. A ZLP after **every** full 64-byte packet also failed, after 7.9 s and again in a traced reproduction after 5.5 s. The data packet and empty terminator are separate transactions, so cancellation can occur between them. That experiment was removed in 0.51.

No reliable firmware-only remedy retaining full 64-byte data packets has been established. The device is not told the host's receive-buffer occupancy or URB boundaries, and cannot safely replay acknowledged bytes which Windows later discarded. The owner requires a firmware-only solution. No Windows registry or driver settings were changed.

## Validation

| Firmware / test | Load and duration | Result |
|---|---|---|
| 0.49, mixed-read soak | Connected Wi-Fi, scans and ping, 1,800 s | 5,410 reads; 557.0 MB flux; no corruption/timeouts; worst reply 38.0 ms. |
| 0.49, independent raw Win32 checker | Same loads, 600 s | 229.1 MB SourceBytes + 45.2 MB flux; no corruption. |
| 0.49, checker with 100 ms reader pauses | Same loads, 600 s | 233.8 MB SourceBytes + 46.0 MB flux; no corruption. |
| 0.49, reader pauses of 1,000 ms | Same loads, 60 s | 19.4 MB SourceBytes + 3.7 MB flux; no corruption. |
| 0.52, saved-setting checks | Three hardware resets | Default 63, rejection of invalid values, saved 64 and 63, settings alias and reset-to-default verified; GetInfo clean after each reset. |
| 0.52, mixed reads | Scans and ping, 60 s | 183 reads; 18.8 MB flux; no corruption/timeouts; worst reply 36.6 ms. |
| 0.52, checker with 1,000 ms reader pauses | Same loads, 60 s | 19.4 MB SourceBytes + 3.8 MB flux; no corruption. |

The unchanged 63-byte transport has **over 1.1 GB checked** across the 0.49 runs. A paired benchmark measured **451.6 kB/s**, versus **441.0 kB/s** for the rejected full-64 / 1.25 ms pacing candidate, a 2.4% improvement. This is not a host CPU benchmark. Firmware 0.52 passes all **128 native tests** and ESP-IDF build/flash. Mid-read/mid-write session recovery passed on 0.49 and the restored 0.51 implementation.

Setup AP was off and no AP client participated in these loaded runs; that network test remains outstanding. The evidence identifies the captured Windows cancellation path, not every historical corruption or every Windows/driver version. Closure means the firmware's default configuration is diagnosed and validated, not that the Windows driver or the optional full-64 mode is repaired.

## Regression and investigation references

- [Test procedures and per-version results](TEST_PLAN.md), including L1/L2, independent L3, delayed-reader L3-S and saved-setting test S4.
- [Detailed protocol decisions and investigation history](greaseweazle-protocol.md#61-usb-stack-why-tinyusb-was-replaced-and-what-was-found-25-nov-2026).
- `firmware/tools/usb_check.ps1`: independent SourceBytes/flux checker; `-SourcePauseMs 100` or `1000` exercises reader stalls.
- `firmware/tools/usb_trace.ps1` and `usb_trace_analyse.py`: elevated metadata capture and exact byte accounting. Caller identification additionally needs WPR stacks and kernel image rundown.
- Local evidence is under ignored `temp/`, notably `issue1-trace-20261127/`, `issue1-stacks3-20261127/`, `issue1-zlp-stacks-20261127/` and `issue1-052-*`. These files are not shipped with the repository; the measurements and conclusions above are the durable record.
