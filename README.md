# M5Stack TAB5 Serial Terminal

M5Stack TAB5 (ESP32-P4) 向けの VT100 互換スタンドアロンシリアルターミナルです。USBホスト、Port A TTL UART、MBUS TTL UARTを選択して、シリアル機器と双方向通信を行えます。

## ブランチの運用

今後の開発基準は **`feature/sd-serial-log`** です。2026-12-23に`feature/sd-file-transfer`と`fix/tab5-tddi-startup`を順にマージし、SDファイル転送とST7121/ST7123のLCDリセット修正・起動診断を取り込みました。GitHubの既定ブランチも`feature/sd-serial-log`です。

**`master`**（本リポジトリの基本機能ブランチ）は`b78f4f8`のLocal Echo追加までの版を保存します。通常の追加開発はここへマージせず、`feature/sd-serial-log`側で進めます。取り込み元のブランチは作業履歴として残します。

## 特徴

- **USB ホスト CDC-ACM 対応** — VCP チップ（CH34x / CP210x / FTDI）および標準 CDC-ACM デバイス（Raspberry Pi USB ガジェット等）に対応
- **VT100 ターミナルエミュレーション** — カーソル移動・スクロール領域・画面消去・SGR カラー（8色 + 輝度、256色、Truecolor 近似）
- **UTF-8 日本語表示** — IPAゴシックフォントを内蔵し、UTF-8 マルチバイト文字（ひらがな、カタカナ、漢字等）の表示に対応
- **表示レイアウト切り替え** — 設定画面から「Small (16px, 160×43)」「Large (28px, 91×25)」「Large (28px, 80×25)」を選択可能。80列Largeは左右の余白で端末領域を示す
- **pending wrap（遅延折り返し）** — VT100 仕様に準拠した行末処理。余分なスクロールを防止
- **DSR / DA 応答** — `ESC[6n`（カーソル位置報告要求）および `ESC[c`（デバイス属性要求）に応答。bash/readline がブロックしない
- **共有 RX 256 KB PSRAMリングバッファ** — USB・Port A・MBUS UARTの大量出力やSixelの連続受信を吸収。PSRAM確保失敗時のみ16KB内部RAMへ安全にフォールバック
- **GUI 設定画面** — `Ctrl+Alt+S` で設定画面を開き、接続・表示設定と**Japanese Input (SKK)**設定を分けて表示。Connection & Displayの7項目は固定パネル内に収め、二択項目はタッチで直接切替、多値項目は固定候補パネルから一度のタッチで選択し、Save & CloseでNVSへ保存。`Esc`は候補パネル、次の`Esc`は未保存の設定画面を取り消す
- **ローカル Echo Back** — 接続先に設定コマンドを送らず、Tab5自身が送信済みキー入力を表示するON/OFF設定
- **BEL通知** — 接続先からのBELL文字（`0x07`）に対して、画面フラッシュ、内蔵スピーカー、両方、または無効を設定可能
- **SDファイル転送** — `Ctrl+Alt+T`の専用画面でPlain送信、XMODEM/YMODEM/ZMODEM送受信。ZMODEM自動受信、8.3短縮命名、非上書き保存に対応
- **SD受信ログ** — 選択中の接続から受信した生バイト列をmicroSDの単一ファイルへ非同期追記。カード障害時も端末表示・通信を優先して継続
- **ローカルかな漢字変換** — TAB5上でローマ字をかなへ変換し、ユーザー・補助・システムSKK辞書から候補を選択。確定したUTF-8だけをシリアル接続へ送信
- **差分描画** — 変更行のみ再描画する行単位ダーティフラグで高速表示
- **タッチ・バックスクロール** — PSRAM上に最大512物理行を揮発保持し、通常の端末画面を上下へドラッグして過去ログを行単位で確認
- **Sixel Basic グラフィック** — `img2sixel`やSixel対応アプリが送るDEC Sixel画像を、PSRAM上の固定ライブ画面へ表示

## ハードウェア構成

| コンポーネント | 仕様 |
|:---|:---|
| メインボード | M5Stack TAB5 (ESP32-P4 rev1.0) |
| ディスプレイ | 5インチ IPS TFT 1280×720 (MIPI-DSI) |
| キーボード | TAB5 Keyboard (I2C 0x6D, SDA=GPIO0, SCL=GPIO1, INT=GPIO50) |
| USB ホスト | USB Type-A ポート (USB 2.0 High-Speed) |
| TTL UART | Port A（GPIO53/54, UART1）またはMBUS（GPIO6/7, UART2）を設定画面から選択 |

LCDはILI9881C + GT911、ST7123、ST7121を自動識別します。ST7121/ST7123では、LCD_RSTをLOW出力した後、HIGH出力ではなく入力プルアップで解除します。自動識別前の準備とIOエキスパンダ初期化も同じ要件に合わせています。旧ILI9881C版の本リセットは従来のLOW/HIGH出力を維持します。修正内容と実機の確認項目は[`docs/lcd_startup_fix.md`](docs/lcd_startup_fix.md)を参照してください。

## ターミナル仕様

| 項目 | Small フォント | Large フォント（デフォルト） | Large 80列 |
|:---|:---|:---|:---|
| 表示列数 | 160 列 | 91 列 | 80 列 |
| 表示行数 | 43 行 | 25 行 | 25 行 |
| フォントサイズ | 16 px | 28 px | 28 px |
| フォント種別 | IPAゴシック (lv_font_cjk_16) | IPAゴシック (lv_font_cjk_28) | IPAゴシック (lv_font_cjk_28) |
| 表示領域 | 1280×688 px（下部12pxはSixel用の余り領域） | 1280×700 px | 中央1120×700 px（左右各80pxは控えめな青灰色の余白） |
| カラー | 16色（ANSI 8色 + 輝度ビット）、256色近似、Truecolor 近似 | 16色（ANSI 8色 + 輝度ビット）、256色近似、Truecolor 近似 | 16色（ANSI 8色 + 輝度ビット）、256色近似、Truecolor 近似 |

## キーバインド

### ローカル操作（Tab5 上で処理）

| キー | 動作 |
|:---|:---|
| Ctrl+Alt+C | Tab5の画面・揮発性バックスクロール・ライブSixel画像をローカルでクリア。接続先へは送信しない |
| Ctrl+L | 画面強制再描画 |
| Ctrl+Alt+S | 設定画面を開く / 閉じる |
| Ctrl+Alt+T | SDファイル転送画面を開く。転送中の通常キーは接続先へ送らない |
| Esc（転送画面） | 子パネル取消、転送前は閉じる、転送中はキャンセル要求。終了処理完了までは画面を保持 |
| Esc（設定画面） | 候補パネルを取り消す。候補パネルがなければ、未保存の設定変更を破棄して設定画面を閉じる |
| Ctrl+Alt+J | TAB5ローカルの入力モードを Direct / Japanese (SKK) の間で一時的に切り替える |
| Esc（バックスクロール中） | 履歴表示をやめ、最新のライブ端末画面へ戻る。接続先へは送信しない |

通常端末での`Ctrl+C`はローカル操作ではありません。従来どおり選択中の接続先へ`0x03`を送るため、シェル・CLIアプリケーションのSIGINT／キャンセル操作として使用できます。

### タッチ・バックスクロール

通常の端末画面では、画面を**上下にドラッグ**して、接続先から流れた過去ログを確認できます。LVGLの標準スクロールコンテナは使わず、固定行Canvasの描画元だけを切り替えるため、端末画面そのものの座標やレイアウトは動かしません。

| タッチ操作 | 動作 |
|---|---|
| 下へドラッグ | 指の移動量に応じて内容も下へ移動し、過去の行を表示する |
| 上へドラッグ | 指の移動量に応じて内容も上へ移動し、最新画面側へ戻る |
| 履歴表示中の短いタップ | 最新のライブ画面へ戻る |
| 履歴表示中のEsc | 最新のライブ画面へ戻る |
| 横方向の移動 | 無視する |

表示位置は現在のフォントの**行高単位**です。Largeなら約28px、Smallなら約16pxの縦移動ごとに1行移動します。指を下へ2行分動かして離すと2行前の内容が表示されます。慣性スクロールやピクセル単位の中間描画は行わず、速いドラッグでは中間描画を間引いても最終行位置を優先します。

履歴はPSRAMの固定長リングバッファに**最大512物理行**保持します。Smallでは約11.9画面、Largeでは約20.5画面に相当します。UTF-8/CJKの全角幅、ANSI前景・背景色、太字を行セルのまま保持します。履歴を読んでいる間もUSB／Port A／MBUSの受信・VT100解析は継続します。新しい出力で読んでいる行がずれないよう表示位置を補正し、最古行が上書きされた場合だけ保持可能な最古位置へ寄せます。

> **制限:** 履歴は揮発性です。再起動、電源断、Tab5のCtrl+Alt+C画面クリア、リモートのRIS（`ESC c`）、またはフォントサイズ切替で消去されます。リモートの`CSI 2 J`（通常の`clear`）は履歴を保持します。`CSI 3 J`は履歴だけを消去します。Sixel画像そのものは履歴へ保持しません。通常のLF改行による全画面上スクロール時は画像も上へ追従しますが、履歴表示中には再表示しません。現在の端末はalternate screen buffer（`CSI ? 1049 h/l`）を実装していないため、`vim`、`less`、`top`、`tmux`などの全画面アプリケーションは通常の端末ほど正確には扱えません。

設定画面、設定の固定候補パネル、Dictionary Editor、ファイル転送画面では端末バックスクロールを無効化します。日本語IMEの未確定入力がある状態で過去ログへドラッグすると、未確定入力は取り消されます。履歴表示中に通常キーを押す場合も、先にライブ画面へ戻ってから既存の送信処理を行います。

### Sixel Basic グラフィック

TAB5は、接続先から送られる**DEC Sixel**形式の画像をライブ端末画面へ表示できます。これはPNG/JPEGファイルを直接受け取る機能ではありません。接続先側で[`img2sixel`](https://github.com/saitoha/libsixel)やSixel対応の`gnuplot`などが、Sixel制御シーケンスを端末へ送る必要があります。

表示面はステータスバーを除く**1280×700 logical px**です。Smallおよび通常のLarge (91×25)は全幅を使います。Large (80×25)では、中央の端末領域に対応する**1120×700 px**へ画像をクリップし、左右の余白には表示しません。TAB5は画像を自動拡大・縮小しないため、使用中のレイアウトに合わせて画像出力サイズを調整してください。対応する入力は7-bit DCS（`ESC P ... q ... ESC \\`）と8-bit DCS/ST、256色パレット、RGB/HLS色定義、repeat、raster attributes、`$`／`-`です。PSRAM確保に成功した起動では、Primary DA問い合わせ（`ESC[c`）へSixel capabilityを含む`ESC[?1;4c`で応答します。

```sh
# 接続先での例。Smallまたは通常のLarge (91x25)向け。
img2sixel -w 1280 -h 700 image.png

# Large (80x25)向け。中央の端末領域に合わせる。
img2sixel -w 1120 -h 700 image.png
```

#### 大きな画像を送る際の速度制限

Sixelデータを`cat`などで一度に送ると、送信側の出力速度がTAB5のデコード処理を上回り、`USB RX ringbuf overflow`が起きる場合があります。この場合、接続先で[`pv`](https://www.ivarch.com/programs/pv.shtml)のレート制限を使うと、Sixelバイト列を変更せずに転送速度だけを下げられます。

```sh
# 既存のSixelファイルを約10 KiB/sで送る。-q は進捗表示を端末へ混ぜないため必須。
pv -q -L 10k image.sixel

# img2sixelの出力を直接制限して送る場合（91列Large）。
img2sixel -w 1280 -h 700 image.png | pv -q -L 10k

# 80列Largeの場合。
img2sixel -w 1120 -h 700 image.png | pv -q -L 10k
```

最初は低めの値（例: `10k`）でオーバーフローログが出ないことを確認し、`20k`、`40k`のように段階的に上げてください。安定している最高速度の半分から75%程度を常用値にすると、シェルの通常出力などが重なっても余裕を確保できます。Debian/Raspberry Pi OSで`pv`が未導入なら、`sudo apt install pv`で導入できます。

通常は空行から画像を出力してください。Sixel画像は現在のテキストカーソル位置を左上にして表示され、既定のDECSDM（`CSI ? 80 h`）では画像下の次のテキスト行へカーソルが移動します。`CSI ? 80 l`では画面外をクリップし、カーソルや端末行を動かしません。

> **Sixelの制限:** 画像はライブ画面専用で、タッチ・バックスクロール、Flash、SDカード、alternate screenには保存しません。通常テキストのLF改行とローカルEchoのEnterによる全画面上スクロールでは、画像も上へ追従し、上端へ出た部分だけが失われます。タッチ履歴では画像を表示しません。自動折返し、Index、Next Line、部分スクロール、明示的な`CSI S`／`CSI T`、行挿入・削除では画像を全消去します。文字の描画・行消去では、そのセル範囲と重なる画像だけを消去します。`CSI 2 J`、フォント切替、RIS、`Ctrl+Alt+C`のローカル画面クリアではライブ画像全体を消去します。1個のDCS本文は最大1 MiB、画像は1280×700 pxまでです。上限超過・不正なDCS・受信オーバーフローはその画像だけを破棄し、後続の端末出力を保護します。DCS終端が欠落した場合も、残った画像データを終端まで破棄するか、250msの無受信後に通常端末へ復帰します。kitty graphics protocol、iTerm2 inline image、ReGIS、`XTSMGRAPHICS`の詳細問い合わせは未対応です。詳細は[`docs/sixel_basic_design.md`](docs/sixel_basic_design.md)を参照してください。

### ローカル Echo Back

設定画面の **Echo Back** は、Tab5がキーボードから送信した入力を**Tab5上だけで先行描画する**機能です。接続先の設定は変更せず、`stty` を含む設定コマンドも送信しません。初期値は **OFF** で、選択内容はNVSに保存され、再起動後も維持されます。

| 設定 | 動作 |
|:---|:---|
| OFF（初期値） | Tab5は接続先から受信したデータのみを表示します。接続先がエコーする通常のシェルや端末ではこちらを使用します。 |
| ON | キー入力の送信成功後、通常文字列、Enter、Tab、Backspace、Delete/Del、左/右カーソルをTab5上でローカル描画します。送信内容自体は選択中の接続先へ従来どおり転送されます。 |

> **注意:** 接続先も同じ入力をエコーする状態でONにすると、入力文字が二重に表示されます。接続先が入力を表示しない機器やアプリケーションで使用してください。上/下、Home/End、Page、Insert、ファンクション、Escape、Alt/Ctrl修飾キーは、接続先側の状態に依存するためローカルには描画しません。

### 設定画面

`Ctrl+Alt+S`で開く設定画面は、**Connection & Display**と**Japanese Input (SKK)**を分けて表示します。値をタッチしても、その時点ではNVS・接続方式・画面表示は変更されません。**Save & Close**で保存・適用し、Escは開いている候補パネル、次のEscは設定画面全体をキャンセルします。

左側のConnection & Displayは、下表の7項目を高さ56 px・行間4 pxの固定行として縦に並べます。末尾の**RX Log (SD)**も同じパネル内に収め、パネル下端との間に10 pxの余白を確保しています。下部の**Save & Close**の拡張タッチ領域とも重なりません。

| 区分 | 項目 | 選択肢 | 操作 |
|:---|:---|:---|:---|
| Connection & Display | Baud Rate | 9600 / 19200 / 38400 / 57600 / 115200 / 230400 / 460800 / 921600 | 固定候補パネル |
|  | Interface | USB Serial / PortA UART (GPIO53/54) / MBUS UART2 (GPIO6/7) | 固定候補パネル |
|  | Log Level | NONE / ERROR / WARN / INFO / DEBUG / VERBOSE | 固定候補パネル |
|  | Font Size | Small (160×43) / Large (91×25) / Large (80×25) | 固定候補パネル。実際に切り替えると端末、履歴、ライブSixel画像をクリア |
|  | Echo Back | OFF / ON | 直接トグル |
|  | Bell | Off / Visual / Sound / Visual + Sound | 固定候補パネル |
|  | RX Log (SD) | OFF / ON | 直接トグル |
| Japanese Input (SKK) | Input Mode | Direct / Japanese (SKK) | 直接トグル |
|  | Punctuation | Japanese (JP) / ASCII / Fullwidth | 固定候補パネル |
|  | Learning | Off (no learning) / Deferred (batch) / Manual save | 固定候補パネル |

### SDカード通信ログ

設定画面の **RX Log (SD)** を **ON** にして **Save & Close** を押すと、選択中のUSB Serial／Port A UART／MBUS UARTから**受信**した生のバイト列を、FAT32形式のmicroSDカード上の`/TAB5-LOG/TERMLOG.TXT`へ追記します。初期値は**OFF**で、設定はNVSへ保存されます。送信キー、Tab5が返すVT100応答、日時ヘッダは記録しません。したがってUTF-8、VT100制御列、Sixel本体を含め、端末が解析した入力を文字列化せずに保存します。

ファイル名はFATFSの長いファイル名設定に依存しない8.3形式です。ON/OFFや再起動をまたいでも同じファイルへ追記し、自動ローテーション・上書き・古いログの削除は行いません。PCへ取り出して退避または削除してください。ログが有効な間、SDライターは64 KiBごと、または2秒ごとの早い方で`fflush`と`fsync`を実行します。電源断時に失われ得る範囲は原則として最後の同期以降です。

ステータスラインの`Log:`は設定値だけでなく実際の書込み状態を示します。

| 表示 | 意味と扱い |
|:---|:---|
| `OFF` | 保留キューの書込み・同期・close・アンマウントまで成功して停止完了。SDログ用にはSDカードへアクセスしない。 |
| `ON` | カードをマウントし、`TERMLOG.TXT`へ追記可能。 |
| `FLUSH` | OFFを保存済み。新しいRXは受け付けず、要求前に受理したキューをFIFO順に書込み・`fflush`・`fsync`している。完了後にのみ`OFF`になる。 |
| `NoSD` | ONだがカード未挿入、未認識、またはマウント不能。30秒間隔で再試行する。 |
| `LOW` | 辞書交換用の安全余裕として2 MiB以下の空きを検出したため停止。不要なログを削除してOFF→ONで再開する。 |
| `FULL` | 実書込みで容量不足または容量不足を示す短い書込みを検出して停止。空きを作ってOFF→ONで再開する。 |
| `RO` | 書込み禁止・アクセス拒否を検出して停止。カード／権限を修正してOFF→ONで再開する。 |
| `IO` | SDMMC、書込み、同期、抜去などのI/O障害。ON中は30秒間隔で再マウントを試行する。FLUSH中の書込み・同期・close障害では、成功していない停止をOFFで隠さずこの表示を残す。 |
| `MEM` | ログ用PSRAMキューまたはワーカーを確保できなかった。端末自体は継続する。 |
| `ON+DROP`など | `+DROP`は、SDが一時的に受信量へ追従できずログ用キューから一部を捨てたことを示す付加状態。前半の媒体状態（例:`NoSD`、`IO`）は維持され、必要な自動再試行も続く。 |

ロガーはPSRAM上の256 KiB専用キューと低優先度タスクを使います。受信・VT100解析の経路はSD書込みを待たないため、遅いカード、書込み禁止、容量不足、物理抜去では**ログだけ**を停止または欠落表示にし、端末表示、Sixel、キーボード送信、接続先通信を優先します。カードを物理的に抜いた瞬間はTab5に検出ピンがないため、次のI/O失敗時に検出します。カードを自動フォーマットすることはありません。

**安全停止:** `RX Log (SD)`を**OFF**にして**Save & Close**すると、OFF要求と同時に新規ログ投入を止め、ステータスは`Log:FLUSH`になります。要求前に投入を始めたRXチャンクは停止境界として追跡されるため、すでに受理済みのデータは取りこぼさずに排出対象になります。最後のチャンクを保存した後も、`fflush`→`fsync`→`fclose`→アンマウントがすべて成功するまで`Log:OFF`には遷移しません。`FULL`、`RO`、`IO`などが発生した場合は、そのエラーを表示したまま残りの保留キューを安全に解放します。これは、未同期または保存不能なデータがあるのに停止成功を示すことを避けるためです。

Dictionary EditorのExport／Importや、ユーザー辞書をFlashへ手動保存した後のSDバックアップでは、ロガーが先に同期・closeしてから同じSDセッションを譲ります。操作中の受信はログ用PSRAMキューへ保留し、完了後は同じログファイルへの追記を再開します。長時間の辞書操作でキューまで満杯になった場合だけ`+DROP`になります。詳細な排他・障害回復仕様は[`docs/sd_serial_log_design.md`](docs/sd_serial_log_design.md)を参照してください。

### BELL（`0x07`）通知

接続先がBELL文字（`0x07`、一般に`BEL`または`\a`）を送ると、TAB5は設定画面の**Bell**に従ってローカル通知を行います。BEL自体は表示文字にならず、接続先へも返信しません。既定値は**Visual**です。

| Bell設定 | 動作 |
|:---|:---|
| Off | 通知しない |
| Visual（既定） | 端末表示領域を約85 msだけ白くフラッシュする |
| Sound | 内蔵ES8388スピーカーから短い音を鳴らす |
| Visual + Sound | 画面フラッシュと音を同時に行う |

音声出力のI2S1/ES8388初期化とスピーカー電源は、**Sound**または**Visual + Sound**で最初のBELを受信した時点まで行いません。音は2 kHz、約200 msで、I2Sの左右チャネルへ同じ短音を出力します。Bellごとに、ES8388をミュートしたまま外部スピーカーアンプを100 ms以上安定化してから出力を開始し、再生完了後はES8388を再度ミュートしてアンプを無効化します。このため、Bellを鳴らしていない待機中にアンプ経路から電源由来の雑音が出続けることを避けます。連続したBELは画面・音声ともにまとめて扱い、音声は最短250 ms間隔に制限するため、受信処理や画面操作を停止させません。オーディオ初期化に失敗した場合も、端末およびVisual通知は継続して利用できます。

### SDファイル転送

**Ctrl+Alt+T**で専用画面を開きます。SDカードの **/TAB5-XFR** に送信ファイルを置いてください。Tab5のVFSパスは /sd/TAB5-XFR です。SendはPlain・XMODEM・YMODEM・ZMODEM、ReceiveはXMODEM・YMODEM・ZMODEMから選びます。送信ファイルは5件ずつの固定ページで選択し、Startで開始します。上下キー・Enterとタッチに対応し、Fキーは不要です。相手側の送受信プログラムは利用者が準備します。Tab5はsttyやrzというシェルコマンドを自動送信しません。

転送中は選択中のUSB・Port A・MBUS接続を専有します。通常キー、IME確定、VT100応答、端末サイズ通知を混入させません。端末画面・履歴・Sixelを保持し、未確定IMEだけを送信せず取り消します。設定や辞書画面への切替はできません。SDログの投入を止め、受理済みログを全排出・同期・closeしてから転送し、通常ONなら **Log:XFR** と表示します。ログのNVS設定は変えず、転送データやACKはログへ書きません。ログに既存エラーや+DROPがあれば保持します。転送がSDを使っている間は辞書SD操作をBusyにし、Deferred学習保存も延期します。

Plainは**送信専用**です。改行変換や末尾Ctrl+D/Ctrl+Zは付けません。速度制限の0は無制限で、必要ならB/sを指定できます。「送信完了」は相手側保存の保証ではありません。TXエラー時の無条件再送もしません。XMODEMは128/1K、CRC16とchecksum互換に対応します。元長が指定されていない受信にはパディングが残り得ます。末尾0x00/0x1Aを推測で除去せず、正確なサイズを指定した場合だけ最終ブロックの超過分を除きます。YMODEMはファイル長を必須とする単一ファイル方式で、YMODEM-gは対応しません。

ZMODEMはCRC16/32、1024byte以下のサブパケットと区切りごとのACK待ちを使います。同じセッション内のZRPOS再送に対応しますが、切断・再起動後の途中ファイルresumeは行いません。追加ファイルは受け取らず、遠隔コマンド、append、overwrite、TCP/8K拡張も許可しません。転送画面の **Auto Receive (ZMODEM)** をONにした場合だけ、通常端末上でCRCの正しいHEX ZRQINITを検出して受信を開始します。初期値はOFFです。設定・辞書等のローカル画面やDCS/Sixel処理中は自動起動しません。CRCは相手の認証ではないため、信頼しない接続先ではOFFを使ってください。

ZMODEM受信名は、名前の**先頭8文字**・拡張子の**先頭3文字**を残して8.3形式へ短縮します。大文字へ統一し、日本語・空白等は文字ごとにアンダースコアへ置換します。パス、制御文字、不正UTF-8は拒否します。ABCDEFGHIJK.JPEGならABCDEFGH.JPE、重複すればABCDEF01.JPE、ABCDEF02.JPEです。大文字・小文字だけの違いも重複とし、先頭最大6文字+01～99で空きを探します。すべて使用中なら中止し、既存ファイルを上書きしません。XMODEM/YMODEM受信はDOWN0001.BIN～DOWN9999.BINの空き番号です。

受信途中は **/TAB5-XFR/RX-TEMP/RX000001.TMP** 等に保存し、成功して同期・closeできた場合だけ正式フォルダへ改名します。失敗した一時ファイルは回収用に残し、画面に予定正式名と一時パスを表示します。正当なPRT/TMP拡張子の完成ファイルも送信一覧に出ます。受信上限は2GiB−1byte、空き容量は2MiBの安全余裕を残します。満杯・書込み禁止・抜去・短write・sync/close/rename失敗は成功として扱いません。電源断時のFAT原子性までは保証しません。

Esc/Cancelは中止要求です。ワーカの後処理が完了するまで画面を破棄しません。相手の終了が確認できない失敗・中止後は残流を端末へ流さず隔離します。**相手の送信を停止したことを確認してから**「Peer stopped: return」を操作してください。単に無通信になっただけでは自動復帰しません。

Linux側の操作例は[`docs/sd_file_transfer_usage.md`](docs/sd_file_transfer_usage.md)、承認した詳細設計は[`docs/sd_file_transfer_design.md`](docs/sd_file_transfer_design.md)を参照してください。ファイル名のコマンド引数には絶対パスを使い、rb/rzは受信先へ絶対パスでcdしてから起動します。ホスト試験・ビルド結果と実機での確認範囲は[`docs/sd_file_transfer_validation.md`](docs/sd_file_transfer_validation.md)に記録します。

### ローカルかな漢字変換（Japanese / SKK）

設定画面の **Input Mode** で起動時の入力モードを選べます。既定値は **Direct** で、従来のシリアル端末入力を変更しません。`Ctrl+Alt+J` は実行中だけの Direct / Japanese (SKK) 切替であり、接続先へは送信されません。Japaneseモードでは小文字ローマ字で入力したかなをTAB5のオーバーレイで保持し、**Spaceで読み全体の候補検索**を行います。大文字はローカルのSKK変換状態へ遷移するだけで、先行する未確定かなを送信しません。

| 操作 | TAB5上の動作 | 接続先への送信 |
|:---|:---|:---|
| 小文字ローマ字 | ひらがなまたはカタカナへ変換して未確定表示 | 送信しない |
| `/`（未確定入力なし） | ASCII略語入力（SKK Abbrev）を開始 | 送信しない |
| `q`（未入力） | ひらがな／カタカナ入力モードを切替。ステータスバーに`JP-HIRA`／`JP-KATA`を表示 | 送信しない |
| `q`（未確定かな入力中） | 現在の文字列を反対のかな種別へ変換して確定 | 変換したUTF-8だけを送信 |
| 先頭の大文字 | SKK見出し語（▽）を開始 | 送信しない |
| 変換中の次の大文字 | 送り仮名を開始 | 送信しない |
| Space（未確定かな／▽） | 読み全体をユーザー・補助・システムSKK辞書の順に検索し候補を表示 | 送信しない |
| Space / Right / Left（▼） | 次候補 / 次候補 / 前候補を選択 | 送信しない |
| Enter（▽／▼） | 読みまたは候補を確定 | 確定したUTF-8だけを送信 |
| Ctrl+J（未確定かな／▽／▼） | SKK確定（CRなし） | 確定したUTF-8だけを送信 |
| Esc（▽／▼） | 変換または候補を取り消す | 送信しない |
| Enter（未確定かな状態） | 未確定かなを確定し、CRを付与 | UTF-8とCRを送信 |
| Tab、Delete、Up/Down、Home/End、Page、Insert、Fキー（未確定時） | 未確定入力・候補を取り消す | 対応するVT100シーケンスを送信 |
| Alt修飾またはCtrl+J以外のCtrl制御キー（未確定時） | 未確定入力・候補を取り消す | 従来どおりESCプレフィックスまたは制御文字を送信 |
| Esc（確定かな状態） | 従来の端末動作 | 従来どおり送信 |

無入力時の`q`は、入力モードを切り替えます。さらに未確定かながあるときの`q`は、SKKの相互かな変換・確定です。たとえば **`JP-HIRA`で`suittiq`** と入力すると「スイッチ」を確定し、**`JP-KATA`で`suittiq`** と入力すると「すいっち」を確定します。どちらもCRは付加せず、入力モード自体は変わりません。

### 記号・句読点・ASCII入力

設定画面の**Punctuation**で、Japanese（`.`→`。`、`,`→`、`、`-`→`ー`）、ASCII（そのまま）、Fullwidth（`．`、`，`、`－`）を選べます。この設定はJapanese (SKK)モードだけに適用され、Directモードの記号送信は変更しません。

| 入力 | 出力 | 備考 |
|:---|:---|:---|
| `z/` | `・` | 中黒 |
| `z-` | `〜` | 波ダッシュ |
| `z.` / `z,` | `…` / `‥` | 三点・二点リーダ |
| `z[` / `z]` | `『` / `』` | 和文引用符 |
| `z{` / `z}` | `【` / `】` | 角括弧 |
| `z!` / `z?` | `！` / `？` | 全角感嘆符・疑問符 |
| 未確定文字列がない状態の`l` | temporary ASCII入力へ入る | ASCII文字を直接送信。EscでJapaneseかな入力へ戻る。`ll`で文字`l`を送信可能。 |

`z`の後に対応する記号が来ない場合は、通常のローマ字入力として扱います。たとえば`za`は従来どおり「ざ」になります。

小書きかなは、temporary ASCII開始キーの`l`と競合しない**`x`系だけ**を使います。`xa`／`xi`／`xu`／`xe`／`xo`は「ぁぃぅぇぉ」、`xya`／`xyu`／`xyo`は「ゃゅょ」、`xtu`または`xtsu`は「っ」、`xwa`は「ゎ」です。`la`、`li`、`ltu`、`lya`などの`l`系別名はサポートしません。`l`を押した後はtemporary ASCII入力として接続先に直接送るためです。

### 略語入力（`/`）

Japanese (SKK)モードで未確定入力がないときに`/`を押すと、**ASCII略語入力**へ入ります。この状態では英字、数字、記号をTAB5内で未確定のASCII見出し語として保持するため、接続先へは送信されません。Spaceで、通常の変換と同じ順序（ユーザー辞書 → TAB5補助辞書 → システム辞書）でASCII見出し語を検索します。

たとえば **`/github` → Space → Enter** は補助辞書の候補「GitHub」を確定します。候補が複数ある場合はSpaceまたはRight／Leftで選びます。候補がない場合も、入力したASCII文字列そのものを候補として表示するため、**`/curl` → Space → Enter** は`curl`を確定します。Enterと`Ctrl+J`はどちらもCRを付加しません。候補表示中のEscは候補を閉じ、もう一度Escを押すと略語入力を破棄します。Backspaceは未確定ASCIIを1文字削除します。

補助辞書には`git`→`Git`、`github`→`GitHub`、`ssh`→`SSH`、`url`→`URL`、`wifi`→`Wi-Fi`を収録しています。独自の略語は、SDカードの`/TAB5-SKK/SKKUSER.TXT`へ、たとえば`myhost /MyHost/`や`usr/bin /USR-BIN/`のような通常のSKK行を追加してImport Mergeできます。Dictionary EditorのReading欄はかな入力を前提としているため、**ASCII見出し語の直接登録は今回の実装範囲に含めません**。略語候補の確定は日本語候補の学習対象にもなりません。

### 数値変換

Japanese (SKK)モードでは、読みや略語見出し語に含まれるASCII数字列を、Space時に`#`を使うSKK数値テンプレートへ照合できます。たとえば **`1234` → Space** では、補助辞書の基本テンプレートから`1234`、`１２３４`、`一二三四`、`千二百三十四`、`1,234`を候補として表示します。**`dai12kai` → Space** では「第１２回」など、**`2gatu25niti` → Space** では「２月２５日」などを選べます。`/2m25d` → Spaceのように、略語入力からも同じテンプレート検索を使えます。

| 候補記法 | `1234`の展開 | 用途 |
|:---:|:---:|---|
| `#0` | `1234` | 半角数字をそのまま出力 |
| `#1` | `１２３４` | 全角数字 |
| `#2` | `一二三四` | 桁ごとの漢数字。`0`は`〇` |
| `#3` | `千二百三十四` | 位取り付き漢数字。`0`だけなら`零` |
| `#8` | `1,234` | 3桁ごとのカンマ区切り |

数値列が複数ある見出し語では、候補内の`#0`〜`#8`を左から順に対応させます。たとえば`#がつ#にち /#1月#1日/`は、`2がつ25にち`に対して`２月２５日`を作ります。数値を含む**完全一致**のユーザー辞書・補助辞書・システム辞書エントリがある場合は、`#`テンプレートより先に優先します。

独自テンプレートはSDカードの`/TAB5-SKK/SKKUSER.TXT`へ通常のSKK形式で追加し、Import Mergeできます。例として`ver# /v#0/v#1/`は`/ver12` → Spaceで`v12`と`v１２`を候補にします。`#3`の位取り付き漢数字は最大20桁（京）までで、より長い数字では`#0`、`#1`、`#2`、`#8`だけを表示します。`#4`（数値再検索）、`#5`（大字）、`#9`（将棋表記）、小数・負数は未実装です。

> **Flash寿命:** `#`テンプレートから展開された候補は、入力する数値ごとにユーザー辞書を増やさないよう**候補学習の対象外**です。Deferred／Manual設定でもFlash保存やSDバックアップを発生させません。候補の選択、確定、Esc、Backspaceの操作は通常のSKK変換と同じです。

送り仮名付きの語では、語頭と送り仮名の先頭を大文字にします。送り仮名なしの語は、たとえば **`atama` → Space → Enter** のように入力すると、候補「頭」を選択できます。促音「っ」で始まる送り仮名は、重子音を使います。たとえば **`HashiTta` → Space → Enter** は「走った」、**`ITta` → Space → Enter** は「言った」を確定します。たとえば **`MiRu` → Space → Enter** は辞書キー`みr`を検索して「見る」を確定し、**`KaKu` → Space → Enter** は「書く」を確定します。先行する未確定かながある場合は、最初の大文字も送り仮名開始として扱います。したがって **`miRu` → Space → Enter** も「見る」へ変換できます。**`atamaKara` → Space → Enter** はまず`あたまk`を検索し、候補がない場合は読み`あたま`へフォールバックして「頭」に送り仮名「から」を連結し、「頭から」を確定します。いずれも候補の確定またはEnterまで接続先へ送信されません。

> **注意:** ▽／▼状態でのEnter、または未確定状態での`Ctrl+J`は、日本語文字列を確定するだけでCRは送信しません。リモートシェルでコマンドを実行するには、確定後にもう一度Enterを押してください。`Ctrl+J`は標準的なSKKの確定操作です。未確定入力を残したままTab・ナビゲーション・Delete・ファンクションキー・Alt修飾・通常のCtrl制御キーを使う場合は、リモート端末との編集状態の乖離を防ぐため、TAB5側の未確定入力を取消してから該当キーを送信します。接続先側もUTF-8を解釈できる必要があります。Local Echo BackをONにした場合は、確定後のUTF-8文字列だけがローカル表示されます。

辞書は、ユーザー辞書、TAB5補助辞書、システム辞書の順に検索します。システム辞書`assets/SKK-JISYO.S.txt`と補助辞書`assets/SKK-JISYO.TAB5.txt`はビルド時にSPIFFSの`skk`パーティションへ組み込まれ、実行時にはそれぞれ`/skk/SKK-JISYO.S.txt`、`/skk/SKK-JISYO.TAB5.txt`として利用されます。学習済み候補はSPIFFSの別パーティション`userdict`にあるユーザー辞書`/skk-user/SKK-JISYO.user.txt`へ保存できます。ユーザー辞書はシステム辞書の再フラッシュでは保持されますが、`idf.py erase-flash`または`userdict`パーティションの消去では初期化されます。辞書が読み込めない場合でもひらがな入力・確定は利用できますが、漢字候補は表示されません。変換方式の詳細は [`docs/japanese_ime_design.md`](docs/japanese_ime_design.md) を参照してください。

### 学習保存モード

設定画面の**Learning**で、候補確定時の優先学習とFlash保存方式を選択します。値をタッチすると固定候補パネルが開くため、`Off (no learning)`、`Deferred (batch)`、`Manual save`から直接選べます。初期値は**Deferred (batch)**です。

| 設定画面の選択肢 | 日本語での意味 | 候補確定後 | Flash保存 |
|:---|:---|:---|:---|
| `Off (no learning)` | 学習しない | 候補順を変更しない | 行わない |
| `Deferred (batch)` | 保留保存 | RAM上で直ちに候補順へ反映 | 60秒間の無操作時、または16件の保留時にまとめて保存 |
| `Manual save` | 手動保存 | RAM上で直ちに候補順へ反映 | Dictionary Editorの**Save Learning**または`Ctrl+W`だけで保存 |

保留中の候補順は、再変換時に再起動前から反映されます。手動保存を行わずに電源断・リセットした場合、最後の保存以降の候補順位だけが失われる可能性があります。補助辞書・システム辞書と、すでに保存済みのユーザー辞書は失われません。

### ユーザー辞書の手動登録・削除

**Ctrl+Alt+D**でTAB5ローカルのDictionary Editorを開きます。編集画面を開いている間、キー入力は接続先へ送信されません。Reading、Okuri、Candidateの3フィールドをTabまたはタッチで選び、Japanese (SKK)の未確定文字列・候補は`Ctrl+J`で選択中フィールドへ格納します。Candidate候補を`Ctrl+J`で格納する場合は、送り仮名を含めず候補語幹だけを保存します。Editor下部の**IME -> フィールド名**表示には、入力中の未確定かなと候補を常時表示します。したがって、`Ctrl+J`を押す前にも現在の入力内容と確定先を確認できます。Tab5 Keyboardには独立したF5／F8キーがないため、登録・削除には物理キーボード上のCtrlと英字キーの組合せを使用します。

| 操作 | 動作 |
|:---|:---|
| Tab | Reading → Okuri → Candidateの順にフィールドを移動 |
| `Ctrl+J` | 未確定かなまたは選択候補を選択中フィールドへ確定。接続先へは送信しない |
| Okuriフィールドで`a`〜`z` | 送り仮名の先頭英字を設定。不要なら空欄 |
| Ctrl+S | Reading + Okuri + Candidateをユーザー辞書へ登録し、同じキーの先頭候補へ昇格 |
| Ctrl+X | 完全一致するCandidateをユーザー辞書から削除。最後の候補ならキー行も削除 |
| Ctrl+W | 保留中の学習候補をFlashへ保存し、保存後の完全なユーザー辞書をSDカードへバックアップ |
| Backspace | IME未確定文字列があればIME編集、なければ選択フィールド末尾を削除 |
| Esc | IME未確定文字列を取消。未確定文字列がなければEditorを閉じる |
| `Ctrl+Alt+D` | Editorを閉じ、未保存のフィールド内容を破棄 |

たとえば小辞書にない語を登録する場合、Readingに`ki`→`Ctrl+J`で「き」、Okuriに`t`、Candidateに既存の`KuRu`→Spaceで得た「来」を`Ctrl+J`で入れ、**Ctrlを押したままS**を押します。以後は通常の`KiTa`→Space→Enterで「来た」を変換できます。TAB5補助辞書にはこの`きt /来/`を初期収録しているため、追加登録なしでも「来た」を変換できます。

`User dictionary storage unavailable: reflash updated partition table`と表示された場合は、書換え用`userdict`パーティションを含むファームウェアがまだフラッシュされていません。`idf.py fullclean`、`idf.py build`、`idf.py flash`を順に実行してください。`Cannot add: Reading/Candidate required; Okuri must be a-z`は、ReadingまたはCandidateが空、あるいはOkuriがASCII英字1文字ではない場合に表示されます。

### microSDによるユーザー辞書のバックアップ・移行

microSDカードを**FAT32**でフォーマットしてTab5へ挿入します。Dictionary Editor内では、**Ctrl+E**または`Export SD`でFlashに保存済みのユーザー辞書を`/TAB5-SKK/SKKUSER.TXT`として書き出します。Export SDはFlashを更新しません。この名前は、long file name機能を有効にしていないFATFSでも動作する8.3形式です。書込み時は既存ファイルを8.3形式のバックアップ名へ退避してから新しいファイルを公開するため、FATFSの既存ファイル上書き制約を回避します。

PCで同ファイルをUTF-8／LFのSKK形式のまま編集した後、microSDへ戻してください。**Ctrl+I**または`Import Merge`は既存の候補順を保ったまま、ファイル側にのみある候補を追加します。**Ctrl+R**または`Import Replace`は、1回目に確認を表示し、2回目でSPIFFS上のユーザー辞書をSDカード側の有効な内容へ置き換えます。置換は既存の学習内容を失うため、通常はマージを利用してください。

Dictionary Editorの**Add / Promote**、**Delete Exact**、**Save Learning**、および有効なインポートは、Flash保存後に同じ完全な辞書をSDカードへ自動バックアップします。SD未挿入・書込み失敗時もFlashの保存済み内容は取り消さず、黄色い状態欄にSDバックアップ失敗を表示します。次回の手動保存またはExport SDでバックアップを再試行できます。


### リモートへの送信（選択中の接続方式へそのまま転送）

| キー | 送信シーケンス |
|:---|:---|
| Enter | `\r` (CR) |
| Backspace | `0x7F` (DEL) |
| Tab | `\t` |
| 矢印キー（上/下/左/右） | `ESC[A` / `ESC[B` / `ESC[C` / `ESC[D` |
| Home / End | `ESC[H` / `ESC[F` |
| Page Up / Page Down | `ESC[5~` / `ESC[6~` |
| Insert | `ESC[2~` |
| Delete / Del | `ESC[3~` |
| F1〜F4 | `ESC O P` 〜 `ESC O S`。送信テーブルは実装済みだが、Tab5 Keyboardには独立したFキーがないため現行キーボードからは生成されない。 |
| F5〜F12 | `ESC[15~` 〜 `ESC[24~`。送信テーブルは実装済みだが、Tab5 Keyboardには独立したFキーがないため現行キーボードからは生成されない。 |
| Escape / Esc | `ESC` (0x1B) |
| Ctrl+[A-Z] | 対応する制御文字 (0x01〜0x1A) |

## 対応 VT100 / ANSI シーケンス

### CSI シーケンス（ESC [ ... ）

| シーケンス | 機能 |
|:---|:---|
| `CUU / CUD / CUF / CUB` (A/B/C/D) | カーソル上下左右移動 |
| `CNL / CPL` (E/F) | カーソル次行/前行 |
| `CHA` (G) | カーソル水平絶対位置 |
| `CUP / HVP` (H/f) | カーソル位置指定 |
| `VPA` (d) | カーソル垂直絶対位置 |
| `ED` (J) | 画面消去（0=カーソル以降、1=カーソル以前、2=全画面、3=バックスクロールのみ消去） |
| `EL` (K) | 行消去（0=カーソル以降、1=カーソル以前、2=全行） |
| `IL / DL` (L/M) | 行挿入 / 行削除 |
| `DCH` (P) | 文字削除 |
| `ECH` (X) | 文字消去 |
| `SU / SD` (S/T) | スクロールアップ / スクロールダウン |
| `DECSTBM` (r) | スクロール領域設定 |
| `SGR` (m) | 文字属性（色・輝度） |
| `DSR` (n) | デバイス状態報告（param=5: 状態、param=6: カーソル位置） |
| `DA` (c) | デバイス属性（VT100 として応答） |
| `SCP / RCP` (s/u) | カーソル位置保存 / 復元 |
| `DECTCEM` (?25h/l) | カーソル表示 / 非表示 |

### ESC 単独シーケンス

| シーケンス | 機能 |
|:---|:---|
| `ESC 7 / ESC 8` | カーソル位置保存 / 復元 |
| `ESC D` | Index（カーソル下移動、必要に応じてスクロール） |
| `ESC M` | Reverse Index（カーソル上移動、必要に応じてスクロール） |
| `ESC E` | Next Line |
| `ESC c` | Full Reset (RIS) |
| `ESC # 8` | DECALN（画面テスト用 E 文字フィル） |
| `ESC ( ) * +` | 文字セット指定（無視） |

## 起動停止・LCD異常の診断

起動時はUSB-Cのデバッグログへ、`boot_diag: START`、段階ごとの`ENTER`／`LEAVE`、正常なメインループ到達時の`COMPLETE`を出力します。リセット理由、各処理の経過時間、内部RAM・PSRAMの空き、mainタスクの最小残スタックも記録します。段階の処理が5秒以上続く間は、画面更新を使わず`WAIT stage=...`を5秒ごとに出します。起動完了・明示的エラー時には監視タイマーを停止します。

LCD識別はFW読取りの試行とフォールバック理由を記録します。DSIは初回リフレッシュの受信と描画要求エラーを記録し、リフレッシュ待ちが続く場合は`DSI refresh WAIT`を低頻度で出します。タイムアウトを描画完了として扱わず、使用中の表示バッファは保持します。

ステータスの`Initializing`はアプリが設定する起動時の仮表示です。残っている場合は、USB-Cで**起動冒頭から**ログを採取してください。設定のLog LevelはINFO以上にし、`boot_diag`、`m5tab5`、`lvgl_disp`周辺を含む全体を保存します。**RX Log (SD)**は接続先の受信データを保存する別機能で、この診断ログは入りません。採取例と読み方は[`docs/lcd_startup_fix.md`](docs/lcd_startup_fix.md)にあります。

## ビルド方法

### 前提条件

- **ESP-IDF v5.5.4**。今回のLCDリセット・起動診断の改修後もフルビルドとホスト回帰試験が成功しました。既存端末機能はこの版で実機確認済みですが、SDファイル転送と今回のLCD修正は実機未確認です。今回の検証は[`docs/lcd_startup_fix.md`](docs/lcd_startup_fix.md)、前回の転送検証は[`docs/sd_file_transfer_validation.md`](docs/sd_file_transfer_validation.md)を参照してください。本プロジェクトは`driver/sdmmc_host.h`と`esp_driver_sdmmc`を使用するため、v5.5.4未満はサポート対象外です。v5.5.6では後述のUSB構成選択パッチの適用・逆適用は確認済みですが、アプリケーション全体のビルド・実機動作は未検証です。
- ESP32-P4 ターゲットのサポート

### ビルド手順

```bash
# ESP-IDF 環境のセットアップ
. $HOME/esp/esp-idf/export.sh

# ターゲット設定
idf.py set-target esp32p4

# ビルド
idf.py build

# フラッシュ＆モニタ
idf.py -p /dev/ttyACM0 flash monitor
```

**注意:** CJKフォントデータを格納するため、カスタムパーティションテーブル（factory 3MB）を使用しています。`assets/`のUTF-8 SKKシステム辞書はビルド時にSPIFFS `skk` パーティションへ自動的に組み込まれます。学習済み候補は別の`userdict`パーティションへ保存され、通常のシステム辞書更新では保持されます。初回フラッシュ、パーティション構成の更新、または`main/CMakeLists.txt`の依存関係更新後は、`idf.py fullclean`後にビルド・フラッシュしてください。`idf.py erase-flash`は学習済みユーザー辞書も消去します。

既存の`sdkconfig`を引き継ぐ場合、`sdkconfig.defaults`の新しい既定値は自動反映されません。`idf.py menuconfig`のComponent config → ESP System Settings → Main task stack sizeを**8192 bytes以上**にしてください。転送ワーカは別途12288 bytesを確保します。実機でのstack high-waterは未確認です。

### 依存コンポーネント

| コンポーネント | バージョン |
|:---|:---|
| `espressif/esp_lvgl_port` | 2.7.2（固定） |
| `lvgl/lvgl` | 9.3.0（固定） |
| `espressif/usb_host_cdc_acm` | ^2.3 |
| `espressif/usb_host_vcp` | * |
| `espressif/usb_host_ch34x_vcp` | ^2.2 |
| `espressif/usb_host_cp210x_vcp` | ^2.2 |
| `espressif/usb_host_ftdi_vcp` | ^2.1 |

以前の`^2.7.0`指定ではesp_lvgl_port 2.9.0が選ばれ、ESP-IDF v5.5.4に存在しないDPI callback APIを参照してビルドが失敗しました。このブランチではesp_lvgl_portとLVGLを上記の版に固定し、取得した他の依存も`dependencies.lock`へ記録しています。ロックファイルは削除せず、ビルド生成物の`managed_components/`はGitへ含めません。

LVGL 9.6で生成した`sdkconfig`を9.3へそのまま引き継ぐと、古い`LV_MEM_SIZE_KILOBYTES=0`や空のassertヘッダ設定が残り、ビルドできない場合があります。その場合は独自のビルド設定を控え、`sdkconfig`を別の場所へバックアップしてから作業ツリーの同ファイルを取り除き、`idf.py fullclean`→`idf.py reconfigure`→`idf.py build`で本リポジトリの既定値から生成し直してください。この操作はビルド設定だけの変更で、実機のNVS設定や学習辞書は消去しません。

## USB構成 #2 選択のためのESP-IDFパッチ

Raspberry Piの`g_serial`ガジェットは、構成記述子が1個でも`bConfigurationValue=2`を使用します。USB仕様上、構成値は記述子の添字とは別の値です。しかしESP-IDF v5.5.4およびv5.5.6のUSB列挙コードは、構成値を記述子添字へ単純に変換し、構成数を超える値を不正として扱います。そのため、アプリケーション側の列挙フィルタで構成値2を選択しても、そのままでは`g_serial`を列挙できません。

リポジトリの`enum.c.diff`は、構成数を保持して要求する記述子添字を範囲内へ収めた上で、`SET_CONFIGURATION(2)`を送れるようにする回避策です。一般的なUSBシリアルデバイス（CH34x、CP210x、FTDI等）は構成値1を使用するため、影響を受けません。

### パッチ対象ファイル

```
{ESP-IDF インストールディレクトリ}/components/usb/enum.c
```

Windows（ESP-IDF Tools Installer）の場合の典型的なパス：
```
C:\Espressif\frameworks\esp-idf-v5.x.x\components\usb\enum.c
```

### 適用方法

```bash
# GNU patchを利用できるシェル（例: Git Bash）で、ESP-IDFのルートへ移動する
cd /c/Espressif/frameworks/esp-idf-v5.x.x

# まず適用可能であることを確認する。失敗した場合は強制適用しない
patch --dry-run -p1 < /path/to/tab5-serial-terminal/enum.c.diff

# ドライランが成功した場合だけ適用する
patch -p1 < /path/to/tab5-serial-terminal/enum.c.diff

# 変更対象がこの1ファイルであることを確認する
git diff -- components/usb/enum.c
```

**確認済みの適用対象:** 上記の`enum.c.diff`は、公式ESP-IDF **v5.5.4**および**v5.5.6**のクリーンな`components/usb/enum.c`に対して、ESP-IDFルートから`patch --dry-run -p1`、実適用、`patch --dry-run -R -p1`の順に成功することを確認しています。これはパッチの文脈と適用手順の確認であり、v5.5.6での本アプリケーション全体のビルド・実機検証を意味しません。

**注意:** このパッチはESP-IDFのシステムファイルを変更します。将来のESP-IDFへ更新した場合は、必ず上記のドライランを先に実行してください。ドライランが失敗した版には、強制適用せず、対象版の`components/usb/enum.c`との差分を確認してから対応します。

## Port A UART 接続

Port A（HY2.0-4P）をTTL UARTとして使用できます。配線は次のとおりです。

| Port A線 | Tab5側 | UART信号 |
|:---|:---|:---|
| 黄 | GPIO53 | TX |
| 白 | GPIO54 | RX |
| 黒 | GND | GND |
| 赤 | 5V | 必要な場合のみ電源供給 |

接続時は **Tab5 TX → 接続先 RX、Tab5 RX ← 接続先 TX、GND 共通** としてください。Port Aは通常I2C用途でも使えるため、UART使用中は同じPort AのI2C機器を同時に使わないでください。[1]

> **注意:** Port Aは**3.3V TTL UART**として扱ってください。PCのRS-232電圧を直接接続してはいけません。接続先が5Vロジックの場合は、双方向レベル変換器を介してください。

設定画面を `Ctrl+Alt+S` で開き、**Interface**の値をタッチして開く候補パネルから **PortA UART (GPIO53/54)** を選び、Save & Close を押すと切り替わります。UARTは物理的なケーブル接続を検出できないため、ステータスバーでは `PortA:Ready` と表示されます。これはドライバが送受信可能な状態を示し、接続先機器の存在を保証するものではありません。

## MBUS UART2 接続

背面の30ピンMBUSでは、UART2をGPIO6/GPIO7へ割り当ててTTL UARTとして使用できます。Port A（UART1）とは異なるUARTコントローラを使用するため、ピン・ドライバ上の競合を避けています。[1] [2]

| MBUSピン | Tab5側 | UART信号 | 接続先 |
|:---:|:---|:---|:---|
| 16 | GPIO6 (`PC_TX`) | TX | 接続先RX |
| 15 | GPIO7 (`PC_RX`) | RX | 接続先TX |
| GND | GND | GND | 接続先GND |

> **注意:** MBUS UART2も**3.3V TTL UART**です。RS-232を直接接続してはいけません。また、MBUS対応モジュールを装着する場合は、ピン15/16を別用途で使用していないことを確認してください。

設定画面を `Ctrl+Alt+S` で開き、**Interface**の値をタッチして開く候補パネルから **MBUS UART2 (GPIO6/7)** を選び、Save & Close を押します。ドライバが初期化されるとステータスバーに `MBUS:Ready` と表示されます。TTL UARTでは物理的なケーブル接続を検出できません。

## Raspberry Pi との接続

Raspberry Pi を USB シリアルガジェット（`g_serial`）として使用する場合、以下の設定が必要です。

### ラズパイ側の設定

```bash
# /boot/firmware/config.txt に追記
dtoverlay=dwc2

# /etc/modules に追記
dwc2
g_serial use_acm=1
```

### 接続時の環境変数設定

```bash
# .bashrc 等に追記
export TERM=xterm-color
```

> **注意:** `TERM=vt220` では色が表示されません。`TERM=xterm-color` を推奨します。

### ウィンドウサイズについて

Tab5はUSB接続時、および設定の適用時（フォントサイズ・接続方式を含む）に、現在の文字数を `ESC[8;<rows>;<cols>t` として接続先へ通知します。ただしTTLシリアルや`g_serial`を含む接続先がこの通知をカーネル端末サイズへ反映するかは、接続先側の実装に依存します。`stty size`が期待した値を示さない場合は、接続先で明示的に設定してください。

```bash
# Large フォント (28px) の場合
stty rows 25 cols 91

# Large (80x25) の場合
stty rows 25 cols 80

# Small フォント (16px) の場合
stty rows 43 cols 160
```

## アーキテクチャ

```
main_task (メインループ)
  ├── screen_log_queue  ← 内部メッセージ表示
  ├── shared_rx_ringbuf ← USB / Port A / MBUS RXデータ（256 KB PSRAMリング、16 KBフォールバック）
  │     ├── 転送所有中 → file_transfer_feed_rx() → 64KiB転送キュー（VT100/ログから隔離）
  │     └── 通常時 → 任意のHEX ZRQINIT検出 → terminal_rx_emit()
  │          ├── sd_serial_log_enqueue_rx() → SDログ用PSRAMキュー（RX Log (SD)=ON時）
  │          └── vt100_process_byte() → term_buffer → term_refresh_display()
  │               └── BEL（0x07）保留イベント → Visual Bell / bell_audio_task
  └── key_queue         ← キーボード入力
        ├── Directモード → 選択中のUSB / Port A / MBUS UARTへTX
        └── Japanese (SKK)モード → ime_skk（未確定表示・候補選択）
              └── 確定UTF-8のみ → 選択中のUSB / Port A / MBUS UARTへTX
                    └── Echo Back=ONかつTX成功時のみ → ローカル端末バッファへ描画

vcp_task
  ├── usb_lib_task      ← USB ホストライブラリ常駐タスク
  └── cdc_acm_host      ← CDC-ACM ドライバ
        └── usb_rx_cb() → shared_rx_ringbufへの書き込み

porta_uart_rx_task / mbus_uart_rx_task
  └── uart_read_bytes() → shared_rx_ringbufへの書き込み

keyboard_event_cb() → key_queueへの書き込み

file_xfr_task（転送中のみ通信所有権を保持）
  └── mainの単一RX振分け → 64KiB転送キュー → プロトコル → 短いSD I/Oロック
  └── 通常UI中はワーカが5件の送信ファイル一覧を読み、DIRを閉じてから返す

sd_serial_log_task（RX Log (SD)=ON時）
  └── SDログ用PSRAMキュー → sd_dictionary共有SDセッション → /TAB5-LOG/TERMLOG.TXTへ追記

bell_audio_task（Sound時のみ初回にES8388/I2S初期化）
  └── 1件キューで短いBell音を再生。BellごとにSPK_ENをONにし、DACミュート後はOFFへ戻す
```

## 既知の制限・今後の予定

- **スクロールバック容量** — PSRAM上の最大512物理行のみで、電源断・RIS・Ctrl+Alt+C画面クリア・フォントサイズ切替では消去される。SD保存・検索・コピー・慣性スクロールは未実装
- **alternate screen buffer** — `CSI ? 1049 h/l`は未実装のため、`vim`、`less`、`top`、`tmux`など全画面アプリケーションの画面復元・履歴分離は一般的なxtermほど正確ではない
- **MBUS共有制約** — MBUS UART2を使う間は、MBUSピン15/16（GPIO7/GPIO6）を使用する拡張モジュールを併用不可
- **SDファイル転送** — 単一ファイル、2GiB−1byteまで。Plain受信、YMODEM-g、切断後resume、複数ファイルの全バッチ受信は未対応。ホスト試験とは別にTab5でのUSB/UART/SD/タッチ確認が必要
- **起動時のまれな停止・ST7121版の表示異常** — 公式要件に未対応だったTDDIのLCD_RST制御を修正し、起動段階・LCD識別・DSI待ちの診断ログを追加。水色点滅とInitializing残存の実機での解消確認は未実施。USBホスト初期化前後の停止も、最後の段階ログから切り分ける

## ライセンス

### プログラムコード
本体プログラムコードは[MIT License](LICENSE)です。以下の第三者コードとフォント・辞書データには、それぞれの条件が適用されます。ライセンス全文はリポジトリ直下の[`LICENSE`](LICENSE)に収録しています。

### ファイル転送の第三者コード

XMODEM/YMODEMの状態機械はMenie/Thuffirを参考にcallback・安全保存用へ再構成し、BSD-3-Clauseの著作権と条件を保持しています（`licenses/XYMODEM-BSD-3-Clause.txt`）。ZMODEMのclassic低レベル核にはSynchronet由来のBSD-2-Clauseコードを使用し、独立CRC処理と安全保存ポリシーを組み合わせています。採用範囲・修正内容・著作権とライセンスは`main/vendor_zmodem/`および`licenses/`の同梱文書を参照してください。第三者コードを本体MITへ変更しません。Linuxのlrzszは独立した相互運用試験相手であり、ファームウェアにはリンクしません。

### 組み込みフォント
本ソフトウェアは [IPAフォント](https://moji.or.jp/ipafont/) (IPAゴシック) をビットマップデータとして組み込んで使用しています。`main/fonts/lv_font_cjk_16.c` および `main/fonts/lv_font_cjk_28.c` は、IPA Font License v1.0 における派生プログラムです。ライセンスの全文は `IPA_Font_License_Agreement_v1.0.txt` に収録しています。

#### フォントデータの再生成・置換

IPA Font License v1.0 の条件に従い、受領者が組み込み済みの派生フォントデータをオリジナルのIPAフォントから再生成して置き換える手段を提供します。IPAゴシックのTTFファイルを[公式配布元](https://moji.or.jp/ipafont/)から取得し、`lv_font_conv` をインストールしたうえで、以下を実行してください。

```bash
npm install -g lv_font_conv
./tools/generate_cjk_fonts.sh /path/to/fonts-japanese-gothic.ttf
```

このスクリプトは、16pxおよび28pxのLVGLフォントCソースを `main/fonts/` に再生成します。生成対象の文字範囲および生成オプションは `tools/generate_cjk_fonts.sh` に記載しています。

### かな漢字変換辞書

ユーザー辞書の候補学習は設定画面の**Learning**で制御します。Offは候補順を学習せず、DeferredはRAMへ保留して60秒の無操作または16件でまとめてFlashへ保存し、Manual saveは`Ctrl+W`またはDictionary EditorのSave Learningでのみ保存します。登録・削除・インポートは明示操作としてFlash保存後にmicroSDへバックアップを試みます。詳細は[`docs/user_dictionary_persistence_design.md`](docs/user_dictionary_persistence_design.md)を参照してください。

`assets/SKK-JISYO.S.txt` はSKK Development Teamの `SKK-JISYO.S` をUTF-8/LFへ変換してSPIFFSに組み込む辞書データです。`SKK-JISYO.{SML}` には **GNU General Public License version 2以降**が適用されます。[3] 辞書データのライセンス本文は `assets/GPL-2.0.txt`、出典・変換手順は `assets/README.md` に収録しています。アプリ本体のMITライセンスおよびIPAフォントライセンスとは別に、この辞書データのライセンスを保持してください。

## References

[1]: https://docs.m5stack.com/en/core/Tab5 "M5Stack Tab5 — 公式ハードウェア資料"
[2]: https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32p4/api-reference/peripherals/uart.html "ESP-IDF v5.5.4 ESP32-P4 UART Driver"
[3]: https://github.com/skk-dev/dict/blob/master/committers.md "SKK dictionary licenses and editorial policy"
