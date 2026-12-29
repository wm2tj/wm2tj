#!/usr/bin/env python3
"""wm2tj-favorites を本物の画面 (GTK) のまま動かし、ボタンを順に押す。
   favorites-drive.py <wm2tj-favorites> 手順...
手順: add=<desktop id> (terminal で端末) / remove=<行> / up=<行> / down=<行> /
      command=<名前>=<コマンド> / apply / revert / dirty (未適用かを出力) / list (左の一覧を出力)"""
import sys, time
script, steps = sys.argv[1], sys.argv[2:]
sys.argv = [script]
ns = {"__name__": "wm2tj_favorites", "__file__": script}
exec(compile(open(script, encoding="utf-8").read(), script, "exec"), ns)
Gtk, GLib = ns["Gtk"], ns["GLib"]
win = ns["FavoritesWindow"]()
win.show_all()


def pump(ms=100):
    end = time.time() + ms / 1000
    while time.time() < end:
        while Gtk.events_pending():
            Gtk.main_iteration()
        time.sleep(0.01)


def press(button):
    if not button.get_sensitive():
        print("押せない:", button.get_tooltip_text() or button.get_label())
    button.clicked()


def fav_row(n):
    win.fav_list.select_row(win.fav_list.get_row_at_index(int(n)))


pump(300)
for step in steps:
    what, _, arg = step.partition("=")
    if what == "add":
        for row in win.app_list.get_children():
            if arg == ("terminal" if row.app is None else row.app.get_id()):
                win.app_list.select_row(row)
                press(win.add_btn)
                break
        else:
            print("一覧に無い:", arg)
    elif what in ("remove", "up", "down"):
        fav_row(arg)
        press({"remove": win.del_btn, "up": win.up_btn, "down": win.down_btn}[what])
    elif what == "command":
        name, _, cmd = arg.partition("=")

        def fill():     # 「コマンドを追加」の画面に書き込んで「追加」
            dlg = next(w for w in Gtk.Window.list_toplevels()
                       if isinstance(w, Gtk.Dialog) and w.get_visible())
            grid = next(c for c in dlg.get_content_area().get_children() if isinstance(c, Gtk.Grid))
            grid.get_child_at(1, 0).set_text(name)
            grid.get_child_at(1, 1).set_text(cmd)
            dlg.response(Gtk.ResponseType.OK)
        GLib.timeout_add(200, fill)
        win.add_command()
    elif what == "apply":
        press(win.apply_btn)
        while win.regen and win.regen.poll() is None:
            pump(50)
    elif what == "revert":
        press(win.revert_btn)
    elif what == "dirty":
        print("dirty", win.dirty())
    elif what == "list":
        print("list", ",".join(r.label.get_text() for r in win.fav_list.get_children()))
    pump()
