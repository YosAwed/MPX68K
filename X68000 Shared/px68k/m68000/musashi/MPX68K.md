# MPX68K の MC68000 コア

移植元は [Musashi 313ebf1](https://github.com/kstenerud/Musashi/tree/313ebf1bd9f4d0d93341eb5ce21fd8a119e9dbdd)。
上流のライセンス表記は各ソースと readme.txt に、SoftFloat の表記は softfloat/ にある。
比較基準は MPX68K の 2c1248d。C68K 本体は変更していない。

macOS ターゲットは HAVE_MUSASHI を定義し、musashi_adapter.c、m68kcpu.c、
m68kops.c、softfloat/softfloat.c を直接ビルドする。m68kfpu.c は m68kcpu.c が
インクルードする。上流の m68kmmu.h（68851/68030/68040 の PMMU）は、MC68000 では使わず、
利用条件もはっきりしないため削除した。MPU は MC68000 固定。m68kconf.h で割り込み応答、トレース、
アドレスエラー、プリフェッチ、プリデクリメント書き込み順を有効にした。

- m68k_in.c と mpx68000_ops.h に BCD、DIVU/DIVS の演算結果と CCR の規則を移植した。
  シフト量がホスト整数のビット幅以上になる場合も扱う。
- m68k_in.c の MOVE16（68040 用）に CPU 種別の確認を加え、MC68000 ではライン F 例外にする。
- m68kcpu.c で外部からの SR 更新時にスタックを切り替え、PC 変更時にプリフェッチを無効化する。
  リセットに消費したサイクルをスライスの実行時間に含める。
- m68kcpu.c の m68k_execute で、割り込みを受け付ける前にアドレスエラーの戻り先を設定する。
  SSP が奇数のときの割り込みは二重フォールトとして停止する。リセット時は未処理の NMI を破棄する。
- mem_wrap.c からのデバイス障害は m68000_bus_error で最初のアクセスを記録する。
  命令の残りのメモリアクセスを抑止し、命令終了時に 14 バイトのフレームを積む。
  上流の m68k_pulse_bus_error は 68010 用のため使わない。現行 C68K と同様、
  途中まで進んだ命令のレジスタ副作用やフォールト時点の PC を実機通りには再現しない。

命令テンプレートの変更後はこのディレクトリで生成し、m68kops.c と m68kops.h も更新する。

```sh
cc m68kmake.c -o /tmp/mpx68k-m68kmake
/tmp/mpx68k-m68kmake
```

## ローカル検証結果

Xcode 27.0、Apple Silicon。署名なし Debug / Release のビルドに成功。
Musashi の回帰テストは 134 項目が通過した。
XEIJROM.DAT の読み込み・形式検査は実ファイルを含む 8 項目に合格した。
既存コアの回帰テストは 955 項目が通過した。OS とゲームは下記の方法で確認した。

### Release コアでの起動と入力

macOS アプリの arm64 Release オブジェクトを一時ハーネスにリンクし、各ディスクの
コピーと初期 SRAM で実行した。画面は X68000_GetFrameInfo から取得した。
通常の起動・ゲームは 10 MHz、命令テストは 24 MHz で起動後に 100 MHz へ加速した。
アプリのウィンドウ、物理コントローラ、音声デバイスや実時間同期は対象外。

- XEiJ IPLROM 1.6 と HUMAN302.XDF で起動。スキャンコードで ver と Return を送り、
  Human68k version 3.02 の応答とプロンプトへの復帰を確認した。個別のシャープ製
  IPLROM と CGROM でもプロンプトに到達した。
- 同ディスクの CONFIG.SYS が指定する OPMDRV3.X は SYS に存在しない。
  IOCS.X は存在し、ROM 1.3 以上では組み込めない旨を表示した。シャープ製 IPLROM
  では IOCS.X の登録エラーなし。XEiJ 使用時の両メッセージは旧 C68K でも再現した。
- Human68k 上で XEiJ 付属の instructiontest.x を B ドライブから実行した。
  easy と hard それぞれに asr asl divs divu abcd sbcd nbcd を指定。
  両方とも MC68000 判定、24 項目中 24 項目で期待 CRC と一致し、正常に終了した。
  これは実機計測や全命令の試験ではない。
- FDD の TANK DUEL はジョイスティック入力で CPU 戦を選び、第 2 ラウンドまで進行。
  音声コールバックから非ゼロの PCM を確認した。ゼビウスは開始と自機移動を確認した。
- SASI の greversi.hdf は盤面、SFXVI.hdf はストーリー選択画面に到達した。
  SCSI の 900MHDD.HDS は外付け SCSI ROM を使用し、Human68k 起動後に
  シェルのプロンプトを確認した。FLOAT2P.X の重複と WindrvXM.SYS の未対応表示あり。
  SASI 用 greversi.hdf を SCSI に接続した場合は両コアとも停止した。
  Musashi はアドレスエラー、C68K は不正命令で、停止位置は異なる。

[SingleStepTests の比較対象](https://github.com/SingleStepTests/680x0/tree/e0d5ece9670205cc84a0101081837deb446f86a3/68000/v1)
は 124 ファイル、1,000,060 件。両コアとも -O0 で比較した。Musashi は
-O2 と ASan / UBSan を有効にしても詳細出力まで一致した。C68K の -O2 は
コンパイルが長引いたため中止した。

| 項目 | C68K | Musashi |
|---|---:|---:|
| 通常ケースの状態一致 / 821,973 | 801,053 | 813,530 |
| アドレスエラーの状態一致 / 178,087 | 0 | 178,087 |
| 全ケースのサイクル数不一致 | 267,473 | 25,643 |

通常ケースの失敗名を重複数込みで照合した。新たな失敗は 0 件。
EORItoSR、ORItoSR、MOVEtoSR、RTE で合計 12,477 件改善した。
アドレスエラーは 50,639 件を修正し、全 178,087 件で状態とサイクル数が一致した。
対象は奇数番地への制御移行、メモリアクセス順序、アドレスレジスタ更新、
例外フレームの PC とステータス、障害発生までのクロック数。障害時の追加クロックは
mpx68000_fault.h にまとめた。バスエラー（ベクタ 2）は別の処理である。

### 通常ケースで残る 8,443 件

前回の不一致とテスト名・重複数が一致する。期待値の書き換えや除外は行っていない。
このため全件実行では不一致を示す終了コード 1 が返る。

- ASR の 3,736 件は全て、負のオペランドを幅より多くシフトした場合の X/C。
  [M68000 Programmer’s Reference Manual の ASR](https://www.nxp.com/docs/en/reference-manual/M68000PRM.pdf#page=125)
  に従い、最後に送り出した符号ビットを保持する。各サイズ 256 パターンと全 64 カウント、
  計 49,152 ケースを 1 ビットずつシフトする独立計算と照合した。結果、CCR、サイクル数が一致した。
- ASL.b の 2 件（1583、1761）は期待値が D2 の上位 24 ビットまで変更している。
  バイト命令なので上位を保持する。
- DIVS の 2,830 件と DIVU の 1,874 件はオーバーフロー時の N/Z。ベクトルは直前の N/Z を
  保持する。MPX68K では C68K の修正 0e6df70 と既存回帰テストを優先した。
  DIVU の残り 1 件（5745）はゼロ除算時の CCR と保存 PC。拡張語の次を保存する。
  実機を使った再測定は未実施。
- [Jorge Cwik の MC68000 除算タイミング](https://forums.tomshardware.com/threads/68000-divu-divs-cycle-accurate-timing.135309/)
  を参考に、オペランドに応じてクロック数を計算する。ASR と DIVU のサイクル不一致は 0 件。
  DIVS は絶対値が 16 ビットに収まり符号付きであふれる場合も演算を最後まで行う。
  DIVS のサイクル不一致は 1,265 件。これは状態不一致とは別の集計。

開始時 T ビットが立ったベクトルはなく、別途 NOP でベクタ 9 と保存 SR・PC を確認した。
状態比較は PC 下位 24 ビットとテスト指定の RAM を対象に含み、サイクル数は別集計する。
テストデータはエミュレータ生成のため、実機との一致率を示すものではない。

## クラウド Astra Ultra への検証引き継ぎ

クラウドでは未実施。指定モデルが使えない場合は代替せず、未実施項目を報告する。
同一の [SingleStepTests/680x0](https://github.com/SingleStepTests/680x0) のリビジョンを
使用し、SST に 68000/v1 の絶対パスを設定する。リポジトリ直下で実行する。

```sh
make -C tests/core run
make -C tests/core musashi
make -C tests/core singlestep SST="$SST"
make -C tests/core musashi-singlestep SST="$SST"
```

1. 既存テストと Musashi の 4 テストで失敗、サニタイザの報告、停止を確認する。
   特に MOVEC、MOVE from CCR、BKPT とベクタ 4 の保存 PC、バスエラー後の書き込み抑止、
   DMA のエラー分離を確認する。
2. SingleStepTests の総数と入力エラーを確認し、命令別にレジスタ、CCR、PC、RAM、
   サイクル数を比較する。アドレスエラーとトレースは別集計。差が出たファイルは
   両実行ファイルに -v を付けて個別に比較し、C68K が正解だったケースの退行を抽出する。
   総不一致数の減少だけでは合格としない。
3. macOS 環境が利用できれば Debug と Release をビルドする。利用許諾のある素材で
   XEiJ IPLROM 1.6 の MPU 判定、Human68k 3.02、FDD、SASI、SCSI、
   instructiontest.x の easy/hard、未接続 MIDI ボード検出、割り込み、音声同期、
   モニタのステップ実行を確認する。ROM やディスクイメージはコミットしない。
