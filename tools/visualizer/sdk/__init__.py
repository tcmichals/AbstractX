"""
AbstractX Studio Plugin SDK Module
"""
import sys
from . import board_bridge, tlp
from .context import PluginTab, PluginTransport, StudioContext
from .plugin import AbstractXStudioPlugin

_pkg = sys.modules.get(__name__)
if _pkg is not None:
    sys.modules.setdefault("sdk", _pkg)
    sys.modules.setdefault("tools.visualizer.sdk", _pkg)

__all__ = [
    "AbstractXStudioPlugin",
    "PluginTab",
    "PluginTransport",
    "StudioContext",
    "board_bridge",
    "tlp",
]
