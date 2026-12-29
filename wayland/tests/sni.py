"""トレイの試験用の常駐アプリ (StatusNotifierItem + dbusmenu)。受けた呼び出しを 1 行ずつ書き出す。
    sni.py ID [ICONNAME]      アイコン名が無ければ赤い四角の絵を送る"""
import os, sys
from gi.repository import Gio, GLib

ident, icon = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else ""
ITEM, MENU = "org.kde.StatusNotifierItem", "com.canonical.dbusmenu"
XML = """<node><interface name="org.kde.StatusNotifierItem">
<property name="Id" type="s" access="read"/><property name="Title" type="s" access="read"/>
<property name="Status" type="s" access="read"/><property name="IconName" type="s" access="read"/>
<property name="IconPixmap" type="a(iiay)" access="read"/><property name="Menu" type="o" access="read"/>
<property name="ItemIsMenu" type="b" access="read"/>
<method name="Activate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
<method name="SecondaryActivate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
<method name="Scroll"><arg type="i" direction="in"/><arg type="s" direction="in"/></method>
<method name="ProvideXdgActivationToken"><arg type="s" direction="in"/></method>
<signal name="NewStatus"><arg type="s"/></signal></interface>
<interface name="com.canonical.dbusmenu">
<method name="GetLayout"><arg type="i" direction="in"/><arg type="i" direction="in"/><arg type="as" direction="in"/>
<arg type="u" direction="out"/><arg type="(ia{sv}av)" direction="out"/></method>
<method name="AboutToShow"><arg type="i" direction="in"/><arg type="b" direction="out"/></method>
<method name="Event"><arg type="i" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/><arg type="u" direction="in"/></method>
</interface></node>"""
V = GLib.Variant
status = "Active"


def say(*a):
    print(*a, flush=True)


def node(i, props, kids=()):
    return (i, {k: V("b" if isinstance(v, bool) else "i" if isinstance(v, int) else "s", v)
                for k, v in props.items()}, [V("(ia{sv}av)", k) for k in kids])


def layout(i):
    lazy = [node(31, {"label": "Lazy one"})] if i == 3 else []
    tree = {
        1: node(1, {"label": "_Open"}),
        2: node(2, {"label": "Checked", "toggle-type": "checkmark", "toggle-state": 1}),
        3: node(3, {"label": "More", "children-display": "submenu"}, lazy),
        4: node(4, {"type": "separator"}),
        5: node(5, {"label": "Grey", "enabled": False}),
        6: node(6, {"label": "Unseen", "visible": False}),
        7: node(7, {"label": "Leave tray"}),
    }
    return tree[i] if i else node(0, {"children-display": "submenu"}, tree.values())


def call(conn, sender, path, iface, method, args, inv):
    global status
    a = args.unpack()
    if method == "GetLayout":
        inv.return_value(V("(u(ia{sv}av))", (1, layout(a[0]))))
        return
    if method == "AboutToShow":
        inv.return_value(V("(b)", (True,)))
        return
    say(method, *([bool(a[0])] if "Token" in method else a[:2]))
    inv.return_value(None)
    if method == "Event" and a[0] == 7:
        status = "Passive"
        conn.emit_signal(None, "/StatusNotifierItem", ITEM, "NewStatus", V("(s)", (status,)))


def prop(conn, sender, path, iface, name):
    return {
        "Id": V("s", ident), "Title": V("s", "Tip of " + ident), "Status": V("s", status),
        "IconName": V("s", icon), "Menu": V("o", "/Menu"), "ItemIsMenu": V("b", False),
        "IconPixmap": V("a(iiay)", [] if icon else [(16, 16, b"\xff\xff\x00\x00" * 256)]),
    }[name]


bus = Gio.bus_get_sync(Gio.BusType.SESSION)
info = Gio.DBusNodeInfo.new_for_xml(XML)
bus.register_object("/StatusNotifierItem", info.lookup_interface(ITEM), call, prop, None)
bus.register_object("/Menu", info.lookup_interface(MENU), call, None, None)


def register(*_):
    bus.call("org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
             "RegisterStatusNotifierItem", V("(s)", (bus.get_unique_name(),)), None, 0, 3000, None, None)
    say("registered")


Gio.bus_watch_name(Gio.BusType.SESSION, "org.kde.StatusNotifierWatcher", 0, register, None)
GLib.timeout_add_seconds(60, sys.exit)
GLib.MainLoop().run()
