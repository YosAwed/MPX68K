# sasimultitest — SASI 複数台マウント確認ディスク

MPX68K の SASI HD0〜HD15 が、それぞれ別のイメージを返すことを確認する、Human68k 不要のセルフブート XDF です。
IPLROM の IOCS だけで動き、著作物は収録していません。

各 HD の record 0 を IOCS `_B_READ`（PDA `$80+n`）で読み、結果コードと先頭 10 バイトを表示します。
`mkimages.sh` で作ったイメージは先頭が `SASI-HDn` なので、どのイメージが読めたかが分かります。

IPL ROM は SRAM `$ED005A`（SASI HD の台数）の分だけ、リセット時に HD を初期化します。
そのため台数はこのディスクから変え、リセット後に有効になります。

| キー | 動作 |
|---|---|
| `F` | `$ED005A` を 15 にする |
| `O` | `$ED005A` を 1 に戻す |

## 期待値

HD0, HD1, HD2, HD5, HD14 にマウントし、`F` を押してリセットした場合は次のとおりです。

| HD | `d0` | record 0 |
|---|---|---|
| マウントした HD | `$00000000` | そのイメージの `SASI-HDn` |
| マウントした HD と同じ ID の空ユニット（HD3, HD4 など） | `$FFFFFF0F` | なし |
| ID ごと空の HD | `$FFFFFFFF` | なし |
| HD15 | `$FFFFFFFF` | なし（台数 15 でも IOCS が受け付けない） |

修正前の MPX68K では、台数 15 にすると HD0〜HD14 のすべてが HD0 に載せたイメージを返します。
確認が終わったら `O` を押し、リセットして台数を 1 に戻してください。

## 使い方

```bash
./mkimages.sh /tmp/sasi 0 1 2 5 14
```

HDD メニューの SASI Drives から各 HD に `sasi-hdN.hdf` を開き、`sasimultitest.xdf` を FDD0 に入れて起動します。

## ビルド

```bash
./build.sh
```

GNU binutils (m68k) が必要です。Homebrew の elf2x68k ツールチェーンなら `PREFIX=m68k-xelf- ./build.sh`。
