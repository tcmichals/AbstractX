"""
AbstractX Studio Plugin SDK
---------------------------
Base class and interfaces for building Level 2 extensible domain instruments
(e.g., flight deck, ESC configurator, rover telemetry, gimbal control)
on top of the AbstractX Studio Dear ImGui framework.
"""

import sys
from abc import ABC, abstractmethod
from typing import Dict, Any, Optional

# Ensure both import paths (`sdk.plugin` and `tools.visualizer.sdk.plugin`)
# share the exact same module object so issubclass checks never fail.
_mod = sys.modules.get(__name__)
if _mod is not None:
    sys.modules.setdefault("sdk.plugin", _mod)
    sys.modules.setdefault("tools.visualizer.sdk.plugin", _mod)

class AbstractXStudioPlugin(ABC):
    """
    # @impl [SPEC-STUDIO-06] tools/visualizer/sdk/plugin.py
    Base class for AbstractX Studio domain plugins.
    
    Subclasses implement this interface to render custom domain instruments,
    consume decoded CTF 1.8 / 64-byte TLP packets, and add custom menu items
    without needing any knowledge of OpenGL/GLFW/windowing boilerplate.
    """
    
    def __init__(self, name: str, version: str = "1.0"):
        self.name = name
        self.version = version

    def on_init(self, context: Dict[str, Any]) -> None:
        """
        Called once during studio initialization.
        Use this to register fonts, color schemes, or setup ImPlot contexts.
        """
        pass

    def on_tlp_packet(self, tlp_header: Dict[str, Any], payload_dict: Dict[str, Any]) -> None:
        """
        Called when a new 64-byte TLP frame arrives over UDP / shared SRAM.
        """
        pass

    @abstractmethod
    def render_ui(self, delta_time: float = 0.0, state: Optional[Any] = None) -> None:
        """
        Called per-frame to render domain-specific ImGui / ImPlot widgets.
        Can receive an optional shared application state dictionary/object.
        """
        pass

    def render_menu_items(self) -> None:
        """
        Optional: Called inside the main Studio menu bar to inject plugin-specific tools or actions.
        """
        pass

    def on_shutdown(self) -> None:
        """
        Optional: Called once when Studio exits so plugins can close sockets,
        stop worker threads, or terminate subprocesses cleanly.
        """
        pass
