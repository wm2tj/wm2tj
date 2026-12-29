wm2tj
wm2 をもとにした改造版のウィンドウマネージャー。2026-10 から数台のノート PC (Xubuntu 系) で日常使用しながら改造している。

変更点
- 移動/リサイズ時の 50ms ポーリングを廃止、-O2 ビルド
- xfce4-panel 対応（DOCK 窓は枠なし最前面、タスクリスト/ページャー用 EWMH、strut）
- タブ文字を Xft + UTF-8（日本語タイトル）
- タブ長固定 tab_length（既定 300px、0 で伸縮）
- Whisker Menu 対応（TYPE_MENU を枠なし・フォーカス付きで表示）
- `pkill -HUP -x wm2tj` で同じ PID のまま再起動（設定再読込、窓のデスクトップ維持）。ルートメニューにも項目あり
- タブの光沢グラデーション tab_gloss、ARGB 窓の透過（picom）
- 最大化: タブのダブルクリックで最大化⇔復元（間隔 double_click_time、既定 1300ms）。
  アプリからの _NET_WM_STATE（最大化・全画面）にも従う。全画面はパネルより前面
- 最小化: タブの中クリック（タッチパッドは3本指タップ）。戻すのはタスクリストか、背景の右クリックで出るメニュー
- タッチパッドのダブルタップが背景クリックに化けてカーソルが飛ぶ問題を修正
- 窓の中をクリックすると前面に出る（フォーカスはポインタ追従のまま。ホイールでは出ない）
- 既定の見た目＝青い光沢タブ＋白い細枠（tab_gloss none で元の灰色）。タブの太さ tab_width（既定32px）
- 別デスクトップの窓へフォーカスを戻そうとしてキーボードが効かなくなる不具合を修正
- Whisker Menu を閉じた後にフォーカスが外れ、IME（fcitx5）が切り替わらなくなる不具合を修正

操作
  タブ左ドラッグ=移動 / タブWクリック=最大化 / タブ中クリック=最小化
  タブの四角=閉じる / 枠の右下=リサイズ
  背景の左クリック=窓の切替 / 背景の右クリック=メニュー
  別のデスクトップへ移す=パネルのタスクリストでボタンを右クリック→「別のワークスペースへ移動」

ビルドと導入
  sudo apt install g++ make libx11-dev libxext-dev libxmu-dev libxft-dev libxi-dev libfontconfig-dev picom
  make && sudo install -m755 wm2tj /usr/local/bin/wm2tj
  sudo install -m755 wm2-session /usr/local/bin/wm2-session      # fcitx5/picom/xfce4-panel を起動して wm2tj を exec
  sudo make install-session   # wm2-session と wm2tj.desktop（上の階層の Makefile）
  ※ wm2-session は XDG_CONFIG_DIRS/XDG_DATA_DIRS を Xubuntu と同じにする（パネルのメニューを Xfce と揃える）。また polkit エージェント・壁紙（wm2-wallpaper）も起動し、
    ~/.wm2rc が無ければ wm2-menu-gen で作る。nm-applet・blueman-applet・xfce4-power-manager は wm2tj-bar が無いときだけ（バーと役割が重なるため）
  ※ .desktop の Exec に sh -c '...' を書くと Xsession が引用符を無視して起動しない。起動処理は wm2-session に書く。

docs/
  開発記録.md               改造の経緯・原因・テスト方法（作業記録からの抜粋）

extras/
  wm2rc.sample              -> $(PREFIX)/share/wm2tj/  ~/.wm2rc が無いとき wm2-menu-gen がこれを設定部分にして作る
                               （手で ~/.wm2rc にコピーしてもよい。メニューは wm2-menu-gen で追記）
  wm2-menu-gen              -> ~/.local/bin/  右クリックメニュー（お気に入り→wm2tj→カテゴリ）を ~/.wm2rc に生成
                               お気に入りは ~/.config/wm2tj/favorites。無ければ wm2tj-bar のお気に入り
                               （~/.config/wm2tj-bar/favorites）→ Whisker Menu のお気に入り の順に写して作る
                               お気に入りの後に submenu "wm2tj"（設定…・お気に入りの編集…・壁紙を変更）を出す
                               壁紙の項目は wm2-wallpaper があるときだけ
                               末尾の「ログアウト」「サスペンド」「再起動」「シャットダウン」は session-logout を呼ぶ
                               （PATH に無ければ ~/.local/bin/session-logout）
                               --settle N: アプリのフォルダとお気に入りが N 秒動かなくなるまで待ってから作る（最大 60 秒）
                               --hup: メニューが変わったときだけ wm2tj に反映させる。今の wm2tj は次にメニューを開いたとき自分で読み直すので
                               （ルート窓の _WM2TJ_MENU_RELOAD で判定）何もしない。古い wm2tj にだけ HUP。同じ内容なら ~/.wm2rc を書き直さない
                               手書きのフォルダは「# --- your own entries, kept by wm2-menu-gen ---」と「# --- end of your own entries ---」の間に
                               書くと、お気に入りの下に出て、作り直しても残る（目印の行より上に書いたものはお気に入りより上）
                               Wayland 版 (wm2tj-wl) のセッションで作ると、「バーの設定…」「画面をロック」が加わり、ログアウトは確認してから、フォルダ「wm2tj」は分類の下になる
  wm2tj-settings            -> ~/.local/bin/  wm2tj の設定 GUI（GTK3/Python、.wm2rc の見た目を変えて HUP）。メニュー wm2tj → 設定…
                               上に色のテーマ（光沢: 青・シルバー・グラファイト・紫・黄、単色: クラシック・墨・紺・白・黄、模様: 大理石・チタン・チタン (金)・ラメ）、個別の色は「色を個別に変える」の中
  wm2tj-favorites           -> ~/.local/bin/  お気に入りの編集 GUI（~/.config/wm2tj/favorites）。メニュー wm2tj → お気に入りの編集…
                               ファイルが無い間は wm2-menu-gen と同じ順（wm2tj-bar → Whisker Menu）で一覧を出し、最初の変更で作る
                               「適用」で wm2-menu-gen --hup を走らせる（右クリックメニューは次に開いたときに追従。再起動しない）。
                               wm2-menu-sync.path が動いていればそちらに任せる
                               一番上に wm2tj 組み込みの「ターミナル」（~/.wm2rc の new_label / new_window）も出る。
                               別の端末を使うなら削除できる（new_label none にする。名前はコメントに残す）。戻すには右の一覧の先頭から追加
  wm2-menu-sync.path/.service -> ~/.local/share/systemd/user/  任意。アプリの追加・削除を右クリックメニューに反映する
                               systemd user の path ユニット。systemctl --user daemon-reload &&
                               systemctl --user enable --now wm2-menu-sync.path で有効化。systemd の無い環境では使わない
                               （お気に入りの変更は wm2tj-favorites と wm2tj-bar が自分で反映するので、これは無くてもよい）
                               wm2-menu-gen --settle 3 --hup を走らせる。メニューは次に開いたときに wm2tj が読み直すので再起動しない
                               （古い wm2tj では HUP。パッケージをまとめて入れても静かになってから 1 回）
  wm2-wallpaper             -> ~/.local/bin/  壁紙（~/.config/wm2tj/wallpaper に保存。GNOME のスキーマがあればそちらにも書く。--choose で選ぶ。Wayland（wm2tj-wl など）では swaybg で出す）。メニュー wm2tj → 壁紙を変更、wm2tj-settings の「壁紙」
                               貼るのは feh / xwallpaper / hsetroot のどれか、選ぶのは zenity / yad / PyGObject の GTK ダイアログのどれか
  Makefile                  上の 4 本・session-logout・power-dialog・翻訳・systemd ユニットを入れる。make install（/usr/local）か make install PREFIX=$HOME/.local
                               画面の文字は英語が元で gettext（text domain "wm2tj"）。訳は po/ja.po
                               文字を変えたら make pot → msgmerge -U po/ja.po po/wm2tj.pot → 訳を足して make
  session-logout            -> ~/.local/bin/  Xfce なら xfce4-session-logout、wm2tj なら wm2tj を終了。
                               --halt/--reboot/--suspend/--hibernate は systemctl へ。Whisker の電源ボタンもこれに向ける:
                               xfconf の /plugins/plugin-<id>/command-shutdown 等（パネル停止中に書く）
                               --ask を付けると power-dialog で確認してから実行（wm2tj のメニューとパネルの電源ボタンが使う）。
                               power-dialog は同じ場所か PATH から探し、起動できなければ zenity で確認
  wm2-swipe.c               -> ~/.local/bin/wm2-swipe  3 本指の横スワイプで仮想デスクトップ移動（C、XInput 2.4 のジェスチャーを
                               root でパッシブグラブ。root 権限も input グループも不要。右=次・左=前、-r で逆、-w で端から折り返し、
                               -f 指の数、-t しきい値。libxi-dev があるときだけビルド。wm2-session が起動する）
  wm2-pinch.c               -> ~/.local/bin/wm2-pinch  2 本指ピンチで Chrome / Chromium を拡大縮小（C。X11 の Chrome は XInput 2.4 の
                               ピンチを自分では受け取らないので、ルート窓でピンチを受け（グラブなし: ピンチに対応したアプリの邪魔をしない）、
                               ポインタの下が対象のアプリなら Ctrl+ホイールを XTest で送る。広げる=拡大・狭める=縮小、指を動かしている間に段階的に。
                               対象は ~/.wm2rc の pinch_apps（WM_CLASS の部分一致、既定 "chrome chromium"、none で無効）か -a、
                               感度は pinch_step（既定 1.12、大きいほど鈍い）か -s。~/.wm2rc は変わっていればピンチの始まりに読み直す。-v でログ。
                               libxi-dev と libxtst-dev があるときだけビルド。wm2-session が起動する（libinput-gestures の設定にピンチがあれば起動しない）。
                               ルート窓のジェスチャーは X で 1 クライアントしか受けられないので、2 重に起動すると後のほうがメッセージを出して終わる）
  wm2-tappaste.c            -> ~/.local/bin/wm2-tappaste  タッチパッドの中クリック（3 本指タップ）で Ctrl+C の内容を貼る（C。X11 の中クリックは
                               選択した文字 (PRIMARY) を貼るので、ルート窓で中ボタンを同期グラブし、押したのがタッチパッドなら CLIPBOARD の文字を
                               PRIMARY に写して（自分が PRIMARY を持つ）から押下をアプリへ流す。マウスの中ボタンは今までどおり選択した文字。
                               クリップボードが空・文字でないときは何もしない。~/.wm2rc の tap_paste（clipboard／primary、既定 clipboard）か -m、
                               タッチパッドの見分けは tapping のある機器か名前に touchpad/trackpad/glidepoint（-d で名前の語を指定）。-v でログ。
                               libxi-dev があるときだけビルド。wm2-session が起動する。2 重に起動すると後のほうがメッセージを出して終わる）
  power-dialog              -> ~/.local/bin/  電源の確認画面（GTK3/Python。画面を暗くして中央にカード。
                               シャットダウン・再起動・サスペンド・ログアウトを選べる。選んだオプションを出力）
  panel-power/*.desktop     -> ~/.config/xfce4/panel/launcher-<id>/  パネル右端の電源ボタン（ランチャー）の項目。
                               items に 01〜04 の順で登録、arrow-position 0（5 だと矢印がアイコンに重なる）。
                               アイコン＝シャットダウン、▾ で再起動・サスペンド・ログアウト
  wm2_badge-symbolic.svg    -> /usr/share/icons/hicolor/scalable/places/ (ログイン画面のバッジ)
  lightdm-greeter-gtk.css   -> /var/lib/lightdm/.config/gtk-3.0/gtk.css (セッション選択ボタンを黄色に)
  lightdm-sessions/*.desktop -> /usr/share/lightdm/sessions/ (ログイン画面のセッション名を日本語化・重複を隠す)
  autostart-picom-disable.desktop -> ~/.config/autostart/picom.desktop (Xfce セッションで picom を起動させない)
