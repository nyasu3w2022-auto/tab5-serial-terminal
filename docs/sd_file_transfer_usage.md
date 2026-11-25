# SDファイル転送の操作

Tab5のSDカードに /TAB5-XFR を作り、送信ファイルを置きます。Ctrl+Alt+Tで転送画面を開き、Send/Receive、プロトコル、ファイルを選んでStartを押してください。PlainはSendだけです。ファイル一覧は5件ずつで、上下/Enterとタッチを使えます。

## シリアルログインシェルでのLinux側準備

Linuxにlrzszをインストールします。以下の /home/user は**相手側Linuxの実際の絶対パス**へ置き換えてください。Tab5からはstty・rz等のコマンドを自動送信しません。通常は相手のプログラムを準備してからTab5のStartを押します。

```sh
# Tab5 -> Linux (XMODEM Send)。出力名はLinux側で指定します。
rx -q -b -c /home/user/OUTPUT.BIN 2>/tmp/tab5-xfr.log

# Linux -> Tab5 (XMODEM Receive)。128byteまたは1K。
sx -q /home/user/INPUT.BIN 2>/tmp/tab5-xfr.log
sx -q -k /home/user/INPUT.BIN 2>/tmp/tab5-xfr.log

# Tab5 -> Linux (YMODEM Send)。受信先の絶対パスへ移動します。
cd /home/user/tab5-received
rb -b 2>/tmp/tab5-xfr.log

# Linux -> Tab5 (YMODEM Receive)。1ファイルだけ指定します。
sb -k /home/user/INPUT.BIN 2>/tmp/tab5-xfr.log

# Tab5 -> Linux (ZMODEM Send)。-pは既存ファイルの保護です。
cd /home/user/tab5-received
rz -b -e -p 2>/tmp/tab5-xfr.log

# Linux -> Tab5 (ZMODEM Receive / Auto Receive ON)。
# 初版向けに1024byteと区切りごとのACK待ちを明示します。
sz -b -e -L 1024 -l 1024 /home/user/INPUT.BIN 2>/tmp/tab5-xfr.log
```

rb/rzは相手からファイル名を受け取るため、出力ファイル名を引数に付けません。stderrの診断文字が回線へ混ざらないようファイルへ分離してください。別PCの /dev/ttyUSB0 を使う場合は、そのポートをstdin/stdoutへ正しく接続する必要があり、単に普通のPC端末窓で実行しても接続されません。gettyやモニタが同じttyを同時に読む構成も避けます。

ZMODEM自動受信は専用画面でONにしてから閉じ、通常の端末画面で送信者のszを開始します。CRCの正しいHEX ZRQINITだけを監視します。設定や辞書など別のローカル画面、DCS/Sixelの途中では起動しません。自動送信はありません。信頼しない相手ではOFFを使います。

## 保存名とファイル長

ZMODEMでは相手名をASCII大文字の8.3へ変換し、名前8文字・拡張子3文字の先頭を残します。重複なら名前先頭最大6文字+01～99、拡張子は維持します。例はABCDEFGHIJK.JPEG → ABCDEFGH.JPE → ABCDEF01.JPEです。日本語や空白等は文字ごとに _ へ置換し、不正なパスは拒否します。XMODEM/YMODEMはDOWN0001.BIN等の空き連番です。既存の正式・一時ファイルを上書きしません。

XMODEMの元長不明受信には末尾パディングが残る可能性があります。0x00/0x1Aを推測で削らず、正確な元サイズを知っていればReceiveのExact sizeに入力してください。0byteも明示指定できます。YMODEMは長さを省略する相手を拒否します。ZMODEMは通知サイズを見積りとして表示し、実データとZEOFの位置で終了します。

Plain送信は実バイトをそのまま送り、改行やEOF文字を付加しません。相手側はraw/noecho/8N1で**指定N byteを正確に読む**受信プログラムを利用してください。catでEOFを待つだけでは終わりません。GNU ddを使う場合もfullblockとbyte指定countを使い、終了後の実ファイル長を別途確認します。Plainの結果は相手側保存未確認であり、相手のチェックサムとの比較が必要です。

## キャンセル・失敗後

Escは子パネルの取消、転送前はClose、転送中はキャンセル要求です。SDの同期・closeなどの後処理が終わるまで画面を保持します。失敗した受信データは /TAB5-XFR/RX-TEMP のTMPファイルに残り、予定正式名と一時パスを画面で確認できます。再起動で完成名へ自動昇格せず、再試行では別の一時名を使います。

相手側の終了が確認できない場合は、残流を端末やログへ流さず隔離します。**相手の送信を停止したことを確認してから**Peer stopped: returnを押してください。無通信だけでは自動復帰しません。SD抜去・USB再接続後の自動resumeもありません。

## 実機で確認する順序

最初に小さいPlain送信またはXMODEM CRC128を使い、双方の実ファイル長とSHA-256を確認します。その後YMODEM、手動ZMODEM、最後に自動受信を試してください。USB、Port A、MBUSはそれぞれ独立して確認が必要です。TTL UARTのReadyは相手の存在を保証しません。

ログON時の全排出・Log:XFR・再開、通常キーとIMEが混入しないこと、キャンセル後の復帰、SD満杯・書込み禁止・抜去、USB切断、RX取りこぼし、複数ファイル拒否、8.3衝突も確認してください。ホストテストは実機のSDMMC、MIPI-DSI、PSRAM、USB/UART電気的条件を代替しません。
