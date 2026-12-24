# AbstractX Universal 64-Byte TLP Bus Specification

**Document:** `docs/tier2_contracts/TLP_BUS_SPECIFICATION.md`  
**Status:** Authoritative Foundation (Tier 2 SSOT)  
**Consolidates:** `ASP_PROTOCOL.md`, `ASP_SPEC_DIRECTION.md`, `ASP_SPI_REGISTER_MAP.md`, `ASP_SPI_TRANSPORT.md`

---

## 1. Universal Data Plane: The 64-Byte TLP

AbstractX establishes a universal, symmetrical data plane across FPGAs, microcontrollers, and Linux hosts using fixed **64-byte Transaction Layer Packets (TLP)**:

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Packet Type  |     Flags     |      Tag       |    Channel    |  Byte 0..3 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                      Target Address                           |  Byte 4..7 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|      Payload Length (DWORDs)  |          Sequence ID          |  Byte 8..11 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|               Hardware Timestamp Low (Nanoseconds)            |  Byte 12..15 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|               Hardware Timestamp High (Nanoseconds)           |  Byte 16..19 (Header)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                                                               |  Byte 20..59 (Payload)
|               Binary CTF 1.8 Payload (40 Bytes)               |
|                                                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|              Transport Integrity / Reserved Footer           |  Byte 60..63 (Footer)
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

### 1.0 Byte order (owner decisions 2026-11-05 and 2026-11-06; requirement: `[SPEC-TLP-01]`)

The diagram above gives byte offsets; this table says how the bytes are read.

| What | Byte order | Example |
|---|---|---|
| Header fields (`target_address`, `length_dw`, `sequence`, `timestamp_ns`) | little-endian | address `0x40000008` = bytes `08 00 00 40` at 4..7 |
| Register values: the 32-bit words of a CONTROL `MemWrite` and of a `CplD` read reply (AXI4-Lite register contents) | little-endian, word k at payload bytes 4k..4k+3 | `0xCAFEF00D` = bytes `0D F0 FE CA` at 20..23 |
| Sensor and stream data (PIO FIFO words, SPI / I2C / UART bytes, IMU / mag / GPS samples) | **byte stream in arrival order, in the sensor's own format**; no layer swaps it | ICM-42688-P burst stays big-endian, QMC5883L stays little-endian |
| PIO FIFO word in a stream TLP (`[SPEC-TLP-05]`) | most significant byte first: bits `[31:24]` = byte 4k | a left-shifting (MSB-first SPI) program delivers sensor bytes in order |
| CRC32 footer on serial links (`[SPEC-TLP-CRC-01]`) | little-endian (byte 60 = CRC bits 7:0) | |

Where it lives: `rtl/asp_tlp_pkg.sv` (`tlp_word` / `tlp_set_word` for register values, `tlp_stream_word` /
`tlp_set_stream_word` for stream data; RTL vector byte k at bits `[8k+7:8k]`), `include/asp_tlp64.hpp`
(`Tlp64::payload_word` / `set_payload_word` for register values; stream and sensor bytes are copied, never
converted), Python `struct` format `"<BBBBIHHQ40sI"`. Serial links send byte 0 first, each byte MSB first;
the Zynq GP0 bridge moves DW k = bytes 4k..4k+3 as a little-endian word, DW0 first (`[SPEC-ZYNQ-03]`).
Checked by `tools/check_register_parity.py` (TLP layout), `sim/test_tlp_wire_order.cpp` and the cocotb suites.

### 1.1 Transport integrity profiles

The 64-byte shape and field offsets never change: 20-byte header, 40-byte
payload, and a 4-byte footer. Footer semantics depend on the physical trust
boundary:

| Transport | Footer policy |
| :--- | :--- |
| Processor-local SPSC | Reserved and written as zero; no CRC calculation is required. |
| Processor-to-processor IPC in shared SRAM/DDR | Reserved and written as zero; IPC ownership/barrier rules are target-specific. |
| Processor-to-FPGA AXI, BRAM, HP/ACP DDR | Reserved and written as zero; FPGA memory/coherency rules are target-specific. |
| External SPI/Dual-SPI or UART/serial link | IEEE 802.3 CRC32 over bytes 0..59; receivers MUST reject a bad CRC before executing a request. |
| UDP/network export | Transport-profile decision; a sender claiming CRC protection MUST populate and verify the footer. |

Internal ownership barriers, FIFO handshakes, and DMA cache maintenance are
mandatory and are not replaced by CRC. The C ABI retains the member name
`crc32` for layout compatibility even when the trusted-internal profile writes
zero to that footer.

This table shares only the integrity-footer policy. It does not merge target
architectures: Allwinner E906 remoteproc IPC and Zynq PS↔PL AXI/BRAM transport
have separate memory maps, cache rules, drivers, and specifications.

### 1.2 TLP Packet Operations (`PacketType`)
* `0x01 MemRd`: Memory-Mapped Register Read Request.
* `0x02 MemWr`: Memory-Mapped Register Write Request.
* `0x03 CplD`: Completion with Data (Response to `MemRd`).
* `0x04 Cpl`: Completion status without data.
* `0x10 DMA_Stream`: Autonomous streaming data packet (e.g. IMU Auto-DMA sample).
* `0x11 DMA_Cfg`: Configuration packet for Auto-DMA hardware engines.

### 1.3 Channel Identifiers (`Channel`)
* `0x01`: Control plane (register access).
* `0x02`: Telemetry (IMU and other sensor streams).
* `0x03`: Flight log.
* `0x04`: Debug trace.
* `0x05`: ESC serial tunnel.
* `0x06`: SPI bridge.
* `0x07`: I2C bridge.
* `0x08`: GPIO bridge.

---

## 2. Control Plane & Register Address Map (AXI4-Lite, all-PIO since 2026-11-05)

CONTROL TLPs (channel `0x01`) become AXI4-Lite transactions (`asp_tlp_axil_master`, [SPEC-TLP-04] in
`docs/DESIGN_SPECIFICATION.md`); a Forencich `axil_crossbar` decodes:

| Address Range | Block | Purpose |
| :--- | :--- | :--- |
| `0x40000000 - 0x400000FF` | **System registers** (`asp_sys_regs`) | ID `0xABF10164`, scratch, LEDs, 64-bit timestamp, `CTRL_WR_ERR` |
| `0x40000700 - 0x400008FF` | **PIO tile** (`asp_pio_wrap`, pio2) | tile registers and the TLP data path registers ([SPEC-TLP-06]) |
| anything else | none | the completion carries DECERR (`flags[1:0] = 3`) |

The dedicated IMU, DShot, PWM, NeoPixel and UART cores were removed ([SPEC-TLP-07]); PIO programs do
their work, and every non-control channel goes to the PIO tile.

This map is the Zynq-7020 (pio2) fabric. Since 2026-11-11 (project owner, flight `[SPEC-FLIGHT-08]`) the Tang
Nano 9K / 20K and other non-Zynq FPGAs use the Wishbone fabric of
[abstractx-fpga](https://github.com/tcmichals/abstractx-fpga), whose register map (with fixed-function
cores) is defined there; the TLP framing in section 1 is shared.

--- | :--- | :--- |
| `0x40000000 - 0x40000014` | **System ID & Central Timer** | Device ID (`0xABF10164`), Monotonic 64-bit nanosecond timer. |
| `0x40000100 - 0x400001FF` | **IMU Auto-DMA Core** | Auto-DMA trigger config, SPI clock divisor, sample buffer. |
| `0x40000200 - 0x400002FF` | **DShot Motor Core** | 4-channel motor pulse width registers (1000–2000 µs / DShot300). |
| `0x40000300 - 0x40000310` | **PWM Receiver Decoder** | 4-channel input capture pulse width registers (1000–2000 µs). |
| `0x40000400 - 0x400004FF` | **NeoPixel Core** | WS2812B RGB dynamic animation & color registers. |

---

## 3. Physical transport: the dual SPI link to the FPGA

Described in one place only: `abstractx-fpga`, `docs/tier2_contracts/TLP_BUS_SPECIFICATION.md`, chapter 3 and `[SPEC-TLP-LINK-01]`.
It has the wires and frames (`[SPEC-TLP-DSPI-01]`), the timing (`[SPEC-TLP-TIME-01]`), and `INT_REQ` and draining (`[SPEC-TLP-INT-01]`).
The 50 MHz stated here before was never possible with that FPGA design; the link runs at 10 MHz.

## 4. Requirement Traceability

### `[SPEC-TLP-CRC-01]` External SPI CRC and Internal Footer
* SPI/Dual-SPI ingress frames MUST carry the IEEE 802.3 CRC32 of wire bytes 0–59 in little-endian byte order at bytes 60–63 (byte 60 = CRC bits 7:0, the zlib / Ethernet convention; [SPEC-TLP-01]: every TLP field is little-endian, owner decision 2026-11-05). The receiver MUST validate the CRC before asserting the internal TLP valid signal.
* After successful validation, the receiver MUST pass bytes 0–59 unchanged and replace bytes 60–63 with zeroes, because CRC is limited to the external transport boundary and the internal TLP footer is reserved.
* SPI/Dual-SPI egress MUST compute the wire CRC over internal bytes 0–59 and transmit it in bytes 60–63, regardless of the internal reserved-footer value.
* The CRC MUST be computed incrementally, at most one byte (8 bit-steps) per clock: on ingress each received byte updates a running CRC register; on egress each byte updates it as it leaves, and bytes 60–63 come from that register. A single-cycle CRC over all 60 bytes is not allowed: it unrolls 480 bit-steps into one combinational path (measured 2026-10-14 on GW2A-18: Fmax 13.7 MHz, below the Tang Nano 20K's 27 MHz clock).
* An egress read with no TLP pending returns 64 zero bytes (no CRC), as before.
* **Refines**: `[SPEC-TLP-01]`
* **Method**: `Test`
* **Verified by**: `cocotb-regression` (`test_asp_spi_frontend_cocotb`, `test_asp_top_pio_cocotb`: CRC checked against `zlib.crc32`, little-endian), `fpga-fit` (Fmax)

```mermaid
flowchart LR
  SPI[External SPI frame<br/>60-byte payload + CRC32] --> Verify{CRC valid?}
  Verify -->|No| Reject[Drop frame]
  Verify -->|Yes| Normalize[Preserve bytes 0-59<br/>zero internal footer]
  Normalize --> TLP[Trusted internal 64-byte TLP]
  TLP --> Egress[Compute CRC32 for SPI wire frame]
```
