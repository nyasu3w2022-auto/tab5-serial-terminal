# ST7121/ST7123のLCDリセット修正と起動診断

2026-12-22（調査開始は12月21日）。`feature/sd-file-transfer`の`f5b39d0`を基に、`fix/tab5-tddi-startup`で改修しました。SDファイル転送・IME・SD受信ログを含む構成を維持し、masterへのマージは行いません。

2026-12-23に、SDファイル転送と本修正を`feature/sd-serial-log`へ順にマージしました。今後はこのブランチを開発基準にします。基本機能の`master`は変更していません。

## 修正する問題

M5Stack公式の[Tab5資料「Tab5 Screen Reset」](https://docs.m5stack.com/en/core/Tab5)では、ST7121/ST7123のLCD_RST（PI4IOE5V6408、0x43のP4）を、LOW時は出力、解除時は入力プルアップにするよう指定しています。HIGHを出力し続けるとI2C通信の安定性に影響するとされています。

従来コードは、LCD/タッチのリセット解除時にP4を出力HIGHのまま維持していました。自動識別前の準備とIOエキスパンダ初期化にも、P4をHIGH出力にする処理がありました。今回、この一連の経路を修正しました。ILI9881C + GT911版の本リセットは従来どおりのLOW/HIGH出力を維持します。

ST7121専用の初期化・タイミングは以前から実装済みです。今回の変更はST7121を新規に追加するものではありません。本プロジェクトは独自のESP-IDFボードコンポーネントを使用するため、Arduino用のM5Unified/M5GFXを更新するだけでは、このコードのリセット制御は変わりません。

報告された水色の点滅と`Initializing`残存は、この改修後に実機で確認する対象です。今回の環境にはTab5実機がありません。水色の点滅まで同じ原因で起きたと断定せず、再発時に処理の停止地点を確認できるログを追加しました。

## 追加する診断ログ

### LCD識別とボード初期化

自動識別時にはTDDIのFW読取りを最大3回試行し、不確定な試行の間は50ms待ちます。読取り経路、結果、採用した機種を記録します。識別に失敗してST7123へフォールバックする場合は、その理由と「未確認の機種」であることをERRORで明示します。ST7121のラベルがある機体でフォールバックした場合は、正常なST7121識別とは扱わず、その前後のログを保存してください。

LCD_RSTの制御方式と、IOエキスパンダ・表示・タッチ初期化の進行も記録します。本初期化のリセット/I2C操作でエラーが返った場合は、そのシーケンスを中断します。自動識別の前処理や一時DSI準備が失敗した場合は、その識別試験を中止し、既存互換のST7123フォールバックをエラーログ付きで残します。

正しく識別できたST7121機では、`Variant resolved: ST7121 LCD + ST7121 Touch`と、`display reset ... mode=output-low/input-pullup rc=0`が目印です。機種の明示指定は既存のボード設定APIにありますが、今回のアプリは従来どおり自動識別を使用します。設定画面にLCD型番の選択項目は追加していません。

### アプリの起動段階

`boot_diag`タグに以下を出力します。段階ログはINFO、待機継続はWARN、明示的な失敗はERRORです。設定のLog LevelをINFO以上にすると、一連の段階が読めます。Log Levelの設定を自動変更することはありません。

| 目印 | 内容 |
|---|---|
| `START` | リセット理由、アプリ名、ビルド版、ESP-IDF版 |
| `ENTER stage=...` | 次に実行する処理、起動からの時間、内部RAMの空きと最大連続空き、PSRAMの空き、mainタスクの最小残スタック（bytes） |
| `LEAVE stage=...` | 前の段階から戻ったことと所要時間。機能の成功・劣化状態は各機能のログで確認 |
| `WAIT stage=...` | その段階が5秒以上続いているときの進捗監視。監視は約5秒周期 |
| `FAILED stage=...` | board/LVGL初期化がエラーを返し、起動を終了した地点 |
| `COMPLETE` | 最後のステータス更新が戻り、メインループへ入る地点 |

例えば、次の順序は`welcome.refresh`から戻らずに待っていることを表します。数値は説明用です。

```text
I (...) boot_diag: ENTER stage=welcome.refresh ...
W (...) boot_diag: WAIT stage=welcome.refresh elapsed=7000ms ...
```

段階には`board.begin`、`lcd.lvgl.init`、`ui.create`、`terminal.clear`、`welcome.refresh`、`serial.shared.init`、`sd.session.init`、`ime.storage.init`、`file_transfer.init`、`settings.apply`、`ime.status.refresh`、`serial.transport.wait_ready`、`keyboard.init`、`status.ready.refresh`等があります。`board.begin`内部の位置はボード側ログで区別します。

監視処理はLCD・I2C・SDにアクセスせず、Flashへも書きません。正常起動または明示的エラー時にタイマーを停止・解放します。これは再起動を行うウォッチドッグではありません。CPU全体やタイマーサービスが停止する種類の障害では、監視ログも止まるため、最後まで届いたログを確認します。

`serial.transport.wait_ready`には既存の10秒の待機上限があります。この段階だけの短い`WAIT`は、直ちにハングを意味しません。タイムアウトした場合に、成功したかのように「initialized」と出していた既存ログも、実際の`ready`値を示すように改めます。

### MIPI-DSIの描画待ち

`lvgl_disp`タグに`First DSI refresh received`を一度だけ出します。これは描画要求後にリフレッシュ通知を受け取ったという目印であり、画面の色や内容を光学的に確認したログではありません。

描画要求の`draw_bitmap`が失敗した場合は、エラーと累積件数を記録します。繰り返し時のログは5秒間隔に抑えます。リフレッシュ通知が来ない場合は、1秒経過時、その後は待機時間の5秒ごとに、`DSI refresh WAIT ... buffer retained`を出します。通知が再開した場合も記録します。

待機時間だけを理由に`flush_ready`を返すことはしません。表示中かもしれないバッファを再利用すると別の画面破損につながるためです。今回、表示方式・回転・ダブルフレームバッファの構成は変更しません。

## ログの採取

Tab5のUSB-CをPCへ接続し、ESP-IDFモニターで起動冒頭から保存してください。以下の絶対パスは例です。プロジェクトの場所とCOM番号を実際の環境に置き換えます。接続先用のUSB-Aシリアルではありません。

WindowsのESP-IDF PowerShellでの例：

```powershell
idf.py -C 'D:\Home\work\github\tab5-serial-terminal' -p COM5 monitor 2>&1 |
  Tee-Object -FilePath 'D:\Home\work\github\tab5-startup.log'
```

Linuxの例：

```bash
idf.py -C /home/user/tab5-serial-terminal -p /dev/ttyACM0 monitor 2>&1 \
  | tee /home/user/tab5-startup.log
```

モニターを開いた状態で再起動し、`START`より前のROM/ブートローダー出力から記録してください。異常時は画面写真も残します。`ENTER`以降だけを切り出すと、それ以前のLCD識別やリセット理由が分からなくなるため、全体を保存してください。

併記すると切り分けに役立つ情報は、本体ラベルのLCD型番、ソフト再起動か電源の入れ直しか、USB/バッテリー給電の状態、SD・USB機器の接続有無、何回中何回発生したかです。旧ILI9881C機でも同じ版を起動し、タッチを含めて確認します。

**RX Log (SD)**は接続先からの生バイトを保存する別機能です。今回の起動診断ログをSDへ自動保存する機能は追加しません。通常の可視ベルは、BEL受信に応じた約85msの白い通知であり、起動時の水色点滅を仕様として扱いません。

## 検証結果

2026-12-22、改修後の全ソースをESP-IDF v5.5.4／ESP32-P4でフルビルドし、成功しました。`sdkconfig.defaults`から設定を生成し、既存の`enum.c.diff`をSDKの`components/usb/enum.c`だけに適用しています。Ninjaの全1866ステップと、最後の`idf.py build`の`Project build complete`・サイズ検査を確認しました。アプリは`0x24ec10` bytes、factoryは`0x300000` bytes、空きは`0xb13f0` bytes（ビルド表示23%）です。bootloader・partition table・アプリ・SKK辞書SPIFFSイメージが生成されました。

esp_lvgl_port 2.7.2、LVGL 9.3.0の固定指定と`dependencies.lock`は維持しました。既存の`LVGL_H`再定義、文字列マクロの空白、USB設定の省略初期値などの警告は残っています。今回変更したLCDリセット・識別・描画ポート・起動診断のソースはコンパイルされ、ビルドエラーはありません。v5.5.6のビルドは今回実施していません。

追加した以下の3試験は、C++20の厳格警告とASan/UBSan付きで通過しました。

| 試験 | 確認内容 |
|---|---|
| `tab5_display_reset_host_test.sh` | 実IOエキスパンダドライバと自動識別ソース、共通リセット関数。TDDIでP4をHIGH出力しないこと、解除順序、ILI9881C方式、P5パルス、無関係なピン保持、各I2C故障時の中断、FW再試行・raw-I2C経路・フォールバック理由、一時DSIの後処理 |
| `boot_diagnostics_host_test.sh` | 実起動診断モジュール。段階・時間・メモリー・リセット理由、5秒境界、段階切替、正常/失敗終了の停止・解放、タイマー作成/開始失敗 |
| `lvgl_flush_diagnostics_host_test.py` | 本番flush/error関数を変更せず取り込んだ最小スタブ試験。描画エラー、低頻度の待機ログ、通知までのバッファ保持、再開、初回ログ、PPA失敗、lastでないflush |

既存の`run_file_transfer_tests.py --storage`もASan/UBSan付きで通過しました。Plain・自動Z検出・X/Y/Zの状態機械、命名、固定転送UI、シリアル排他、SKK・辞書転送、SD保存の故障注入、ログ排出・状態遷移を含みます。Linuxの独立lrzszとの相互運用全ケースは今回は再実行していません。前回の相互運用結果は別文書[`sd_file_transfer_validation.md`](sd_file_transfer_validation.md)に保持します。

再現コマンドは[`tests/README.md`](../tests/README.md)を参照してください。ZIPにはCMake・依存ロック・フォント・辞書・ライセンスを含め、生成された`build/`、`managed_components/`、ローカル`sdkconfig`は含めません。既存環境ではREADMEの手順に従い、`fullclean`後に再構成・ビルドしてください。実機のNVS設定や学習辞書を消去する`erase-flash`は、この修正のために必要ありません。

実機確認では、ST7121の電源投入・ソフト再起動を繰り返し、正しい識別、リセット解除方式、メインループ到達、水色点滅の有無、タッチ・キーボード・USB/UART・設定画面・IME・SD機能を確認してください。ST7123と旧ILI9881C機の表示・タッチも確認対象です。
