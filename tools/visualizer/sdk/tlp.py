"""
AbstractX Studio SDK: 64-byte TLP helpers.
"""

import struct
import sys
import time
import zlib

# Ensure both import paths (`sdk.tlp` and `tools.visualizer.sdk.tlp`)
# share the exact same module object.
_mod = sys.modules.get(__name__)
if _mod is not None:
    sys.modules.setdefault("sdk.tlp", _mod)
    sys.modules.setdefault("tools.visualizer.sdk.tlp", _mod)

# ASP_TLP_TYPE_DMA_CFG (0x11) constants matching include/asp_tlp64.h
ASP_TLP_TYPE_DMA_CFG = 0x11
ASP_DMA_CMD_SETUP    = 0x01
ASP_DMA_CMD_ENABLE   = 0x02
ASP_DMA_CMD_DISABLE  = 0x03


def verify_tlp_crc(frame: bytes) -> tuple[str, bool]:
    """Verify IEEE 802.3 CRC32 trailer of a 64-byte TLP ([SPEC-STUDIO-04]).
    Returns (status_label, crc_ok) where status_label is 'ok', 'BAD', or '-'."""
    # @impl [SPEC-STUDIO-04] tools/visualizer/sdk/tlp.py
    if len(frame) < 64:
        return ("BAD", False)
    trailer = struct.unpack("<I", frame[60:64])[0]
    if trailer == 0:
        return ("-", True)
    calc = zlib.crc32(frame[:60]) & 0xFFFFFFFF
    return ("ok", True) if calc == trailer else ("BAD", False)


def build_auto_dma_cfg_tlp(
    cmd: int,
    channel_id: int = 0,
    trigger_pin: int = 264,  # PI8 on Allwinner A527/T527 E906; two bytes on the wire
    rising_edge: bool = True,
    bus_type: int = 0,       # 0 = SPI, 1 = I2C
    bus_id: int = 1,         # SPI1
    cs_or_addr: int = 0,
    tx_cmd: bytes = b"\x9d", # ICM-42688-P TEMP_DATA1 | 0x80 burst read
    rx_len: int = 14,
    tlp_channel: int = 2,
    tlp_tag: int = 1,
    seq: int = 1,
) -> bytes:
    """
    Constructs a 64-byte ASP_TLP_TYPE_DMA_CFG (0x11) TLP matching asp_tlp_auto_dma_cfg_t
    in include/asp_tlp64.h for dynamic DRDY Auto-DMA configuration.
    """
    hdr = struct.pack(
        "<BBBBIHHQ",
        ASP_TLP_TYPE_DMA_CFG,
        0x00,
        tlp_tag & 0xFF,
        tlp_channel & 0xFF,
        0x40001000,
        4,
        seq & 0xFFFF,
        int(time.time() * 1e9) & 0xFFFFFFFFFFFFFFFF,
    )
    tx_padded = (tx_cmd[:8]).ljust(8, b"\x00")
    edge = 1 if rising_edge else 2
    cfg_payload = struct.pack(
        "<BBBBBBBB8sBBB",
        cmd & 0xFF,
        channel_id & 0xFF,
        trigger_pin & 0xFF,
        edge,
        bus_type & 0xFF,
        bus_id & 0xFF,
        len(tx_cmd) & 0xFF,
        rx_len & 0xFF,
        tx_padded,
        tlp_channel & 0xFF,
        tlp_tag & 0xFF,
        (trigger_pin >> 8) & 0xFF,
    )
    pad = b"\x00" * (40 - len(cfg_payload))
    return hdr + cfg_payload + pad + struct.pack("<I", 0xEFBEADDE)
