# SDファイル転送の実装・検証記録

2026-11-25、Manus AI。基準はfeature/sd-serial-logのe29634bdc4307a9b679f94338087255f876bd1ec、新ブランチはfeature/sd-file-transferです。masterへのマージは行いません。

## 実装範囲

Ctrl+Alt+Tの固定画面と5件ページ、非同期ワーカ、64KiB PSRAM転送キュー、単一main RX消費者、通信所有権、USBオブジェクト寿命保護、共通RX異常通知、ボーレート適応TX期限を追加しました。Plain送信、XMODEM/YMODEM/ZMODEM双方向、ZMODEM HEX ZRQINIT自動受信を組み込みました。

SD論理セッション、辞書Busy、ログproducer barrierと全排出・同期・休止、Log:XFR、終了後再開、Deferred延期、8.3命名、ケース無視の非上書き、独立TMPと最終保存確定を実装しました。キャンセル・不確かな終了後は残流を隔離し、相手停止の確認操作で復帰します。

## ホスト側で確認したこと

XMODEM/YMODEMはASan/UBSanと-Wall/-Wextra/-Werrorの状態機械試験、および独立したLinux lrzsz rx/sx/rb/sbとの32ケースを通過しました。CRC/checksum/1K、両方向、空/1byte/32769byte、CRC破損・ACK喪失、SD write/finish失敗を含みます。成功ケースは双方exit0、YMODEMとサイズ指定XMODEMはSHA-256一致です。元長不明XMODEMは原データとパディング保持を確認しました。finish失敗の相互運用2ケースではワーカは直ちに失敗しますが、Linux送信者がCAN後もEOT終了を待ったため、55秒で試験側から停止しています。CAN送信だけで相手停止を確認済みとはしていません。

ZMODEMは厳格コンパイル、ASan/UBSan、CRC・故障・制限・キャンセル試験を通過しました。独立したsz/rzとの19ケースは実バイト・SHA-256・相手exit0・正常終端を確認しました。0/1/1023/1024/1025/65539byteの送信CRC32、受信CRC32/CRC16の18正常ケースに加え、65539byteで相手の実CRC拒否からZRPOS・seek・再送9回で回復するケースを含みます。300/1200/2400/9600baudの仮想時間試験では、全制御値を含む1024byteのエスケープ転送を双方で確認しました。

SD命名・保存・ログ排出の試験は、アプリの実コードに最小RTOS/SDスタブとwrite/fsync/close/rename等の故障注入を組み合わせています。UTF-8/8.3/01～99枯渇、ケース無視衝突、DIRとの衝突、上限・クラスタ丸め・安全余裕、短write・RO・FULL・同期・close・rename失敗、最終名衝突、失敗一時ファイル保持、lease/producer barrier/再開順を確認しました。ロガーは実worker helperを一段ずつ動かし、投入中producerと取得済みchunkがある場合には休止ACKを返さないこと、各同期失敗で成功扱いしないことを検証しました。

画面の実cppを固定サイズのfake LVGLで動かし、領域・56pxタッチ・ページ・Send/Receive整合・数値制限・callback/main境界・Start+Esc・busyキー遮断・結果保持・復帰・auto attach・変更ラベルのみ更新を確認しました。これはMIPI-DSI描画と実タッチの試験ではありません。

Plainの全256byteと末尾0x00/0x1A、送信失敗時非再送、Receive不可、HEX開始ヘッダの全分割位置・CRC不正・偽ヘッダ・抑制と戻し順を確認しました。既存のSKKと辞書転送のホスト回帰試験も通過しました。統合修正としてX/Y猶予期間に読み過ぎた最初の通常端末バイトを返すcallbackを追加し、同じチャンクのプロンプトを欠落させない試験を追加しています。

最新統合ランナーでX/Yのプロンプト先頭バイト返却を含む上記のホスト試験と、`--storage`のSD・ログ故障注入試験が通過しています。Linux相互運用の32/19ケースは各プロトコル実装時の結果で、最後のプロンプト返却修正後に51ケースすべてを再実行したという意味ではありません。

実際の`serial_transport.cpp`を使う追加試験では、通常TX、転送中の端末TX・サイズ通知の拒否、64byte TX分割、世代変更・readiness・driver失敗の検出、転送所有中のselect/baud/stop拒否を確認しました。通信設定変更のdriver途中で2スレッドを制御し、転送claimが同じ再帰TX mutexを待つこと、設定完了後のclaimから設定を変更できないことを確認しました。厳格コンパイルとUBSan・ASan（leak check）・TSanが通過しています。これはESPのスケジューリングや実USB callbackの測定ではありません。個別に`python3 /absolute/path/tab5-serial-terminal/tests/serial_transport_host_test.py --sanitizer thread`で実行できます。

## ビルド

ESP-IDF v5.5.4、ESP32-P4ターゲット、既存enum.c.diffを適用したフルビルドは**成功**しました。リポジトリの`sdkconfig.defaults`から設定を生成し、Ninjaで全ソースをコンパイル・リンクした後、`idf.py build`でもProject build completeとサイズ検査の成功を確認しました。アプリは`0x24cde0` bytes、factoryは`0x300000` bytes、空きは`0xb3220` bytes（ビルド表示23%）です。bootloader・partition table・アプリ・SKK辞書SPIFFSイメージが生成されました。実機へのflashは行っていません。

元の広いesp_lvgl_port依存範囲が2.9.0を選び、v5.5.4に存在しないDPI callbackを参照したため、ESP-IDFを変更せずesp_lvgl_port **2.7.2**とLVGL **9.3.0**へ固定しました。他の取得依存も`dependencies.lock`に含めています。LVGL 9.6時の古いsdkconfigには0byteのbuiltinメモリ設定と空のassertヘッダが残ったため、作業設定をバックアップし、既定値から再生成して解消しました。ESP32-P4の厳格コンパイルで検出した画面メッセージ切詰めは、表示領域の最大長を明示して修正しました。既存の`LVGL_H`マクロ名とLVGLヘッダguardの再定義等の警告は残っていますが、ビルドエラーはありません。

main taskのスタック既定値は追加した転送UI・自動検出経路の余裕として8192 bytesへ増やし、転送ワーカは12288 bytesです。これらは実機high-water測定値ではありません。既存sdkconfigを引き継ぐ場合のmain stack設定とLVGL設定再生成はREADMEに記載しています。v5.5.6のビルド・実機確認は今回実施しません。

## 再現

```sh
python3 /absolute/path/tab5-serial-terminal/tools/run_file_transfer_tests.py
# Linux限定のisolated SD/logger故障注入試験。sudoの権限が必要です。
python3 /absolute/path/tab5-serial-terminal/tools/run_file_transfer_tests.py --storage
# 独立lrzszピアを使う場合はlrzszをインストールしてください。
python3 /absolute/path/tab5-serial-terminal/tools/run_file_transfer_tests.py --interop
```

スクリプトは自身のパスから全ソースの絶対パスを決めるため、カレントディレクトリを仮定しません。SDストア試験は/sdが存在しない場合だけprivate /tmpへの一時symlinkを作成し、成功時に自分のデータを削除します。実SDがマウントされた/sdでは実行しません。個別試験の詳細はtests/file_transfer_storage_README.md、tests/file_transfer_zmodem_README.mdを参照してください。

## 実機で未確認のこと

この環境にはTab5実機がないため、USB CDC/VCP・Port A・MBUSの実送受信、タッチ・回転済みMIPI-DSI・白点滅、PSRAM残量/タスクstack high-water、実カードの満杯/書込み禁止/抜去再挿入/SDMMC遅延、実回線の取りこぼし/切断、ログ連続排出と再開は未確認です。ホスト試験とビルドでこれらを確認済みとはしません。最初は小ファイルで双方の実サイズとSHA-256を確認し、次に手動ZMODEM、最後に自動受信を試してください。

FATの電源断原子性、クラッシュ後resume、複数ファイルの全バッチ受信、遠隔コマンド、append/overwriteは保証・提供しません。失敗したTMPを完成名へ自動昇格させません。
