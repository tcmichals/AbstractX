"""
AbstractX Studio SDK: Typed plugin context for registering tabs, transports, and source roots.
"""

import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Optional, Union

# Ensure both import paths (`sdk.context` and `tools.visualizer.sdk.context`)
# share the exact same module object.
_mod = sys.modules.get(__name__)
if _mod is not None:
    sys.modules.setdefault("sdk.context", _mod)
    sys.modules.setdefault("tools.visualizer.sdk.context", _mod)


@dataclass
class PluginTab:
    """A custom tab registered into Studio's CoreStudioTabBar by a plugin."""
    tab_id: str
    label: str
    render_fn: Callable[[float, Any], None]
    plugin_name: str = ""


@dataclass
class PluginTransport:
    """A custom live/sim transport registered into Studio's Connection bar & menu."""
    name: str
    connect_cb: Callable[[], None]
    disconnect_cb: Callable[[], None]
    status_cb: Callable[[], bool]
    label_cb: Optional[Callable[[], str]] = None
    plugin_name: str = ""


class StudioContext(dict):
    """
    Context passed to `AbstractXStudioPlugin.on_init(context)`.

    Subclasses `dict` so existing plugins using `context["state"]` or
    `context.get("repo_root")` remain 100% backwards-compatible while newer
    plugins can use typed properties and registration helpers.
    """

    def __init__(
        self,
        initial: dict[str, Any],
        *,
        on_register_tab: Callable[[PluginTab], PluginTab],
        on_register_transport: Callable[[PluginTransport], PluginTransport],
        on_add_source_root: Callable[[Path, str, str], Path],
        board_bridge: Any = None,
    ):
        super().__init__(initial)
        self._on_register_tab = on_register_tab
        self._on_register_transport = on_register_transport
        self._on_add_source_root = on_add_source_root
        self._board_bridge = board_bridge
        if board_bridge is not None and "board_bridge" not in self:
            self["board_bridge"] = board_bridge

    @property
    def state(self) -> Any:
        return self.get("state")

    @property
    def repo_root(self) -> Optional[Path]:
        return self.get("repo_root")

    @property
    def board_bridge(self) -> Any:
        return self._board_bridge

    def log(self, level: str, source: str, message: str) -> None:
        add_log = self.get("add_log")
        if callable(add_log):
            add_log(level, source, message)

    def register_tab(
        self,
        label: str,
        render_fn: Callable[[float, Any], None],
        *,
        tab_id: Optional[str] = None,
        plugin_name: str = "",
    ) -> PluginTab:
        tid = tab_id or (f"{plugin_name}:{label}" if plugin_name else label)
        tab = PluginTab(tab_id=tid, label=label, render_fn=render_fn, plugin_name=plugin_name)
        return self._on_register_tab(tab)

    def register_transport(
        self,
        name: str,
        *,
        connect_cb: Callable[[], None],
        disconnect_cb: Callable[[], None],
        status_cb: Callable[[], bool],
        label_cb: Optional[Callable[[], str]] = None,
        plugin_name: str = "",
    ) -> PluginTransport:
        transport = PluginTransport(
            name=name,
            connect_cb=connect_cb,
            disconnect_cb=disconnect_cb,
            status_cb=status_cb,
            label_cb=label_cb,
            plugin_name=plugin_name,
        )
        return self._on_register_transport(transport)

    def add_source_root(
        self,
        path: Union[str, Path],
        *,
        mode: str = "CPP",
        label: Optional[str] = None,
    ) -> Path:
        root = Path(path).resolve()
        lbl = label or root.name
        return self._on_add_source_root(root, mode.upper(), lbl)
