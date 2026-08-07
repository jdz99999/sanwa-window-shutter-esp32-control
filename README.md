# Sanwa MRX-W30 window shutters → Home Assistant

Control Sanwa (三和シヤッター) electric **window** shutters from Home Assistant
with an ESP32 and a CC1101 radio.

No learning step, no capture, no pairing with the shutter. You type in the
**CODE** printed on the back of each remote and the firmware generates that
remote's transmission from scratch.

> **This is not the garage opener.** For a Sanwa RAX-H35 garage remote see
> [sanwa-shutter-esp32-control](https://github.com/jdz99999/sanwa-shutter-esp32-control).
> Same 426 MHz band, same modulation class, completely different protocol.

---

## Will this work with my shutter?

Take the battery cover off the remote and look at the label:

```
MODEL  MRX-W30
LOT    xxxxx
CODE   0000ABCD      <- you need this
電池    単4形(LR03)2個              ®  001-P01162
```

You need:

| | |
|---|---|
| Remote | **MRX-W30** or **MRX-WT30** (timer variant) |
| 技適 | `001-P01162` (W30) or `001-P01326` (WT30) |
| Market | Japan — 426 MHz 特定小電力, ARIB STD-T67 |

If your remote says anything else — `Telis`, `Situo`, `MTR-`, `SNR-`, `HY-`,
`RAX-` — this will not work.

Sanwa's window-shutter remote list also includes several **Somfy** models
(`Telis 1 RTS 426`, `Telis 4 RTS 426`, `Situo1RTSPURE426`), carried under
Somfy's own product names rather than rebadged. Those are RTS, a different
protocol, and Somfy Japan holds their type approvals. The remaining families
in that list have not been examined at all — assume nothing about them.

---

## What you get

One `cover` entity per shutter, with open / close / stop. Optionally buttons
too. Any number of shutters from one ESP32, as long as it is in radio range of
each — output is 1 mW, the certified limit, so treat its range as similar to
standing in the room with the handheld remote.

**Transmit only.** The device cannot see your shutters, so it reports no
position and invents none. Covers are `assumed_state`, which makes Home
Assistant show discrete open/close controls rather than a toggle. If you want
real status, fit a contact sensor at the closed limit and combine the two in a
template cover.

---

## What you need

| Part | Notes |
|---|---|
| ESP32-WROOM devkit | any; S3/C3/C6 need pin remapping |
| CC1101 module | must cover 426 MHz. E07-M1101D or similar |
| Antenna | λ/4 at 426 MHz is **17.6 cm**. A 433 MHz whip works |
| 7 jumper wires | female-female if both boards have headers |

### Wiring

```
      ESP32-WROOM                         CC1101
   ┌──────────────────┐             ┌────────────────────┐
   │            3V3 ──┼─────────────┼── VCC              │
   │            GND ──┼─────────────┼── GND              │
   │         GPIO 5 ──┼─────────────┼── CSN              │
   │         GPIO18 ──┼─────────────┼── SCK              │
   │         GPIO23 ──┼─────────────┼── MOSI             │
   │         GPIO19 ──┼─────────────┼── MISO  (GDO1)     │
   │         GPIO22 ──┼─────────────┼── GDO0  ← data     │
   │         GPIO 4 ──┼─────────────┼── GDO2  (optional) │
   └──────────────────┘             └────────────────────┘
```

> ### Three things that will cost you an afternoon
>
> 1. **3.3 V only.** The CC1101 is not 5 V tolerant. Wiring VCC to 5 V destroys
>    it, usually silently — it will keep answering on SPI for a while.
> 2. **Never power it up without an antenna.** Transmitting into an open
>    circuit reflects power back into the output stage.
> 3. **GDO0 is mandatory and not interchangeable with GDO2.**

---

## Setup

### 1. Configure

Copy `secrets.yaml.example` to `secrets.yaml` and fill it in.

Put your remotes' CODEs in `SHUTTERS[]` at the top of
`sanwa_window_shutter.h`:

```cpp
static SanwaShutter SHUTTERS[] = {
  { "bedroom",  0x0000ABCD, 0 },
  { "kitchen",  0x00001234, 0 },
  { "living",   0x0000BEEF, 0 },
};
```

**The CODE is hexadecimal.** Write the label's characters straight after `0x`.
Labels containing A–F genuinely exist, so do not convert from decimal — a
label reading `0000ABCD` becomes `0x0000ABCD`.

Then make the `cover:` entries in the YAML match, one per row, in the same
order. Index 0 in the YAML is row 0 in the array.

### 2. Flash and check the radio

```bash
esphome run sanwa-window-shutter.yaml
```

The log should show a real chip:

```
[sanwa] CC1101 PARTNUM=0x00 VERSION=0x14      good (0x04 also valid)
[sanwa] CC1101 NOT DETECTED — check wiring    VERSION 0x00 or 0xFF
```

### 3. Calibrate the frequency — **do not skip this**

Press **Calibrate frequency**, then press any remote about once a second,
within a metre of the board, until the result appears.

```
[sanwa]   426.0325 MHz :  -93.0 dBm
[sanwa]   426.0775 MHz :  -39.0 dBm <== PEAK
[sanwa] === RESULT ===
[sanwa]   #define RF_FREQ_OFFSET_HZ 39499      // 92.7 ppm
```

Put that number into `RF_FREQ_OFFSET_HZ` in the header and reflash.

Cheap CC1101 modules are tens of kHz off frequency, and the channels are only
25 kHz apart. **An uncalibrated board transmits into the wrong channel and
nothing happens at all.** The board this was developed on needed +39.5 kHz.

Receiving hides the problem, because the channel filter is 58 kHz wide — so
"it can hear my remote" is *not* evidence that it can talk to your shutter.

### 4. Try it

Open one shutter from Home Assistant, with the shutter in view and nothing
underneath it.

If nothing happens:

- **Re-check step 3.** It is by far the most common cause.
- Press **Scan channels** holding that remote. Most shutters are on channel 1,
  but four are possible, and they may differ per unit.
- Press **Toggle FSK invert** once and try again. Which GDO0 level maps to
  which tone is not documented for this receiver.
- Move the ESP32 into the same room. 1 mW does not travel far.

---

## How it works

### The protocol

```
carrier     426.0375 MHz          channels 426.0375 / .0625 / .0875 / .1125
modulation  2-FSK, ±2.39 kHz      encoding NRZ, 4800 baud (208.333 µs/cell)
power       0.001 W certified
```

A button press is two bursts 184 ms apart. Each burst is four sub-packets;
each sub-packet is a 47-cell `0101` preamble, an 80-cell frame, then 14 idle
cells.

```
2D | cc cc | KK KK KK KK | 00 | xx xx
|    |       |             |    └── CRC16, poly 0x8005, MSB-first, init 0,
|    |       |             |        result XOR 0x88E1
|    |       |             └─────── constant 0x00
|    |       └───────────────────── CODE from the label, as hex
|    └───────────────────────────── command
└────────────────────────────────── sync
```

Commands are one-hot:

| Command | Button |
|---|---|
| `0x0001` | open |
| `0x0002` | stop |
| `0x0004` | close |
| `0x0010` | release — sent automatically after every command |

The second burst of every press carries `0x0010`. It is a release marker, not
a button.

### The code is fixed, not rolling

Frames captured four months apart, on different radio hardware and through
different demodulators, are byte-identical. There is no counter and no rolling
element, which is why generating frames works at all.

The checksum was recovered by XOR-ing frames to cancel the init and xorout
terms, leaving the polynomial alone, then searching all 65536 polynomials —
exactly one survived. It was later confirmed against a command that had never
been observed when the model was built, and against remotes whose CODEs differ
in most bytes.

### Why not record and replay?

You can, and it works. But replay needs a capture per button per remote, and
storage for all of them; five shutters is fifteen recordings and about 18 KB
of NVS. Generating frames needs only the number printed on the label, and
scales to as many shutters as you own.

---

## Radio regulations

**Japan.** Transmitting on 426 MHz with a module that does not carry 技適
certification is an offence under the Radio Act (電波法). The approval belongs
to the finished remote, not to the CC1101 chip. This is a real restriction and
you should understand it before transmitting.

`RF_PATABLE` is `0x60` (~0 dBm, 1 mW), matching the MRX-W30's certificate.
**Do not raise it to `0xC0`** (~+10 dBm) — that is ten times the certified
limit. There is a 1.5 second minimum between transmissions, and one press is
about 420 ms of airtime, the same as a real button press.

Receiving, sweeping and calibrating are passive and raise no issue. Only
transmitting does.

**Elsewhere.** 426 MHz is a Japanese allocation. This firmware is unlikely to
be legal to transmit on outside Japan.

---

## Security

**Your CODE is a working key to your own shutters.** The protocol has no
rolling code and no authentication — anyone who knows the CODE and has a
radio can operate that shutter. That is a property of the product, not of this
firmware, but it means:

- Do not publish your CODEs, screenshots of the label, or captures.
- `secrets.yaml` is gitignored. Keep it that way.

The same is true of the original remote: it transmits the same bytes every
time, in the clear.

---

## 日本語

三和シヤッターの電動**窓**シャッター（MRX-W30 / MRX-WT30 リモコン）を、
ESP32 と CC1101 で Home Assistant から操作するためのファームウェアです。

学習も登録も不要です。リモコン裏面のラベルに記載された **CODE** を
設定ファイルに入力すると、そのリモコンと同じ電波を生成して送信します。

> **車庫用シャッターとは別物です。** 車庫用の RAX-H35 は同じ 426 MHz 帯・
> 同じ変調方式ですが、プロトコルが全く異なります（1200 baud PWM）。
> 車庫用は
> [sanwa-shutter-esp32-control](https://github.com/jdz99999/sanwa-shutter-esp32-control)
> を参照してください。

### 対応機種の確認

リモコンの電池ぶたを開け、ラベルを確認してください。

```
MODEL  MRX-W30
LOT    xxxxx
CODE   0000ABCD      <- この番号を使います
電池    単4形(LR03)2個              ®  001-P01162
```

| | |
|---|---|
| リモコン | **MRX-W30** または **MRX-WT30**（タイマー式） |
| 技適番号 | `001-P01162`（W30）/ `001-P01326`（WT30） |
| 周波数帯 | 426 MHz 特定小電力、ARIB STD-T67 |

`Telis` `Situo` `MTR-` `SNR-` `HY-` `RAX-` などと書かれている場合は
動作しません。

三和の窓シャッター用リモコンの一覧には **Somfy** 製の機種
（`Telis 1 RTS 426` / `Telis 4 RTS 426` / `Situo1RTSPURE426`）も
含まれていますが、これらは Somfy の製品名のまま扱われており、
OEM として型番を変えたものではありません。方式は RTS で別物です。
それ以外の機種については未調査です。

### できること

シャッター1台につき `cover` エンティティが1つ（開 / 閉 / 停止）。
ESP32 1台で、電波が届く範囲にある限り何台でも制御できます。
出力は技適記載どおり 1 mW のため、届く距離は純正リモコンを手に持って
操作する場合と同程度と考えてください。

**送信専用です。** シャッターの状態を読み取ることはできないため、
開閉位置は報告せず、推測もしません。実際の状態が必要な場合は
全閉位置にマグネットセンサーを取り付けてください。

### 必要なもの

| 部品 | 備考 |
|---|---|
| ESP32-WROOM 開発ボード | S3/C3/C6 はピン番号の変更が必要 |
| CC1101 モジュール | 426 MHz に対応するもの（E07-M1101D など） |
| アンテナ | 426 MHz の λ/4 は **17.6 cm**。433 MHz 用ホイップでも可 |
| ジャンパー線 7本 | |

配線は英語版の図を参照してください。**VCC は必ず 3.3V**（5V は破損）、
**アンテナを付けずに電源を入れない**、**GDO0 は必須**（GDO2 では代用不可）。

### 手順

1. `secrets.yaml.example` を `secrets.yaml` にコピーして記入します。
2. `sanwa_window_shutter.h` の `SHUTTERS[]` に各リモコンの CODE を
   **16進数**で記入します（`0x0000ABCD` の形式）。ラベルに A〜F が
   含まれる場合があるため、10進数に変換しないでください。
   YAML の `cover:` の並び順と `SHUTTERS[]` の並び順を一致させます。
3. 書き込み後、ログで `VERSION=0x14`（または `0x04`）を確認します。
   `0x00` や `0xFF` の場合は配線か電源電圧を確認してください。
4. **「Calibrate frequency」を必ず実行してください。**
   リモコンを1秒に1回程度押しながら実行し、表示された数値を
   `RF_FREQ_OFFSET_HZ` に設定して再書き込みします。

   安価な CC1101 モジュールは水晶の誤差で数十 kHz ずれています。
   チャンネル間隔は 25 kHz しかないため、**未校正では別チャンネルに
   送信してしまい、全く動作しません。** 開発に使用した基板では
   +39.5 kHz（+93 ppm）の補正が必要でした。

   受信はチャンネルフィルタが 58 kHz と広いため誤差を吸収してしまいます。
   「リモコンの電波は受信できている」ことは、**送信できる証拠には
   なりません。**
5. シャッターが見える位置で、下に人や物がないことを確認してから
   操作してください。

### 動作しない場合

- **まず手順4を再確認。** 原因のほとんどはこれです。
- 「Scan channels」でそのリモコンのチャンネルを確認します。
  多くは ch1 ですが、4波のいずれかを使う可能性があります。
- 「Toggle FSK invert」を一度試します。受信機が期待する極性は
  公開されていません。
- ESP32 をそのシャッターと同じ部屋に移動します。1 mW はあまり飛びません。

### プロトコル

```
搬送波     426.0375 MHz    チャンネル 426.0375 / .0625 / .0875 / .1125 MHz
変調       2-FSK、偏移 ±2.39 kHz
符号化     NRZ、4800 baud（1セル 208.333 µs）
空中線電力  0.001 W
```

1回のボタン操作は 184 ms 間隔の2バーストです。各バーストは4サブパケット、
各サブパケットは 47セルの `0101` プリアンブル、80セルのフレーム、
14セルの無信号で構成されます。

```
2D | cc cc | KK KK KK KK | 00 | xx xx
|    |       |             |    └── CRC16 poly 0x8005、MSB first、init 0、
|    |       |             |        結果を 0x88E1 と XOR
|    |       |             └─────── 固定値 0x00
|    |       └───────────────────── ラベルの CODE（16進）
|    └───────────────────────────── コマンド
└────────────────────────────────── 同期
```

コマンドは one-hot です。`0x0001` 開 / `0x0002` 停止 / `0x0004` 閉 /
`0x0010` は解放（各コマンドの後に自動送信）。

**ローリングコードではありません。** 4か月の間隔をあけ、異なる受信機・
異なる復調方法で取得したフレームがバイト単位で一致しています。

### 電波法について

日本国内で 426 MHz 帯を技適マークのない機器で送信することは
電波法違反です。技適は完成品のリモコンに対するものであり、
CC1101 チップ単体には適用されません。これは実際の法的制限ですので、
送信する前に十分理解してください。

送信出力は `RF_PATABLE = 0x60`（約 0 dBm = 1 mW）に設定してあり、
MRX-W30 の技適記載値と同じです。**`0xC0`（約 +10 dBm）に変更しないで
ください** — 技適記載値の10倍になります。送信間隔は最短 1.5 秒に
制限してあり、1回の送信時間は約 420 ms で純正リモコンと同等です。

受信・スイープ・校正は送信を伴わないため問題ありません。

426 MHz は日本国内の割当です。国外では合法的に送信できない可能性が
高いです。

### セキュリティ

このプロトコルにはローリングコードも認証もありません。
**CODE はそのままシャッターの鍵です。** CODE を知っていて電波を出せる
人は誰でもそのシャッターを操作できます。これは製品側の仕様であり
本ファームウェアの問題ではありませんが、次の点に注意してください。

- CODE、ラベルの写真、キャプチャデータを公開しないでください。
- `secrets.yaml` は `.gitignore` 済みです。そのままにしてください。

純正リモコン自体も、毎回同じデータを平文で送信しています。

---

## Licence

MIT. See `LICENSE`.

No affiliation with 三和シヤッター工業株式会社 or 三和電子機器株式会社.
Protocol details here were obtained by observing a remote the author owns,
transmitting into shutters the author owns.
